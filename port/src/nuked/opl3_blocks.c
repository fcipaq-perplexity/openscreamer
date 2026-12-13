/*
 * opl3_blocks.c - Nuked OPL3 in blocks, for slow processors.
 *
 * This file is OpenScreamer's, made from Nuked OPL3 (opl3.c, Copyright (C)
 * 2013-2020 Nuke.YKT) and under the same licence: the GNU Lesser General Public
 * License, version 2.1 or later.
 *
 * opl3.c makes one sample at a time out of all 36 operators. On the ESP32-P4 that
 * took one and a half times a whole core for the game's music. Here one operator
 * makes up to 64 samples at a time, with everything that cannot change meanwhile
 * worked out once. A block ends where something for all operators changes: a
 * register is written (OPL3_WriteRegBuffered's times are kept to the sample), or
 * the tremolo / vibrato takes a step.
 *
 * The samples are the SAME AS opl3.c's, bit for bit (tools/test_opl3_blocks.c),
 * for a chip used as an OPL2: nine channels of two operators, no percussion mode.
 * The second nine channels, never written to, are silent and left out. If the
 * percussion mode is on, or the OPL3 mode, opl3.c's own way is used.
 *
 * opl3.c is included, not linked: a program takes one of the two files.
 */
#include "opl3.c"
#include "opl3_blocks.h"

static uint16_t wave_tab[4][1024]; /* the wave's logarithm, bit 15 = the negative half */
static uint16_t exp_tab[256];

void OPL3_BlocksReset(void)
{
    for (int p = 0; p < 1024; p++)
    {
        const uint16_t up = logsinrom[p & 0xff], quarter = (p & 0x100) ? logsinrom[(p & 0xff) ^ 0xff] : up;
        wave_tab[0][p] = quarter | ((p & 0x200) ? 0x8000 : 0);
        wave_tab[1][p] = (p & 0x200) ? 0x1000 : quarter;
        wave_tab[2][p] = quarter;
        wave_tab[3][p] = (p & 0x100) ? 0x1000 : up;
    }
    for (int i = 0; i < 256; i++)
    {
        exp_tab[i] = (uint16_t)(exprom[i] << 1);
    }
}

/* what the envelopes' clock does at each sample of the block */
typedef struct {
    uint8_t slow[OPL3_BLOCK_MAX]; /* eg_add where eg_state is set, else 0 */
    uint8_t fast[OPL3_BLOCK_MAX]; /* eg_timer_lo | eg_state << 2 */
} eg_clock;

/* One operator's output from its phase (with the modulation) and its envelope. */
static inline int16_t op_out(const uint16_t *wave, uint32_t phase, uint32_t env8)
{
    const uint32_t w = wave[phase & 0x3ff];
    uint32_t level = (w & 0x7fff) + env8;
    if (level > 0x1fff)
    {
        level = 0x1fff;
    }
    return (int16_t)((exp_tab[level & 0xff] >> (level >> 8)) ^ ((w & 0x8000) ? 0xffff : 0));
}

/* The envelope's step (OPL3_EnvelopeCalc's "shift") for every state of its clock. */
static const uint8_t *eg_steps(const opl3_slot *slot, uint32_t reg_rate, uint8_t tab[16], const eg_clock *ck,
                               uint32_t *rate_hi_out)
{
    const uint32_t ks = slot->channel->ksv >> ((slot->reg_ksr ^ 1) << 1);
    const uint32_t rate = ks + (reg_rate << 2);
    uint32_t rate_hi = rate >> 2;
    const uint32_t rate_lo = rate & 3;
    if (rate_hi & 0x10)
    {
        rate_hi = 0x0f;
    }
    *rate_hi_out = rate_hi;
    memset(tab, 0, 16);
    if (!reg_rate)
    {
        return NULL; /* never a step */
    }
    if (rate_hi < 12)
    {
        tab[12 - rate_hi] = 1;
        tab[13 - rate_hi] = (rate_lo >> 1) & 1;
        tab[14 - rate_hi] = rate_lo & 1;
        tab[0] = 0;
        return ck->slow;
    }
    for (uint32_t i = 0; i < 8; i++)
    {
        uint32_t shift = (rate_hi & 3) + eg_incstep[rate_lo][i & 3];
        if (shift & 4)
        {
            shift = 3;
        }
        if (!shift)
        {
            shift = i >> 2;
        }
        tab[i] = (uint8_t)shift;
    }
    return ck->fast;
}

/* n samples of one operator into out[]; mod: the modulator's samples, or NULL for none;
 * feedback: the operator modulates itself (a channel's first). */
static void slot_block(opl3_slot *slot, const eg_clock *ck, const int16_t *mod, int feedback, int16_t *out, int n)
{
    const opl3_chip *chip = slot->chip;
    const uint16_t *wave = wave_tab[slot->reg_wf & 3];

    /* the phase's step: the same for the whole block */
    uint32_t f_num = slot->channel->f_num;
    if (slot->reg_vib)
    {
        int range = (f_num >> 7) & 7;
        const uint32_t vibpos = chip->vibpos;
        if (!(vibpos & 3))
        {
            range = 0;
        }
        else if (vibpos & 1)
        {
            range >>= 1;
        }
        range >>= chip->vibshift;
        f_num = (uint16_t)((vibpos & 4) ? f_num - range : f_num + range);
    }
    const uint32_t step = (((f_num << slot->channel->block) >> 1) * mt[slot->reg_mult]) >> 1;
    uint32_t phase = slot->pg_phase;

    const uint32_t env_add = (slot->reg_tl << 2) + (slot->eg_ksl >> kslshift[slot->reg_ksl]) + *slot->trem;
    const int fb = feedback ? slot->channel->fb : 0;
    int32_t o1 = slot->out, o2 = slot->prout; /* the last two samples */
    uint32_t rout = slot->eg_rout;
    uint32_t gen = slot->eg_gen;
    const int key = slot->key != 0;

    int i = 0;
    while (i < n)
    {
        const int reset = key && gen == envelope_gen_num_release;
        uint32_t reg_rate = 0, rate_hi;
        switch (reset ? (uint32_t)envelope_gen_num_attack : gen)
        {
        case envelope_gen_num_attack: reg_rate = slot->reg_ar; break;
        case envelope_gen_num_decay: reg_rate = slot->reg_dr; break;
        case envelope_gen_num_sustain: reg_rate = slot->reg_type ? 0 : slot->reg_rr; break;
        default: reg_rate = slot->reg_rr; break;
        }
        uint8_t tab[16];
        const uint8_t *clock = eg_steps(slot, reg_rate, tab, ck, &rate_hi);

/* one sample's output at envelope e8 (<< 3), then the phase on */
#define OUTPUT(e8)                                                          \
    do {                                                                    \
        uint32_t p = phase >> 9;                                            \
        if (fb) p += (uint32_t)((o2 + o1) >> (9 - fb));                     \
        else if (mod) p += (uint32_t)(int32_t)mod[i];                       \
        o2 = o1;                                                            \
        o1 = op_out(wave, p, (e8));                                         \
        out[i++] = (int16_t)o1;                                             \
        phase += step;                                                      \
    } while (0)

        if (reset || (!key && gen != envelope_gen_num_release))
        {
            /* a key just pressed, or let go: this one sample goes by the stage it was in */
            const uint32_t was = rout;
            const uint32_t sh = clock ? tab[clock[i]] : 0;
            OUTPUT((rout + env_add) << 3);
            if (reset)
            {
                phase = step; /* from 0 */
                if (rate_hi == 0x0f)
                {
                    rout = 0;
                }
                gen = envelope_gen_num_attack;
                continue;
            }
            /* (no key: an attack has no step; decay and sustain have theirs) */
            if (gen != envelope_gen_num_attack)
            {
                if ((was & 0x1f8) == 0x1f8)
                {
                    rout = 0x1ff;
                }
                else if (sh && !(gen == envelope_gen_num_decay && (was >> 4) == slot->reg_sl))
                {
                    rout = (was + (1u << (sh - 1))) & 0x1ff;
                }
            }
            gen = envelope_gen_num_release;
            continue;
        }

        if (gen == envelope_gen_num_attack)
        {
            while (i < n)
            {
                const uint32_t sh = clock ? tab[clock[i]] : 0;
                OUTPUT((rout + env_add) << 3);
                if (!rout)
                {
                    gen = envelope_gen_num_decay;
                    break;
                }
                if (sh && rate_hi != 0x0f)
                {
                    rout = (uint32_t)((int32_t)rout + (~(int32_t)rout >> (4 - sh))) & 0x1ff;
                }
            }
            continue;
        }

        if (gen == envelope_gen_num_decay)
        {
            while (i < n)
            {
                const uint32_t sh = clock ? tab[clock[i]] : 0;
                OUTPUT((rout + env_add) << 3);
                const int off = (rout & 0x1f8) == 0x1f8, down = (rout >> 4) == slot->reg_sl;
                if (off)
                {
                    rout = 0x1ff;
                }
                else if (!down && sh)
                {
                    rout = (rout + (1u << (sh - 1))) & 0x1ff;
                }
                if (down)
                {
                    gen = envelope_gen_num_sustain;
                    break;
                }
            }
            continue;
        }

        /* sustain, release */
        while (clock && i < n && (rout & 0x1f8) != 0x1f8)
        {
            const uint32_t sh = tab[clock[i]];
            OUTPUT((rout + env_add) << 3);
            if (sh)
            {
                rout = (rout + (1u << (sh - 1))) & 0x1ff;
            }
        }
        if (i < n && (rout & 0x1f8) == 0x1f8 && rout != 0x1ff)
        {
            OUTPUT((rout + env_add) << 3);
            rout = 0x1ff;
        }
        if (rout + env_add >= 0x1ff)
        {
            /* silent: 0, or -1 in the wave's negative half */
            while (i < n)
            {
                uint32_t p = phase >> 9;
                if (fb) p += (uint32_t)((o2 + o1) >> (9 - fb));
                else if (mod) p += (uint32_t)(int32_t)mod[i];
                o2 = o1;
                o1 = (int16_t)wave[p & 0x3ff] >> 15;
                out[i++] = (int16_t)o1;
                phase += step;
            }
        }
        else
        {
            const uint32_t e8 = (rout + env_add) << 3;
            while (i < n)
            {
                OUTPUT(e8);
            }
        }
    }
#undef OUTPUT
    slot->out = (int16_t)o1;
    slot->prout = (int16_t)o2;
    slot->eg_rout = (uint16_t)rout;
    slot->eg_gen = (uint8_t)gen;
    slot->pg_phase = phase;
}

/* What opl3.c does at the end of each sample, without the register writes; and
 * what the envelopes' clock was during it. */
static void chip_clock(opl3_chip *chip, eg_clock *ck, int n)
{
    for (int i = 0; i < n; i++)
    {
        ck->slow[i] = chip->eg_state ? chip->eg_add : 0;
        ck->fast[i] = (uint8_t)(chip->eg_timer_lo | (chip->eg_state << 2));
        if (chip->eg_state)
        {
            const uint32_t low = (uint32_t)chip->eg_timer & 0x1fff;
            chip->eg_add = low ? (uint8_t)(__builtin_ctz(low) + 1) : 0;
            chip->eg_timer_lo = (uint8_t)(low & 3);
        }
        if (chip->eg_timerrem || chip->eg_state)
        {
            if (chip->eg_timer == UINT64_C(0xfffffffff))
            {
                chip->eg_timer = 0;
                chip->eg_timerrem = 1;
            }
            else
            {
                chip->eg_timer++;
                chip->eg_timerrem = 0;
            }
        }
        chip->eg_state ^= 1;
    }
}

static uint8_t tremolo_now(const opl3_chip *chip)
{
    return (uint8_t)((chip->tremolopos < 105 ? chip->tremolopos : 210 - chip->tremolopos) >> chip->tremoloshift);
}

void OPL3_GenerateBlocks(opl3_chip *chip, int16_t *out, int n)
{
    while (n > 0)
    {
        if ((chip->rhy & 0x20) || chip->newm)
        {
            int16_t b[4];
            OPL3_Generate4Ch(chip, b);
            *out++ = b[0];
            n--;
            continue;
        }

        /* how far nothing changes for all */
        int len = n < OPL3_BLOCK_MAX ? n : OPL3_BLOCK_MAX;
        const int to_tremolo = 64 - (chip->timer & 0x3f);
        if (len > to_tremolo)
        {
            len = to_tremolo;
        }
        if (chip->tremolo != tremolo_now(chip))
        {
            len = 1; /* (a new depth just written counts from the sample after the next) */
        }
        const opl3_writebuf *w = &chip->writebuf[chip->writebuf_cur];
        if (w->reg & 0x200)
        {
            const uint64_t to_write = w->time < chip->writebuf_samplecnt ? 1 : w->time - chip->writebuf_samplecnt + 1;
            if ((uint64_t)len > to_write)
            {
                len = (int)to_write;
            }
        }

        eg_clock ck;
        int32_t mix[OPL3_BLOCK_MAX + 1];
        chip_clock(chip, &ck, len);
        memset(mix, 0, sizeof(int32_t) * (size_t)(len + 1));
        for (int c = 0; c < 9; c++)
        {
            opl3_channel *ch = &chip->channel[c];
            int16_t a[OPL3_BLOCK_MAX], b[OPL3_BLOCK_MAX];
            const int additive = ch->con & 1;
            const int late = c >= 6; /* operators 15-17 reach the left side one sample late */
            const int32_t before = ch->slotz[1]->out;
            slot_block(ch->slotz[0], &ck, NULL, 1, a, len);
            slot_block(ch->slotz[1], &ck, additive ? NULL : a, 0, b, len);
            if (additive)
            {
                for (int i = 0; i < len; i++)
                {
                    mix[i] += a[i];
                }
            }
            if (late)
            {
                mix[0] += before;
                for (int i = 0; i < len; i++)
                {
                    mix[i + 1] += b[i];
                }
            }
            else
            {
                for (int i = 0; i < len; i++)
                {
                    mix[i] += b[i];
                }
            }
        }
        for (int i = 0; i < len; i++)
        {
            out[i] = OPL3_ClipSample(mix[i]);
        }

        /* the ends of these samples: tremolo, vibrato, registers */
        const uint32_t last = (uint32_t)chip->timer + (uint32_t)len - 1;
        if ((last & 0x3f) == 0x3f)
        {
            chip->tremolopos = (chip->tremolopos + 1) % 210;
        }
        chip->tremolo = tremolo_now(chip);
        if ((last & 0x3ff) == 0x3ff)
        {
            chip->vibpos = (chip->vibpos + 1) & 7;
        }
        chip->timer = (uint16_t)(last + 1);
        chip->writebuf_samplecnt += (uint64_t)len - 1;
        while ((w = &chip->writebuf[chip->writebuf_cur]), w->time <= chip->writebuf_samplecnt)
        {
            if (!(w->reg & 0x200))
            {
                break;
            }
            opl3_writebuf *done = &chip->writebuf[chip->writebuf_cur];
            done->reg &= 0x1ff;
            OPL3_WriteReg(chip, done->reg, done->data);
            chip->writebuf_cur = (chip->writebuf_cur + 1) % OPL_WRITEBUF_SIZE;
        }
        chip->writebuf_samplecnt++;
        out += len;
        n -= len;
    }
}

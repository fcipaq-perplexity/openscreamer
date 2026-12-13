/*
 * fmchip.c - the FM chip in software: Nuked OPL3 (nuked/, by Nuke.YKT,
 * LGPL 2.1 or later), a chip-exact OPL3 that is an OPL2 until it is told
 * otherwise, which music.c never does.
 *
 * The chip makes 49716 samples a second.  They are taken at 44100 and two
 * are averaged for one frame of the mixer's 22050.  A register write is
 * queued two chip samples (40 microseconds) behind the one before, about the
 * time the driver's own write routine took on the card: it wrote the
 * register's number, read the status port six times, wrote the value and
 * read the port 28 times more.
 */
#include <stdint.h>
#include "fmchip.h"
#include "nuked/opl3.h"
#ifdef OS_ESP32
#include "nuked/opl3_blocks.h"      /* the same samples, made in blocks: several times as fast */
#endif
#ifdef MISTER_HYBRID
#include "mister.h"
#endif

static opl3_chip g_chip;
static int       g_ready;
static int       g_core;      /* MISTER: the chip is the core's */
#ifdef OS_ESP32
#define AHEAD 48
static float g_made[AHEAD];   /* frames made ahead (frames_make) */
static int   g_made_n, g_made_at, g_ahead = 1;
#endif

void fmchip_reset(void)
{
#ifdef MISTER_HYBRID
    g_core = mister_fm_start();
#endif
    OPL3_Reset(&g_chip, 44100);
#ifdef OS_ESP32
    OPL3_BlocksReset();
    g_made_n = g_made_at = 0;
#endif
    g_ready = 1;
}

void fmchip_write(int reg, int value)
{
    if (!g_ready) fmchip_reset();
#ifdef MISTER_HYBRID
    if (g_core) { mister_fm_write(reg, value); return; }
#endif
    OPL3_WriteRegBuffered(&g_chip, (uint16_t)(reg & 0xff), (uint8_t)value);
}

#ifdef OS_ESP32
/* ESP32-P4: the frames up to the next time the song may write to the chip (fmchip_ahead), up to
   AHEAD of them, are made in one go.  The chip's 49716 samples are taken at 44100 as
   OPL3_GenerateResampled does it. */

static void frames_make(int n)
{
    static int16_t chip[2 * AHEAD * 2];
    const int32_t ratio = g_chip.rateratio, one = 1 << 10;      /* (RSM_FRAC) */
    int32_t cnt = g_chip.samplecnt;
    const int need = (int)((cnt + (2 * n - 1) * one) / ratio);
    int at = 0, old = g_chip.oldsamples[0], now = g_chip.samples[0];
    OPL3_GenerateBlocks(&g_chip, chip, need);
    for (int i = 0; i < n; i++) {
        int two = 0;
        for (int k = 0; k < 2; k++) {
            while (cnt >= ratio) { old = now; now = chip[at++]; cnt -= ratio; }
            two += (int16_t)((old * (ratio - cnt) + now * cnt) / ratio);
            cnt += one;
        }
        g_made[i] = (float)two * 0.5f;
    }
    g_chip.samplecnt = cnt;
    g_chip.oldsamples[0] = (int16_t)old; g_chip.samples[0] = (int16_t)now;
    g_made_n = n; g_made_at = 0;
}

void fmchip_ahead(int frames)
{
    g_ahead = frames < 1 ? 1 : frames > AHEAD ? AHEAD : frames;
}
#endif

float fmchip_frame(void)
{
    if (!g_ready || g_core) return 0.0f;
#ifdef OS_ESP32
    if (g_made_at >= g_made_n) frames_make(g_ahead);
    return g_made[g_made_at++];
#endif
    int16_t a[2], b[2];
    OPL3_GenerateResampled(&g_chip, a);
    OPL3_GenerateResampled(&g_chip, b);
    return (float)(a[0] + b[0]) * 0.5f;
}

void fmchip_at(int frame)
{
#ifdef MISTER_HYBRID
    mister_fm_at(frame);
#else
    (void)frame;
#endif
}

void fmchip_gain(float gain)
{
#ifdef MISTER_HYBRID
    mister_fm_gain(gain);
#else
    (void)gain;
#endif
}

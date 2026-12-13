/*
 * Is nuked/opl3_blocks.c the same as nuked/opl3.c, sample by sample?
 *   cc -O2 -fsanitize=undefined,address -o /tmp/t tools/test_opl3_blocks.c && /tmp/t
 * Two chips get the same registers at the same times (notes, key-offs, every kind of
 * instrument, tremolo and vibrato depths, lone odd writes); one is run sample by sample, the
 * other in blocks of odd lengths.
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../port/src/nuked/opl3_blocks.c"

static opl3_chip A, B;

static void both(int reg, int v)
{
    OPL3_WriteRegBuffered(&A, (uint16_t)reg, (uint8_t)v);
    OPL3_WriteRegBuffered(&B, (uint16_t)reg, (uint8_t)v);
}

int main(void)
{
    static int16_t out[400];
    long n = 0, loud = 0;
    int peak = 0;
    double ta = 0, tb = 0;
    OPL3_BlocksReset();
    for (unsigned seed = 1; seed <= 60; seed++) {
        srand(seed);
        OPL3_Reset(&A, 44100);
        OPL3_Reset(&B, 44100);
        both(0x01, 0x20);
        both(0xbd, seed % 3 ? 0xc0 : 0);
        for (int step = 0; step < 3000; step++) {
            const int v = rand() % 9, m = (v / 3) * 8 + v % 3, kind = rand() % 12;
            if (kind < 4) { /* an instrument and a note */
                for (int o = m; o <= m + 3; o += 3) {
                    both(0x20 + o, rand());
                    both(0x40 + o, o == m ? rand() : rand() & 0xcf);
                    both(0x60 + o, rand() | (rand() % 3 ? 0x80 : 0));
                    both(0x80 + o, rand());
                    both(0xe0 + o, rand());
                }
                both(0xc0 + v, rand());
                both(0xa0 + v, rand());
                both(0xb0 + v, (rand() & 0x1f) | 0x20);
            } else if (kind < 7) both(0xb0 + v, rand() & 0x1f);
            else if (kind == 7) both(0xa0 + v, rand());
            else if (kind == 8) both(0x40 + rand() % 22, rand());
            else if (kind == 9) both(0xbd, rand() & 0xc0);
            else if (kind == 10) both(0x20 + rand() % 22 + 0x20 * (rand() % 4), rand());
            int len = rand() % 8 == 0 ? rand() % 4000 : rand() % 400;
            while (len > 0) {
                int k = 1 + rand() % 300;
                if (k > len) k = len;
                clock_t t0 = clock();
                OPL3_GenerateBlocks(&B, out, k);
                clock_t t1 = clock();
                static int16_t ref[400];
                for (int i = 0; i < k; i++) {
                    int16_t b[4];
                    OPL3_Generate4Ch(&A, b);
                    ref[i] = b[0];
                }
                ta += (double)(clock() - t1); tb += (double)(t1 - t0);
                for (int i = 0; i < k; i++) {
                    if (ref[i] != out[i]) {
                        printf("DIFFERENT: seed %u step %d sample %ld: %d, blocks %d\n", seed, step, n + i, ref[i], out[i]);
                        return 1;
                    }
                    if (ref[i] > 100 || ref[i] < -100) loud++;
                    if (abs(ref[i]) > peak) peak = abs(ref[i]);
                }
                n += k; len -= k;
            }
        }
    }
    printf("the same: %ld samples (%ld of them loud, peak %d); %.1f times as fast here\n", n, loud, peak, ta / tb);
    return 0;
}

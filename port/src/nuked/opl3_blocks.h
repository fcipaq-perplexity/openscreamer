/*
 * opl3_blocks.h - Nuked OPL3 in blocks, for slow processors (see opl3_blocks.c).
 */
#ifndef OPL3_BLOCKS_H
#define OPL3_BLOCKS_H

#include "opl3.h"

#define OPL3_BLOCK_MAX 64

/* Once after OPL3_Reset(): the tables. */
void OPL3_BlocksReset(void);

/* The next n (any number) samples at the chip's own 49716 Hz, the left side only:
 * what n calls of OPL3_Generate() would give in buf[0]. */
void OPL3_GenerateBlocks(opl3_chip *chip, int16_t *out, int n);

#endif

/*
 * memcpy/memmove caller tracer (CONFIG_OS_PROFILER only).
 *
 * The PC sampler shows *that* time goes into memcpy, not who calls it. With
 * -Wl,--wrap=memcpy/memmove every call lands here first; copies of at least
 * MEMTRACE_MIN_BYTES are counted per return address. Runs from IRAM with its
 * table in internal RAM and no locks (racy counts are fine for a profile), so
 * it is safe to call from anywhere, including with the flash cache disabled.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "memtrace.h"

#define MEMTRACE_MIN_BYTES 256
#define MT_BITS 8
#define MT_SIZE (1u << MT_BITS)

typedef struct {
    uint32_t caller;
    uint32_t calls;
    uint64_t bytes;
} mt_entry_t;

static DRAM_ATTR mt_entry_t s_mt[MT_SIZE];
static DRAM_ATTR uint32_t s_mt_dropped;

void *__real_memcpy(void *dst, const void *src, size_t n);
void *__real_memmove(void *dst, const void *src, size_t n);

static IRAM_ATTR void mt_add(uint32_t caller, size_t n)
{
    uint32_t h = (caller >> 1) * 2654435761u >> (32 - MT_BITS);
    for (uint32_t i = 0; i < 16; i++) {
        mt_entry_t *e = &s_mt[(h + i) & (MT_SIZE - 1)];
        if (e->caller == caller || e->caller == 0) {
            e->caller = caller;
            e->calls++;
            e->bytes += n;
            return;
        }
    }
    s_mt_dropped++;
}

IRAM_ATTR void *__wrap_memcpy(void *dst, const void *src, size_t n)
{
    if (n >= MEMTRACE_MIN_BYTES) {
        mt_add((uint32_t)__builtin_return_address(0), n);
    }
    return __real_memcpy(dst, src, n);
}

IRAM_ATTR void *__wrap_memmove(void *dst, const void *src, size_t n)
{
    if (n >= MEMTRACE_MIN_BYTES) {
        mt_add((uint32_t)__builtin_return_address(0), n);
    }
    return __real_memmove(dst, src, n);
}

static int by_bytes_desc(const void *a, const void *b)
{
    const mt_entry_t *x = a, *y = b;
    return (x->bytes < y->bytes) - (x->bytes > y->bytes);
}

void memtrace_report(int top)
{
    static mt_entry_t snap[MT_SIZE];
    __real_memcpy(snap, s_mt, sizeof(snap));
    memset(s_mt, 0, sizeof(s_mt));
    qsort(snap, MT_SIZE, sizeof(snap[0]), by_bytes_desc);
    for (int i = 0; i < top && snap[i].bytes; i++) {
        /* caller = return address; addr2line maps it to the calling line */
        printf("MEMCPY %08x %u %u\n", (unsigned)snap[i].caller, (unsigned)snap[i].calls,
               (unsigned)(snap[i].bytes / 1024));
    }
    if (s_mt_dropped) {
        printf("MEMCPY dropped %u\n", (unsigned)s_mt_dropped);
        s_mt_dropped = 0;
    }
}

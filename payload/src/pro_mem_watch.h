/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_MEM_WATCH_H
#define PRO_MEM_WATCH_H
#include <stdint.h>

#define PRO_MEM_MAGIC 0x574D454Du /* "MEMW" */
enum { PRO_MEM_MOVIE = 33 };

/* Peaks since the slot started. Little-endian. seq is odd while a tap writes: read again. */
typedef struct {
    uint32_t magic, version, bytes, seq, calls;
    uint32_t heap_low[2];   /* least free bytes seen in stock's two heaps, at these calls only */
    struct { uint16_t peak, all, waits, refused; } movie[PRO_MEM_MOVIE];
} ProMemWatch;
extern ProMemWatch g_pro_mem_watch;
#endif

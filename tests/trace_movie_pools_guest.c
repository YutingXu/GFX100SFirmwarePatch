/* SPDX-License-Identifier: GPL-2.0-only
 * ARM-only metadata checks for the isolated eight-entry Unicorn experiment.
 * The fixture owns a frozen command and the synthetic, index-paired frame.
 * No stock hooks, I/O, task control, pixel reads or writes. */
#include <stdint.h>

#define LOAD(addr) (*(const volatile uint32_t *)(uintptr_t)(addr))
#define BYTE(addr) (*(const volatile uint8_t *)(uintptr_t)(addr))
#define PA(addr) ((uint64_t)LOAD(addr) | (uint64_t)LOAD((addr)+4)<<32)

enum {
    FRAME0 = 0x02f3cdc8, FRAME_BYTES = 0x7fe0,
    ROWS = 0x042d0000, NOTICE = 0x042e0000, COMMAND = 0x02d78090,
    /* Frozen descriptor copy after the stock setters and getters. */
    VECTOR = 0x02a7ceec, TABLE = 0x02a7cf48, PITCH = 7936, OFFSET = 66*PITCH+128,
    SIZE = PITCH*3072
};

/* Called only by trace_movie_pools.c. The notice and all trusted records
 * live at fixture addresses. Validate pointer identity before any load.
 * Return the matched descriptor, or zero without entering a consumer. */
uint32_t check_movie_notice(uint32_t notice, uint32_t mode) {
    if (mode < 3 || mode > 8 || BYTE(0x02fecd64) != mode ||
        BYTE(0x0399b348) != 5 || notice != NOTICE ||
        (LOAD(NOTICE) & 0xff00ffff) != 0x2000126e ||
        LOAD(NOTICE+4) != 4 || LOAD(NOTICE+8) != NOTICE+16) return 0;
    uint32_t dir = 0x02734da0 + (33*mode+25)*8;
    if (LOAD(dir) != 8 || LOAD(dir+4) != ROWS ||
        LOAD(dir+8) != 10 || LOAD(dir+12) != 0x02724d80 ||
        LOAD(COMMAND+8) != 0x02267e84 || LOAD(COMMAND+0x1c) != 8 ||
        LOAD(COMMAND+0x48) != 0x0329fdf0 || LOAD(VECTOR) != 8 ||
        LOAD(TABLE+0x400) != 8) return 0;
    uint32_t frame = LOAD(NOTICE+16), matched = 0;
    for (unsigned i=0; i<8; ++i) {
        uint32_t row = ROWS+48*i, info = FRAME0+FRAME_BYTES*i;
        uint64_t base = (i&1 ? 0x101000000ull : 0xbaf9c000ull) + (i/2)*SIZE;
        uint64_t aux = (i&1 ? 0x106e56000ull : 0xc0df2000ull) + (i/2)*0xa10000;
        uint32_t p = TABLE-16+16*i;
        if (LOAD(COMMAND+0x20+4*i) != info || LOAD(VECTOR+4+4*i) != info ||
            LOAD(row) != (i&1)+1 || LOAD(row+4) != (uint32_t)base ||
            PA(row+8) != base || PA(row+16) != base ||
            LOAD(row+24) != SIZE || LOAD(row+28) != PITCH ||
            LOAD(row+32) != PITCH || LOAD(row+36) != 3072 ||
            PA(p+0x10) != base+OFFSET || LOAD(p+0x18) != SIZE-OFFSET ||
            PA(p+0x210) != aux || LOAD(p+0x218) != 0xa10000 ||
            PA(0x02724d80+48*i+16) != aux ||
            LOAD(0x02724d80+48*i+24) != 0xa10000) return 0;
        if (frame == info) {
            if (LOAD(info) != i || PA(info+8) != base+OFFSET || LOAD(info+24) != PITCH) return 0;
            matched = row;
        }
    }
    /* Reject stale tail entries even if both counts say eight. */
    for (unsigned i=8; i<10; ++i) {
        uint32_t p = TABLE-16+16*i;
        if (LOAD(COMMAND+0x20+4*i) || LOAD(VECTOR+4+4*i) || PA(p+0x10) || LOAD(p+0x18) ||
            PA(p+0x210) || LOAD(p+0x218)) return 0;
    }
    return matched;
}

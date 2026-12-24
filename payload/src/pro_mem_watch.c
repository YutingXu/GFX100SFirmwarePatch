/* SPDX-License-Identifier: GPL-2.0-only
 * Peaks, waits and refusals of stock 2.13 movie buffers. Developer builds only (--mem-watch).
 *
 * Every tap sits on a call that stock makes while it holds memory semaphore 0x79, so taps never
 * overlap. They read stock's tables, write only g_pro_mem_watch, and then run stock's call with the
 * original registers. No lock, wait, allocation or device access.
 *
 * The still pools have no taps: their calls lie one task message from a power path, and
 * power_guard.py refuses them. What stock itself keeps about them can be read over USB instead:
 *   0x039A6D38, 0x039A6D3C  rows in use, small and large table (stock stops for good beyond 148 and 512)
 *   0x0399DB70, 0x0399FBD0  the rows, 56 bytes each: pool at +2, size in bytes at +0x20
 *   0x0399B349 + 65*pool    one bit for each buffer in use
 *   0x039A6D40, 0x039A6BD0  tasks that wait, and a list of 2 bytes each: pool, task
 * Those are values of the moment. Stock keeps no peak and no count of refusals. */
#include <stdint.h>
#include "pro_mem_watch.h"
#include "pro_room.h"

PRO_ROOM_BSS ProMemWatch g_pro_mem_watch;
#define W g_pro_mem_watch
_Static_assert(sizeof(ProMemWatch) == 292, "The Mac reader expects 292 bytes");

#ifndef MEM_AT
#define MEM_AT(a) ((const volatile void *)(uintptr_t)(a))
#endif
#define WORD(a) (*(const volatile uint32_t *)MEM_AT(a))
#define BYTE(a) (*(const volatile uint8_t *)MEM_AT(a))

static void begin(void) {
    W.seq++;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (W.magic != PRO_MEM_MAGIC) {
        W.magic = PRO_MEM_MAGIC;
        W.version = 2;
        W.bytes = sizeof(W);
        W.heap_low[0] = W.heap_low[1] = 0xffffffffu;
    }
    uint32_t a = WORD(0x0007C138), b = WORD(0x0007C18C);
    if (a < W.heap_low[0]) W.heap_low[0] = a;
    if (b < W.heap_low[1]) W.heap_low[1] = b;
    W.calls++;
}
static void end(void) {
    __atomic_thread_fence(__ATOMIC_RELEASE);
    W.seq++;
}

PRO_ROOM_CODE __attribute__((used)) void pro_mem_movie_wait(uint32_t type) {
    if (type >= PRO_MEM_MOVIE) return;
    begin();
    if (W.movie[type].waits != 0xffff) W.movie[type].waits++;
    end();
}

/* The end of a movie request that got as far as the queue. */
PRO_ROOM_CODE __attribute__((used)) void pro_mem_movie_done(uint32_t type, uint32_t granted) {
    if (type >= PRO_MEM_MOVIE) return;
    begin();
    if (!(granted & 255)) {
        if (W.movie[type].refused != 0xffff) W.movie[type].refused++;
    } else if (BYTE(0x02FECD64) <= 8) {
        uint32_t queue = WORD(0x02D88A6C + 4*type), size = 0xB4;
        if (queue == 0x78B06000 + type*size) {
            uint32_t used = WORD(queue + 12), all = WORD(queue + 16);
            if (used <= all && all <= 0xffff) {
                if (used > W.movie[type].peak) W.movie[type].peak = (uint16_t)used;
                W.movie[type].all = (uint16_t)all;
            }
        }
    }
    end();
}

#if defined(__arm__)
/* These sites are plain calls, so the usual trampoline (which changes r12) is enough. */
#define MEM_TAP(name, args, work, target) \
    __attribute__((naked)) void name(void) { \
        __asm__ volatile( \
            "push {r0-r3, ip, lr}\n" args \
            "bl " #work "\n" \
            "pop {r0-r3, ip, lr}\n" \
            "ldr pc, =" #target "\n"); \
    }
MEM_TAP(pro_mem_tap_wait, "mov r0, r4\n", pro_mem_movie_wait, 0x012b6094)
MEM_TAP(pro_mem_tap_done, "mov r0, r4\nmov r1, r6\n", pro_mem_movie_done, 0x012b6884)
#endif

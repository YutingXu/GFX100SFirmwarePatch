/* SPDX-License-Identifier: GPL-2.0-only
 * The two limits every build with the 500, 600 and 720 Mb/s rows needs.
 *
 * Stock collects one second of a clip in one buffer of pool type 22. The stock
 * buffers hold 71,360,512 bytes in Full HD and 135,557,120 in 4K. Group
 * movie_buffers gives Full HD the larger size (packer/movie_buffers.py). The
 * limit is not a build option: it reads the pool directory the camera is using,
 * so without the larger rows in memory Full HD stays at 500 Mb/s.
 *
 * Before each frame stock 0x0233305C tests that the frame still fits, and ends
 * the recording if not. That test does not count the space in front of the
 * frames, so pro_movie_chunk_bound checks the real end at the copy, and then
 * ends the recording the way stock does when it has no free buffer left.
 *
 * packer/movie_guard.py checks both limits and the pool layout in every build. */
#include <stdint.h>
#include "pro_movie_limit.h"

#define R8(a)  (*(const volatile uint8_t *)(uintptr_t)(a))
#define R32(a) (*(const volatile uint32_t *)(uintptr_t)(a))
enum { RUNNING_SIZE = 0x02d64ec0u+0x6cu, POOL_STATE = 0x02d6a7b4u, POOL_MODE = 0x02fecd64u,
       MODES = 9, TYPES = 33, TYPE_CHUNK = 22, ROW_BYTES = 48, NO_MODE = 0xff };

const ProMovieLimits g_pro_movie_limits = {0x02734da0u, 0x93240u, 3u};

/* Does a second at this rate fit every one-second buffer of the pool mode? */
static uint32_t mode_fits(uint32_t mode, uint32_t bps) {
    const volatile ProMovieLimits *m = &g_pro_movie_limits;
    if (mode >= MODES) return 0u;
    uint32_t entry = m->directory+8u*(TYPES*mode+TYPE_CHUNK), n = R32(entry), row = R32(entry+4u);
    uint32_t second = bps >> 3, need = second+(second >> m->over_shift)+m->front_bytes;
    if (n-1u >= 64u || (row & 3u) || row < 0x02600000u || row >= 0x02a00000u) return 0u;
    for (; n; --n, row += ROW_BYTES) if (R32(row+24u) < need) return 0u;
    return 1u;
}

/* Modes 3 to 8 are the 4K layouts and share one list of these buffers. */
static uint32_t size_mode(uint32_t size) { return size == 7u ? 0u : size == 8u ? 3u : NO_MODE; }

uint32_t pro_movie_size_fits(uint32_t size, uint32_t bps) { return mode_fits(size_mode(size), bps); }

/* For the encoder. With the movie pools open, the mode that is really open.
 * The caller falls back to 500 Mb/s, so up to 500 the answer is always yes:
 * this limit must never raise a rate. The build check proves that 500 fits. */
uint32_t pro_movie_rate_fits(uint32_t bps) {
    if (bps <= 500000000u) return 1u;
    uint32_t open = R8(POOL_STATE)-2u <= 1u, mode = R8(POOL_MODE);
    return mode_fits(open ? (mode == 0u || mode >= 3u ? mode : NO_MODE) : size_mode(R8(RUNNING_SIZE)), bps);
}

/* As stock ends a clip when it has no free buffer left. */
void pro_movie_end_clip(void) {
    uint32_t clip = R32(0x02f3bdecu);   /* stock's open clip, the block it sets the flag in */
    if (clip && clip != ~0u) ((void (*)(void))(uintptr_t)0x0232ff00u)();
}

/* list[1] is where the frame goes. One that would pass the end of the buffer is
 * left out: no copy, length 0 in the size table. Stock 0x0232FF00 sets its flag
 * for a full queue, so the clip stops there with the stock warning instead of
 * going on with a frame missing. */
uint32_t pro_movie_chunk_bound(uint32_t rec, uint32_t *list, uint32_t length, uint32_t *dropped) {
    uint32_t c = R32(rec+0x7678), at = list[1]-R32(c+0x90), size = R32(c+0xa0);
    if (at <= size && length <= size-at) return length;
    list[0] = 0u; ++*dropped;
    pro_movie_end_clip();
    return 0u;
}

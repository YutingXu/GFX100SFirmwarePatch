/* SPDX-License-Identifier: GPL-3.0-only
 * Offline display experiment. Estimate translation between two 128x128 luma frames.
 * The caller owns frame timing and target validity. Never returns a focus measurement.
 */
#include <stdint.h>
#include "pro_af_follow.h"

static int magnitude(int x) { return x < 0 ? -x : x; }

/* Byte loads are valid for any alignment. The ARM build permits unaligned
 * loads from normal frame RAM. No dependency on NEON or an external memcpy. */
static unsigned sad8(const uint8_t *a, const uint8_t *b) {
    unsigned cost = 0;
    for (int y = 0; y < 8; ++y) {
#if defined(__arm__) && defined(__ARM_FEATURE_DSP)
        for (int x = 0; x < 8; x += 4) {
            uint32_t p, q;
            __builtin_memcpy(&p, a+x, 4);
            __builtin_memcpy(&q, b+x, 4);
            __asm__("usada8 %0, %1, %2, %3" : "=r"(cost) : "r"(p), "r"(q), "r"(cost));
        }
#else
        for (int x = 0; x < 8; ++x) cost += magnitude(a[x] - b[x]);
#endif
        if (y != 7) { a += 128; b += 128; }
    }
    return cost;
}

/* Test up to five patches. Two agreeing patches are required for a shift.
 * Return 0 when evidence is insufficient. In that case the box is untouched. */
int gfx_af_shift(const uint8_t *prev, const uint8_t *curr, AfBox *box) {
    if (!prev || !curr || !box || (unsigned)box->x >= 4096 || (unsigned)box->y >= 4096 ||
        box->w < 1 || box->w > 4096 || box->h < 1 || box->h > 4096) return 0;
    int xs[5], ys[5], count = 0;
    int cx = box->x / 32, cy = box->y / 32;
    int sx = box->w / 128, sy = box->h / 128;
    for (int i = 0; i < 5; ++i) {
        if ((i == 1 || i == 2) && sx < 4) continue;
        if (i >= 3 && sy < 4) continue;
        int x = cx + (i == 1 ? -sx : i == 2 ? sx : 0) - 4;
        int y = cy + (i == 3 ? -sy : i == 4 ? sy : 0) - 4;
        if (x < 7 || x > 113 || y < 7 || y > 113) continue;
        int off = y*128+x;
        const uint8_t *p = prev+off;
        int lo = 255, hi = 0;
        for (int j = 0; j < 8; ++j) {
            int v = p[j*129];
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        if (hi-lo < 12) continue;
        int bx = 0, by = 0;
        unsigned best = 0xffffffffu;
        for (int step = 2; step; --step) {
            int u = bx, v = by, r = step == 2 ? 6 : 1;
            for (int dy = v-r; dy <= v+r; dy += step) {
                for (int dx = u-r; dx <= u+r; dx += step) {
                    unsigned cost = sad8(p, curr+(off+dy*128+dx)) +
                                    6u*(magnitude(dx)+magnitude(dy));
                    if (cost < best) { best = cost; bx = dx; by = dy; }
                }
            }
        }
        if (best > 64*24) continue;
        xs[count] = bx;
        ys[count++] = by;
    }
    int votes = 1, best_x = 0, best_y = 0;
    for (int i = 0; i < count; ++i) {
        int n = 0, dx = 0, dy = 0;
        for (int j = 0; j < count; ++j) {
            if (magnitude(xs[i]-xs[j]) <= 1 && magnitude(ys[i]-ys[j]) <= 1) {
                ++n;
                dx += xs[j];
                dy += ys[j];
            }
        }
        if (n > votes) { votes = n; best_x = dx*32/n; best_y = dy*32/n; }
    }
    if (votes < 2 || (unsigned)(box->x+best_x) >= 4096 ||
        (unsigned)(box->y+best_y) >= 4096) return 0;
    box->x += best_x;
    box->y += best_y;
    return votes;
}

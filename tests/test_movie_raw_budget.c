/* The budget of the next RAW picture. SPDX-License-Identifier: GPL-2.0-only
 * test_movie_raw_budget.py cuts the table and the three budget functions out of pro_movie_raw.c into BODY. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include BODY
static const uint32_t rates[] = {24u, 25u, 30u};
/* A picture of a noisy scene: larger than its budget, by the same share. */
static uint32_t size(uint32_t a, uint32_t b, uint32_t share) { return (uint32_t)((uint64_t)k_area[a].w/768u*(k_area[a].h/6u)*b*share/100u); }

/* Seconds of a clip on a card of `card` MB/s until stock needs a ninth one-second buffer, 600 if it never does. */
static uint32_t clip(uint32_t a, uint32_t f, uint32_t card, uint32_t share, uint32_t follow) {
    double end[601] = {0}; uint32_t b = full_budget(a, f);
    for (uint32_t s = 0u; s < 600u; ++s) {
        double bytes = 6e5; uint32_t busy = 0u;
        for (uint32_t i = 0u; i < f; ++i) {
            uint32_t used = 1u; for (uint32_t k = s > 9u ? s-9u : 0u; k < s; ++k) used += end[k] > s+(double)i/f;
            uint32_t x = follow ? slow_budget(b, a, f, used) : b, n = size(a, x, share);
            bytes += n; b = next_budget(x, a, f, n);
        }
        end[s] = (s && end[s-1u] > s+1u ? end[s-1u] : s+1u)+bytes/(card*1e6);
        for (uint32_t k = s > 9u ? s-9u : 0u; k <= s; ++k) busy += end[k] > s+1u;
        if (busy >= 8u) return s+1u;
    }
    return 600u;
}

int main(void) {
    for (uint32_t a = 0u; a < 3u; ++a) for (uint32_t r = 0u; r < 3u; ++r) {
        uint32_t f = rates[r], full = full_budget(a, f), most = k_area[a].most*24u/f, b = full;
        if (!a && f == 30u) continue;                                   /* RAW 4K ends at 25p */
        assert(!(full & 15u) && full >= (uint32_t)BUDGET_MIN && full <= (uint32_t)BUDGET);
        for (uint32_t n = 0u; n < 9000000u; n += 4099u) for (uint32_t x = BUDGET_SLOW; x <= full; x += 16u) {
            uint32_t y = next_budget(x, a, f, n);
            assert(!(y & 15u) && y >= (most ? (uint32_t)BUDGET_MIN : full) && y <= full);
            if (most && n > most) assert(y <= x || y == (uint32_t)BUDGET_MIN);
            if (n && n <= most) assert(y > x || y == full);
        }
        for (uint32_t used = 0u; used < 12u; ++used) for (uint32_t x = BUDGET_MIN; x <= full; x += 16u) {
            uint32_t y = slow_budget(x, a, f, used);
            assert(!(y & 15u) && y <= x && y >= (uint32_t)BUDGET_SLOW);
            if (!most || used <= 3u || used > 8u) assert(y == x);       /* a card that keeps up changes nothing */
            if (most && (used == 7u || used == 8u)) assert(y == (uint32_t)BUDGET_SLOW);
        }
        if (!most) { assert(full == (uint32_t)BUDGET); continue; }
        for (uint32_t k = 0u; k < 60u; ++k) b = next_budget(b, a, f, size(a, b, 100u));
        assert(b == full);                                              /* a calm scene keeps the full budget */
        uint32_t back = 0u; b = BUDGET_SLOW; while (b != full) { b = next_budget(b, a, f, size(a, b, 100u)); ++back; } assert(back <= 24u);
        uint64_t sum = 0u; b = full;                                    /* a scene 20 % over its budget: the mean stays under the card's rate */
        for (uint32_t k = 0u; k < 240u; ++k) { uint32_t n = size(a, b, 120u); sum += n; b = next_budget(b, a, f, n); }
        printf("%ux%u %up: budget %u, %.1f MB/s, 20 %% over it %.1f MB/s, limit %.1f; back after %u pictures; seconds on a card of 45, 55, 60, 80, 90 MB/s:",
               k_area[a].w, k_area[a].h, f, full, size(a, full, 104u)*(double)f/1e6, (double)sum/240*f/1e6, (double)most*f/1e6, back);
        for (uint32_t c = 0u; c < 5u; ++c) {
            static const uint32_t card[] = {45u, 55u, 60u, 80u, 90u}; uint32_t with = clip(a, f, card[c], 104u, 1u), without = clip(a, f, card[c], 104u, 0u);
            assert(with >= without && (card[c] < 90u || without == 600u)); printf(" %u (%u)", with, without);
        }
        puts("");
        assert((double)sum/240 <= most*1.02 || full < 1500u);           /* at 29.97p the lowest budget is nearly reached already */
    }
    puts("budget: OK"); return 0;
}

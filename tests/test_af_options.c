/* SPDX-License-Identifier: GPL-2.0-only
 * AF-S SWEEP and EYE CHOICE: what they return, and that the USB counters say so. */
#include "pro_af_options.h"
#include <assert.h>
#include <string.h>

uint8_t g_pro_af_option[AFOPT_COUNT];
static uint32_t param, eye;
uint32_t stock_param(uint32_t key) { assert(key == 7); return param; }
int stock_eye_pair(const uint8_t *f, const uint8_t *i, uint32_t w, uint32_t h, uint16_t *p) { (void)f; (void)i; (void)w; (void)h; (void)p; return 1; }
int gfx_eye_pair_retry(const uint8_t *f, const uint8_t *i, uint32_t w, uint32_t h, uint16_t *p) { return stock_eye_pair(f, i, w, h, p); }
uint32_t stock_eye_pick(uint32_t w, uint32_t h, const uint8_t *f, const uint16_t *p, uint32_t s, uint32_t v) {
    (void)w; (void)h; (void)f; (void)p; (void)s; (void)v; return eye;
}
uint32_t gfx_af_sweep_samples(uint32_t key);
uint32_t gfx_af_eye_pick(uint32_t, uint32_t, const uint8_t *, const uint16_t *, uint32_t, uint32_t);

static void uses(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    const uint32_t *u = g_pro_af_uses + (a >> 31 ? AFCNT_EYE : AFCNT_SWEEP);
    assert(u[0] == (a & 0xFFFF) && u[1] == b && u[2] == c && u[3] == d);
}

int main(void) {
    static const struct { uint32_t option, stock, want; } sweep[] = {
        {0, 6, 6}, {1, 6, 4}, {1, 4, 4}, {1, 3, 3}, {2, 6, 3}, {2, 2, 2}, {0, 1, 1}};
    uint32_t limited = 0;
    for (uint32_t i = 0; i < sizeof sweep / sizeof *sweep; ++i) {
        g_pro_af_option[AFOPT_SWEEP] = (uint8_t)sweep[i].option; param = sweep[i].stock;
        assert(gfx_af_sweep_samples(7) == sweep[i].want);
        limited += sweep[i].want != sweep[i].stock;
        uses(i + 1, limited, sweep[i].stock, sweep[i].want);
    }
    /* Box 100..300, 100..300. Both eyes to the right of its middle: eye 1, the left one, is nearer the middle. */
    uint16_t face[10] = {100, 100, 0, 0, 0, 200, 200}, turned[4] = {200, 180, 270, 180}, square[4] = {165, 180, 235, 180}, one[4] = {200, 180, 0, 0};
    const uint8_t *f = (const uint8_t *)face; const uint32_t E = 1u << 31;
    struct { uint32_t option, stock, setting, previous; const uint16_t *p; uint32_t want, chosen; } c[] = {
        {0, 2, 3, 0, turned, 2, 0}, {1, 2, 3, 0, turned, 1, 1}, {2, 2, 3, 0, turned, 2, 1}, {2, 1, 3, 0, turned, 2, 1},
        {1, 2, 3, 1, square, 1, 1}, {1, 2, 3, 0, square, 2, 1}, {1, 2, 1, 0, turned, 2, 0}, {1, 2, 3, 0, one, 2, 0}, {1, 0, 3, 0, turned, 0, 0}};
    uint32_t chosen = 0, other = 0;
    for (uint32_t i = 0; i < sizeof c / sizeof *c; ++i) {
        g_pro_af_option[AFOPT_EYE_CHOICE] = (uint8_t)c[i].option; eye = c[i].stock;
        assert(gfx_af_eye_pick(640, 480, f, c[i].p, c[i].setting, c[i].previous) == c[i].want);
        chosen += c[i].chosen; other += c[i].want != c[i].stock;
        uses(E | (i + 1), chosen, other, c[i].want);
    }
    assert(!g_pro_af_uses[AFCNT_RETRY] && !g_pro_af_uses[AFCNT_RETRY_FOUND]);
    return 0;
}

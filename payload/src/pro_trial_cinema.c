/* SPDX-License-Identifier: GPL-2.0-only
 * Self-contained movie candidate checks. No live gate, ring, shadow, menu
 * or telemetry access. A pass verifies the private plan and its guard. */
#include "pro_format_hooks.h"
#include "pro_gate_table.h"

#ifdef PRO_FEATURE_TESTS
#if defined(__arm__) && defined(__clang__)
#define TRIAL_SCALAR __attribute__((target("no-neon,no-d32")))
#else
#define TRIAL_SCALAR
#endif

#if defined(__arm__)
/* Read only the known 2.13 tables. Cross-check the request selector before
 * looking up geometry. A mismatch must never become a new source address. */
static uint32_t stock_geometry(unsigned option) {
    static const uint8_t request[] = {161,161,61,140,204};
    static const uint8_t layout[] = {30,30,2,21,19};
    static const uint8_t timing[] = {2,2,0,2,5};
    unsigned i=option-1u;
    const uint8_t *q=(const uint8_t *)(uintptr_t)(0x028de98cu+12u*request[i]);
    if (q[0]!=1 || q[1]!=layout[i] || q[2]!=timing[i]) return 0;
    const uint16_t *g=(const uint16_t *)(uintptr_t)(0x0275b60cu+58u*layout[i]);
    if (option==3u) return g[0]==11776 && g[12]==11664 && g[13]==6364;
    if (option==4u) return g[16]==1553 && g[17]==583;
    if (option==5u) return g[16]==3882 && g[17]==582;
    /* Playback closes the movie pools, so every table is stock here. */
    return pro_gate_table_loaded() == PRO_GATE_TABLE_STOCK;
}
#else
/* Host controls match the UHD and FHD clocks. Unused fields are synthetic. */
static const uint32_t rows[2][16] = {
    {0x04020800, 0x0bb50001, [5]=0xa5a5a5a5, [10]=30000, 30000, 1001, 30, 48048, 153},
    {0x01020700, 0x095d0001, [5]=0x5a5a5a5a, [10]=24000, 24000, 1001, 24, 48048, 153}
};
#endif

/* Width in the low half, height in the high half. The last column gives
 * Q12 steps, padded S03 x and start line, or missing columns and rows. */
static const uint32_t known[5][8] = {
    {0x0b400f00, 0x0b600f2a, 0x002600a1, 2997, 30000, 30000, 0x001e03e9, 0x102d102c},
    {0x08700b40, 0x0b600f2a, 0x002600a1, 2997, 30000, 30000, 0x001e03e9, 0x15921591},
    {0x08700f00, 0x08a02e00, 0x0001003d, 2997, 30000, 30000, 0x001e03e9, 0x0d170f80},
    {0x04380780, 0x04440f2a, 0x0014006f, 7500, 75000, 75000, 0x004b03e8, 0},
    {0x02d00500, 0x02460f2a, 0x001e00cc,12000,120000,120000, 0x007803e8, 0x008a0000}
};

static inline uint32_t le32(const uint8_t *b) {
    return b[0] | (uint32_t)b[1]<<8 | (uint32_t)b[2]<<16 | (uint32_t)b[3]<<24;
}

TRIAL_SCALAR uint32_t pro_trial_cinema(uint32_t option, uint32_t detail[8]) {
    if (!detail || !option || option > 5u) return 0;
    uint32_t og = option <= 3u ? option : 0u;
    uint32_t hf = option >= 4u ? option - 3u : 0u;
#if defined(__arm__)
    /* Stock movie rows 27 (UHD 29.97) and 55 (FHD 23.976). */
    if (!stock_geometry(option)) return 0;
    const uint8_t *ref = (const uint8_t *)(uintptr_t)(0x028dc99cu+64u*(hf ? 55u : 27u));
#else
    const uint8_t *ref = (const uint8_t *)rows[hf != 0];
#endif
    ProFmtMovieStaticCandidate info;
    ProFmtMovRow64 stock, out;
    for (unsigned i = 0; i < sizeof stock.raw; ++i) {
        stock.raw[i] = ref[i];
        out.raw[i] = 0xa5;
    }
    uint32_t reason = pro_format_movie_static_candidate(og, hf, &info);
    uint32_t prepared = pro_format_movie_prepare_row(&out, stock.raw, og, hf);
    uint32_t strip = og == PRO_FMT_OG_4K_CROP_1TO1;
    if (prepared != !strip) return 0;
    for (unsigned i = 0; i < sizeof stock.raw; ++i) {
        if (stock.raw[i] != ref[i]) return 0;
        if (strip) {
            if (out.raw[i] != 0xa5) return 0;
        } else if (i < 6u || (i >= 8u && i < 40u)) {
            if (out.raw[i] != ref[i]) return 0;
        }
    }
    /* S03 keeps the UHD timing. Its sensor experiment must never produce
     * a movie-row remap or claim that a different selector is installed. */
    const uint8_t *r = strip ? stock.raw : out.raw;
    detail[0] = info.target_wh;
    detail[1] = info.active_wh;
    detail[2] = info.request | (reason << 16);
    detail[3] = le32(r+4) >> 16;
    detail[4] = le32(r+0x28);
    detail[5] = le32(r+0x2c);
    uint32_t delta = le32(r+0x30), samples = le32(r+0x34);
    if (delta > 65535u || samples > 65535u || le32(r+0x38) != 48u*delta ||
        le32(r+0x3c) != (strip ? 153u : hf ? 156u : 183u)) return 0;
    detail[6] = delta | (samples << 16);
    uint32_t w = info.target_wh & 65535u, h = info.target_wh >> 16;
    uint32_t sw = info.active_wh & 65535u, sh = info.active_wh >> 16;
    if (w < 2u || h < 2u || !sw || !sh) return 0;
    if (strip) {
        if (sw < w || sh != h+48u || sh > 6364u) return 0;
        uint32_t x = (sw-w)/2u, first = 1273u + (6364u-sh)/2u;
        if (x != PRO_FMT_IMX461_CROP4K_OFF_X || first != PRO_FMT_IMX461_CROP4K_VSTART)
            return 0;
        detail[7] = x | (first << 16);
    } else if (hf) {
        detail[7] = (w > sw ? w-sw : 0u) | ((h > sh ? h-sh : 0u) << 16);
    } else {
        uint32_t dx = ((sw-1u)<<12)/(w-1u), dy = ((sh-1u)<<12)/(h-1u);
        detail[7] = dx | (dy << 16);
    }
    /* Repeat with the inconsistent movie/video clock that broke playback.
     * For S03 the valid control is the underlying UHD row. */
    stock.raw[0x2c] ^= 1u;
    if (pro_format_movie_prepare_row(&out, stock.raw, strip ? 1u : og, hf)) return 0;
    for (unsigned i = 0; i < 8; ++i)
        if (detail[i] != known[option-1u][i]) return 0;
    return 1;
}
#endif

/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Firmware 2.13 — Standalone Rear LCD 60Hz, LCDC1 Hardware Color
 * Profiles (+0x418..+0x4d4), and Native Touch-in-Menus Engine
 *
 * Build constraints:
 *   - ARMv7 Cortex-A7 freestanding (-mfpu=vfpv3-d16 -mfloat-abi=softfp)
 *   - ZERO floating-point / VFP / NEON instructions (ZERO D16..D31 touched!)
 *   - ZERO libc dependencies, ZERO 64-bit EABI division helpers
 *   - Stack usage strictly < 256 bytes per function
 *   - ZERO SPI NOR / NVRAM / BKUP / OLED-LCD SPI bias writes
 */

#include "pro_display_touch_60hz.h"

#ifndef PRO_SHARED_STATE
#  if defined(__arm__) && !defined(PRO_AB_HOST_TEST)
#    define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#  else
#    define PRO_SHARED_STATE
#  endif
#endif

/* ============================================================================
 * Internal Freestanding Helpers (Zero libc)
 * ========================================================================== */

static int32_t pro_iabs32(int32_t v) {
    return (v < 0) ? -v : v;
}

/* ============================================================================
 * 1. Rear LCD 60.00 Hz / 59.94 Hz
 * ========================================================================== */

static inline void pro_disp_dmb_sy(void) {
#if defined(__arm__)
    __asm__ volatile("dmb sy" ::: "memory");
#endif
}

/* Stock keeps the panel's refresh rate as one index in its display state, and picks
 * it by the screen it is about to open: 2 (50 Hz) for Live View in the stills
 * position, 3 or 4 for movie, and the running one for anything else, switch-off
 * included. Playback opens by itself, always with index 1 (59.94 Hz). Index 11 is
 * 60.00 Hz. Returns our index for Live View in the stills position, or stock's. */
uint32_t pro_lcd_rate_index(uint32_t mode, uint32_t screen, uint32_t index, const uint8_t *rows) {
    if (mode != PRO_LCD_HZ_60_00 && mode != PRO_LCD_HZ_59_94) return index;
    if (screen != 0x84u && screen != 0x9Cu && screen != 0xAAu) return index;
    if (index != 1u && index != 2u && index != 11u) return index;
    const uint32_t ours = mode == PRO_LCD_HZ_60_00 ? 11u : 1u;
    const uint8_t *row = rows + 4u*ours;        /* index, rate, clock row, spare */
    if (rows[8] != 2u || rows[9] != 2u || row[0] != ours) return index;
    return row[1] == (mode == PRO_LCD_HZ_60_00 ? 10u : 1u) ? ours : index;
}

/* ============================================================================
 * 2. 0% CPU Hardware LCDC1 Display Color Profiles (+0x418..+0x4d4)
 *
 * Strictly digital registers ONLY:
 *   - +0x418..+0x42c (6x u32): 3x3 Q10 s12 CCM
 *       +0x418 = [M00 (11:0)] | [M01 (27:16)]
 *       +0x41C = [M02 (11:0)] (upper bits preserved)
 *       +0x420 = [M10 (11:0)] | [M11 (27:16)]
 *       +0x424 = [M12 (11:0)] (upper bits preserved)
 *       +0x428 = [M20 (11:0)] | [M21 (27:16)]
 *       +0x42C = [M22 (11:0)] (upper bits preserved)
 *   - +0x448..+0x48c (18x u32): 1D LUT Bank 0 (2 spacing hdr + 16 knot words)
 *   - +0x490..+0x4d4 (18x u32): 1D LUT Bank 1 (2 spacing hdr + 16 knot words)
 *
 * ZERO touches to OLED/LCD SPI voltage, bias, or timing registers!
 * ========================================================================== */

/* Profile CCMs (Q10, row-major). Row sums verified in unit tests! */
static const ProCcm3x3 k_profile_ccm[PRO_COLOR_PROF_COUNT] = {
    /* 0: STOCK FUJI (Identity — exact saved stock restored verbatim) */
    {{ 1024,    0,    0,
          0, 1024,    0,
          0,    0, 1024 }},

    /* 1: NEUTRAL D65 / STUDIO sRGB (0.90x chroma restraint, exact row sum = 1024) */
    {{  952,   60,   12,
         30,  982,   12,
         30,   60,  934 }},

    /* 2: VIVID / SUNLIGHT (+15% Rec.709 chroma saturation, exact row sum = 1024) */
    {{ 1144, -109,  -11,
        -33, 1068,  -11,
        -33, -109, 1166 }},

    /* 3: WARM 5500K (R=+4%, G=0%, B=-7% gentle white-point trim + subtle warmth) */
    {{ 1054,   12,    0,
          8, 1016,    0,
          0,   16,  936 }},

    /* 4: COOL 7500K (R=-6%, G=0%, B=+5% clean cool white-point trim) */
    {{  962,    0,    0,
          0, 1024,    0,
          0,   10, 1066 }},

    /* 5: SOFT ROLL-OFF (0.94x gentle filmic chroma, exact row sum = 1024) */
    {{  980,   36,    8,
         18,  998,    8,
         18,   36,  970 }}
};

/* Target row sums in Q10 for each profile (1024 = exact white preservation) */
static const int16_t k_profile_row_sums[PRO_COLOR_PROF_COUNT][3] = {
    { 1024, 1024, 1024 },  /* 0: STOCK */
    { 1024, 1024, 1024 },  /* 1: NEUTRAL D65 */
    { 1024, 1024, 1024 },  /* 2: VIVID / SUNLIGHT */
    { 1066, 1024,  952 },  /* 3: WARM 5500K */
    {  962, 1024, 1076 },  /* 4: COOL 7500K */
    { 1024, 1024, 1024 }   /* 5: SOFT ROLL-OFF */
};

/*
 * The two tone tables of the display controller, 32 rising 10-bit points each. The
 * camera's own points are read from its driver, never stored here. These are only the
 * segment widths that stock 2.13 uses. The offsets below were made for them.
 */
#define PRO_LUT0_HDR0  0x44556677u
#define PRO_LUT0_HDR1  0x00000044u
#define PRO_LUT1_HDR0  0x66665555u
#define PRO_LUT1_HDR1  0x00000066u

/* Signed 10-bit tone deltas per profile across the 32 knots (range -18..+28, monotonicity enforced!) */
static const int8_t k_lut_delta[PRO_COLOR_PROF_COUNT][PRO_LCDC1_LUT_KNOT_COUNT] = {
    /* 0: STOCK (zero delta) */
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },

    /* 1: NEUTRAL D65 / STUDIO sRGB (gentle linear shadow accuracy) */
    { 0, -2, -3, -4, -4, -3, -2, -2, -1, -1,  0,  0,  0,  0,  0,  0,
      0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 },

    /* 2: VIVID / SUNLIGHT (outdoor shadow/midtone lift + crisp highlight punch) */
    { 0,  8, 16, 22, 26, 28, 28, 26, 24, 22, 20, 18, 16, 15, 14, 13,
     12, 11, 10,  9,  8,  7,  6,  5,  4,  3,  2,  1,  1,  0,  0,  0 },

    /* 3: WARM 5500K (subtle filmic shadow toe) */
    { 0, -2, -3, -3, -2, -1,  0,  1,  2,  2,  2,  2,  2,  1,  1,  1,
      0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 },

    /* 4: COOL 7500K (crisp midtone clarity) */
    { 0,  2,  4,  6,  6,  6,  5,  4,  4,  3,  3,  2,  2,  2,  1,  1,
      1,  1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 },

    /* 5: SOFT ROLL-OFF (smooth highlight shoulder compressing upper 30% gently) */
    { 0,  2,  4,  5,  6,  6,  5,  4,  3,  2,  0, -2, -4, -6, -8,-10,
    -12,-14,-16,-17,-18,-18,-18,-17,-16,-14,-12,-10, -8, -5, -2,  0 }
};

static int16_t pro_sign_ext_12(uint32_t v) {
    v &= 0x0FFFu;
    if (v & 0x0800u) {
        return (int16_t)((int32_t)v - 4096);
    }
    return (int16_t)v;
}

int16_t pro_ccm_clamp_s12(int32_t val) {
    if (val < PRO_CCM_S12_MIN) return (int16_t)PRO_CCM_S12_MIN;
    if (val > PRO_CCM_S12_MAX) return (int16_t)PRO_CCM_S12_MAX;
    return (int16_t)val;
}

void pro_color_init(ProDisplayColorState *st) {
    if (!st) return;
    uint8_t *raw = (uint8_t *)st;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(*st); i++) {
        raw[i] = 0u;
    }
}

void pro_ccm_unpack_regs(const uint32_t regs[PRO_LCDC1_CCM_REG_COUNT], ProCcm3x3 *out) {
    if (!regs || !out) return;
    out->m[0] = pro_sign_ext_12(regs[0]);
    out->m[1] = pro_sign_ext_12(regs[0] >> 16);
    out->m[2] = pro_sign_ext_12(regs[1]);

    out->m[3] = pro_sign_ext_12(regs[2]);
    out->m[4] = pro_sign_ext_12(regs[2] >> 16);
    out->m[5] = pro_sign_ext_12(regs[3]);

    out->m[6] = pro_sign_ext_12(regs[4]);
    out->m[7] = pro_sign_ext_12(regs[4] >> 16);
    out->m[8] = pro_sign_ext_12(regs[5]);
}

void pro_ccm_pack_regs(
    const ProCcm3x3 *ccm,
    const uint32_t prev_regs[PRO_LCDC1_CCM_REG_COUNT],
    uint32_t out_regs[PRO_LCDC1_CCM_REG_COUNT]
) {
    if (!ccm || !out_regs) return;
    uint32_t p0 = prev_regs ? prev_regs[0] : 0u;
    uint32_t p1 = prev_regs ? prev_regs[1] : 0u;
    uint32_t p2 = prev_regs ? prev_regs[2] : 0u;
    uint32_t p3 = prev_regs ? prev_regs[3] : 0u;
    uint32_t p4 = prev_regs ? prev_regs[4] : 0u;
    uint32_t p5 = prev_regs ? prev_regs[5] : 0u;

    uint32_t c[9];
    for (uint32_t i = 0u; i < 9u; i++) {
        int16_t clamped = pro_ccm_clamp_s12((int32_t)ccm->m[i]);
        c[i] = (uint32_t)clamped & 0x0FFFu;
    }

    /* Preserve reserved bits [15:12] and [31:28] (and [31:12] on odd registers) */
    out_regs[0] = (p0 & 0xF000F000u) | c[0] | (c[1] << 16);
    out_regs[1] = (p1 & 0xFFFFF000u) | c[2];
    out_regs[2] = (p2 & 0xF000F000u) | c[3] | (c[4] << 16);
    out_regs[3] = (p3 & 0xFFFFF000u) | c[5];
    out_regs[4] = (p4 & 0xF000F000u) | c[6] | (c[7] << 16);
    out_regs[5] = (p5 & 0xFFFFF000u) | c[8];
}

void pro_ccm_compose_normalized(
    const ProCcm3x3 *stock,
    const ProCcm3x3 *profile,
    const int16_t target_row_sum[3],
    ProCcm3x3 *out
) {
    if (!stock || !profile || !target_row_sum || !out) return;

    for (uint32_t r = 0u; r < 3u; r++) {
        int32_t row[3];
        for (uint32_t c = 0u; c < 3u; c++) {
            int32_t acc = (int32_t)stock->m[r * 3u + 0u] * (int32_t)profile->m[0u * 3u + c]
                        + (int32_t)stock->m[r * 3u + 1u] * (int32_t)profile->m[1u * 3u + c]
                        + (int32_t)stock->m[r * 3u + 2u] * (int32_t)profile->m[2u * 3u + c];
            /* Signed round-to-nearest >> 10 */
            if (acc >= 0) {
                row[c] = (acc + 512) >> 10;
            } else {
                row[c] = -(((-acc) + 512) >> 10);
            }
        }

        /* Clamp each term to s12 [-2048, +2047] first */
        for (uint32_t c = 0u; c < 3u; c++) {
            row[c] = (int32_t)pro_ccm_clamp_s12(row[c]);
        }

        /*
         * Absorb any Q10 rounding residue (or clamp residue) onto the diagonal
         * term while staying strictly inside [-2048, +2047]. If diagonal hits
         * the clamp ceiling, scale the whole row proportionally to fit!
         */
        int32_t sum = row[0] + row[1] + row[2];
        int32_t target = (int32_t)target_row_sum[r];
        int32_t err = target - sum;
        int32_t diag_try = row[r] + err;
        if (diag_try >= PRO_CCM_S12_MIN && diag_try <= PRO_CCM_S12_MAX) {
            row[r] = diag_try;
        } else {
            /* Fallback: keep diagonal clamped and distribute small residual if possible */
            row[r] = (int32_t)pro_ccm_clamp_s12(diag_try);
            int32_t rem = target - (row[0] + row[1] + row[2]);
            for (uint32_t c = 0u; c < 3u && rem != 0; c++) {
                if (c == r) continue;
                int32_t cand = row[c] + rem;
                int32_t clamped = (int32_t)pro_ccm_clamp_s12(cand);
                rem -= (clamped - row[c]);
                row[c] = clamped;
            }
        }

        out->m[r * 3u + 0u] = pro_ccm_clamp_s12(row[0]);
        out->m[r * 3u + 1u] = pro_ccm_clamp_s12(row[1]);
        out->m[r * 3u + 2u] = pro_ccm_clamp_s12(row[2]);
    }
}

/* The camera's own table with a profile's offsets. A table that we don't know stays as it is. */
void pro_color_build_lut_bank(
    const uint32_t stock[PRO_LCDC1_LUT_BANK_WORDS],
    uint32_t profile_id,
    uint32_t bank_idx,
    uint32_t out_words[PRO_LCDC1_LUT_BANK_WORDS]
) {
    if (!stock || !out_words) return;
    uint32_t known = profile_id < (uint32_t)PRO_COLOR_PROF_COUNT &&
                     stock[0] == (bank_idx == 0u ? PRO_LUT0_HDR0 : PRO_LUT1_HDR0) &&
                     stock[1] == (bank_idx == 0u ? PRO_LUT0_HDR1 : PRO_LUT1_HDR1);
    for (uint32_t w = 0u, prev = 0u; w < PRO_LCDC1_LUT_BANK_WORDS; w++) {
        out_words[w] = stock[w];
        if (w < 2u) continue;
        uint32_t k0 = stock[w] & 0xFFFFu, k1 = stock[w] >> 16;
        if (k0 > 1023u || k1 > 1023u || k0 < prev || k1 < k0) known = 0u;
        prev = k1;
    }
    if (!known) return;

    int32_t prev = 0;
    for (uint32_t i = 0u; i < PRO_LCDC1_LUT_KNOT_COUNT; i++) {
        const uint32_t shift = (i & 1u) * 16u, w = 2u + i / 2u;
        int32_t v = (int32_t)((stock[w] >> shift) & 0x3FFu) + k_lut_delta[profile_id][i];
        if (v > 1023) v = 1023;
        if (v < prev) v = prev;
        prev = v;
        out_words[w] = (out_words[w] & ~(0xFFFFu << shift)) | ((uint32_t)v << shift);
    }
}

static void pro_color_write_ccm(
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx_opt,
    const uint32_t ccm_regs[PRO_LCDC1_CCM_REG_COUNT]
) {
    /* Update driver ctx shadow BEFORE MMIO so any VBLANK ISR reload sees new profile first! */
    if (lcdc1_ctx_opt != (uint8_t *)0 && (((uintptr_t)lcdc1_ctx_opt) & 3u) == 0u) {
        uint32_t *ctx_ccm = (uint32_t *)(void *)(lcdc1_ctx_opt + PRO_LCDC1_CTX_CCM_OFF);
        for (uint32_t i = 0u; i < PRO_LCDC1_CCM_REG_COUNT; i++) {
            ctx_ccm[i] = ccm_regs[i];
        }
        pro_disp_dmb_sy();
    }
    /* Strictly digital LCDC1 +0x418..+0x42c (CCM) */
    uint32_t ccm_word_base = PRO_LCDC1_CCM_REG_OFF >> 2;
    for (uint32_t i = 0u; i < PRO_LCDC1_CCM_REG_COUNT; i++) {
        lcdc1_mmio[ccm_word_base + i] = ccm_regs[i];
    }
    pro_disp_dmb_sy();
}

static void pro_color_write_lut_bank(
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx_opt,
    uint32_t bank_idx,
    const uint32_t bank_words[PRO_LCDC1_LUT_BANK_WORDS]
) {
    /* Update driver ctx shadow BEFORE MMIO so VBLANK refresh never reverts half-written LUTs */
    if (lcdc1_ctx_opt != (uint8_t *)0 && (((uintptr_t)lcdc1_ctx_opt) & 3u) == 0u) {
        uint32_t ctx_off = (bank_idx == 0u) ? PRO_LCDC1_CTX_LUT0_OFF : PRO_LCDC1_CTX_LUT1_OFF;
        uint32_t *ctx_lut = (uint32_t *)(void *)(lcdc1_ctx_opt + ctx_off);
        for (uint32_t i = 0u; i < PRO_LCDC1_LUT_BANK_WORDS; i++) {
            ctx_lut[i] = bank_words[i];
        }
        pro_disp_dmb_sy();
    }
    /* Strictly digital LCDC1 +0x448..+0x48c (bank 0) or +0x490..+0x4d4 (bank 1) */
    uint32_t word_off = (PRO_LCDC1_LUT0_REG_OFF >> 2) + bank_idx * PRO_LCDC1_LUT_BANK_WORDS;
    for (uint32_t i = 0u; i < PRO_LCDC1_LUT_BANK_WORDS; i++) {
        lcdc1_mmio[word_off + i] = bank_words[i];
    }
    pro_disp_dmb_sy();
}

/* The three parts, handled one by one: matrix, table 0, table 1. */
static const struct { uint16_t reg, ctx; uint8_t words, saved; } k_part[3] = {
    { PRO_LCDC1_CCM_REG_OFF,  PRO_LCDC1_CTX_CCM_OFF,  PRO_LCDC1_CCM_REG_COUNT,  0u },
    { PRO_LCDC1_LUT0_REG_OFF, PRO_LCDC1_CTX_LUT0_OFF, PRO_LCDC1_LUT_BANK_WORDS, 0u },
    { PRO_LCDC1_LUT1_REG_OFF, PRO_LCDC1_CTX_LUT1_OFF, PRO_LCDC1_LUT_BANK_WORDS, PRO_LCDC1_LUT_BANK_WORDS }
};

static uint32_t *pro_color_saved(ProDisplayColorState *st, uint32_t part) {
    return part == 0u ? st->saved_ccm_regs : st->saved_lut_regs + k_part[part].saved;
}

/* What we write for a profile, from the saved originals. Profile 0: the originals. */
static void pro_color_part(ProDisplayColorState *st, uint32_t part, uint32_t profile,
                           uint32_t out[PRO_LCDC1_LUT_BANK_WORDS]) {
    const uint32_t *saved = pro_color_saved(st, part);
    if (profile == (uint32_t)PRO_COLOR_PROF_STOCK_FUJI) {
        for (uint32_t i = 0u; i < k_part[part].words; i++) out[i] = saved[i];
    } else if (part == 0u) {
        ProCcm3x3 composed;
        pro_ccm_compose_normalized(&st->stock_ccm, &k_profile_ccm[profile],
                                   k_profile_row_sums[profile], &composed);
        pro_ccm_pack_regs(&composed, saved, out);
    } else {
        pro_color_build_lut_bank(saved, profile, part - 1u, out);
    }
}

static uint32_t pro_color_same(const volatile uint32_t *at, const uint32_t *want, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) if (at[i] != want[i]) return 0u;
    return 1u;
}

static void pro_color_save(ProDisplayColorState *st, uint32_t part, const volatile uint32_t *from) {
    uint32_t *saved = pro_color_saved(st, part);
    for (uint32_t i = 0u; i < k_part[part].words; i++) saved[i] = from[i];
    if (part != 0u) return;
    pro_ccm_unpack_regs(st->saved_ccm_regs, &st->stock_ccm);
    /* An all-zero matrix (test buffer): start from identity. */
    if ((int32_t)st->stock_ccm.m[0] + st->stock_ccm.m[4] + st->stock_ccm.m[8] == 0) {
        st->stock_ccm = k_profile_ccm[PRO_COLOR_PROF_STOCK_FUJI];
    }
}

/* A slot with older code left a profile on and didn't pass on the originals.
 * Remember its values as foreign, so that they are never taken for stock's. */
void pro_color_adopt_foreign(ProDisplayColorState *st, const uint8_t *lcdc1_ctx) {
    for (uint32_t p = 0u; p < 3u; p++) {
        pro_color_save(st, p, (const volatile uint32_t *)(const void *)(lcdc1_ctx + k_part[p].ctx));
    }
    st->active_profile = (uint8_t)PRO_COLOR_PROF_STOCK_FUJI;
    st->reserved[1] = 7u;
    st->saved_valid = 1u;
}

/* Stock keeps its own copy of these registers in the driver context and loads
 * the display from it. We write ours to both. So a part of that copy that is
 * still ours means the saved originals stand, on whichever panel. Anything else
 * was written by stock and is the new original. Stock fills all of its copy before
 * it loads the first register (0125B7EC), so the copy is never half done here. */
uint32_t pro_color_apply_profile(
    ProDisplayColorState *st,
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx,
    uint32_t profile_id
) {
    if (!st || !lcdc1_mmio || !lcdc1_ctx || (((uintptr_t)lcdc1_ctx) & 3u) != 0u ||
        profile_id >= (uint32_t)PRO_COLOR_PROF_COUNT) {
        return 0u;
    }
    uint32_t words[PRO_LCDC1_LUT_BANK_WORDS];
    uint32_t fresh = 0u;
    for (uint32_t p = 0u; p < 3u; p++) {
        const volatile uint32_t *reg = lcdc1_mmio + (k_part[p].reg >> 2);
        const volatile uint32_t *ctx = (const volatile uint32_t *)(void *)(lcdc1_ctx + k_part[p].ctx);
        const uint8_t foreign = (uint8_t)(st->reserved[1] & (1u << p));
        if (st->saved_valid != 0u) {
            pro_color_part(st, p, st->active_profile, words);
            if (pro_color_same(ctx, words, k_part[p].words)) continue;
            /* Stock has new values, but the display block still shows ours. */
            if ((st->active_profile != 0u || foreign) &&
                pro_color_same(reg, words, k_part[p].words)) return 0u;
        }
        pro_color_save(st, p, ctx);
        st->reserved[1] = (uint8_t)(st->reserved[1] & ~(1u << p));
        fresh |= 1u << p;
    }
    st->saved_valid = 1u;
    if (st->reserved[1] != 0u) return 0u;       /* originals not known yet */
    if (fresh == 0u && st->active_profile == (uint8_t)profile_id) return 1u;

    for (uint32_t p = 0u; p < 3u; p++) {
        if (profile_id == (uint32_t)PRO_COLOR_PROF_STOCK_FUJI && (fresh & (1u << p))) continue;
        pro_color_part(st, p, profile_id, words);
        if (p == 0u) pro_color_write_ccm(lcdc1_mmio, lcdc1_ctx, words);
        else pro_color_write_lut_bank(lcdc1_mmio, lcdc1_ctx, p - 1u, words);
    }
    st->active_profile = (uint8_t)profile_id;
    return 1u;
}

/* ============================================================================
 * 3. Native Touch-in-Menus Engine (I2C 0x55 1024x768 -> ui_menu_cmd)
 * ========================================================================== */

/* Layout geometry on 1024x768 native 1:1 Rear LCD */
#define MAIN_TAB_MAX_X        145u
#define MAIN_LIST_TOP_Y       64u
#define MAIN_LIST_BOT_Y       688u   /* 624 px = 8 rows x 78 px */
#define MAIN_ROW_H            78u
#define MAIN_TAB_COUNT        7u
#define MAIN_TAB_H            89u    /* 7 tabs across [64, 687) */
#define MAIN_SCROLL_MIN_X     960u
#define MAIN_SCROLL_MID_Y     376u

#define DRIVE_COL_MAX_X       280u
#define DRIVE_TOP_Y           48u
#define DRIVE_BOT_Y           728u   /* 680 px = 10 items x 68 px */
#define DRIVE_ROW_H           68u
#define DRIVE_ROW_COUNT       10u

#define QMENU_MIN_X           32u
#define QMENU_MAX_X           992u   /* 960 px = 4 cols x 240 px */
#define QMENU_COL_W           240u
#define QMENU_MIN_Y           80u
#define QMENU_MAX_Y           688u   /* 608 px = 4 rows x 152 px */
#define QMENU_ROW_H           152u

/* Gesture thresholds */
#define TOUCH_DRAG_START_PX   24
#define TOUCH_DRAG_STEP_PX    78
#define TOUCH_SWIPE_BACK_PX   96
#define TOUCH_FLICK_MIN_PX    110
#define TOUCH_FLICK_MAX_MS    260u
#define TOUCH_DBL_TAP_MS      380u
#define TOUCH_STALE_DROP_MS   1500u  /* Recover automatically if I2C UP packet was dropped */
#define TOUCH_MAX_CMDS_STEP   10u    /* Covers full 10-row Drive column delta (|delta| = 9) */

enum {
    GEST_NONE       = 0u,
    GEST_DRAG_V     = 1u,
    GEST_SWIPE_BACK = 2u,
    GEST_Q_SWIPE    = 3u
};

enum {
    TAP_ZONE_NONE  = 0u,
    TAP_ZONE_MAIN  = 1u,
    TAP_ZONE_DRIVE = 2u,
    TAP_ZONE_QMENU = 3u
};

void pro_touch_menu_init(ProTouchMenuState *st) {
    if (!st) return;
    uint8_t *raw = (uint8_t *)st;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(*st); i++) {
        raw[i] = 0u;
    }
}

void pro_touch_menu_set_mode(
    ProTouchMenuState *st,
    uint32_t menu_mode,
    uint8_t cur_tab,
    uint8_t cur_row,
    uint8_t q_col,
    uint8_t q_row
) {
    if (!st) return;
    if (menu_mode > (uint32_t)PRO_TMENU_QMENU) {
        menu_mode = (uint32_t)PRO_TMENU_CLOSED;
    }
    st->menu_mode = (uint8_t)menu_mode;
    st->tracking = 0u;
    st->gesture_kind = GEST_NONE;
    st->drag_accum_y = 0;
    st->drag_emitted = 0u;
    st->last_tap_valid = 0u;
    st->cursor_synced = 1u;
    st->active_tab = (cur_tab < MAIN_TAB_COUNT) ? cur_tab : 0u;
    if (menu_mode == (uint32_t)PRO_TMENU_DRIVE) {
        st->active_row = (cur_row < DRIVE_ROW_COUNT) ? cur_row : 0u;
    } else {
        st->active_row = (cur_row < 8u) ? cur_row : 0u;
    }
    st->q_col = (q_col < 4u) ? q_col : 0u;
    st->q_row = (q_row < 4u) ? q_row : 0u;
}

void pro_touch_menu_mark_external_nav(ProTouchMenuState *st) {
    if (!st) return;
    st->cursor_synced = 0u;
    st->last_tap_valid = 0u;
}

void pro_touch_menu_sync_cursor(
    ProTouchMenuState *st,
    uint8_t cur_tab,
    uint8_t cur_row,
    uint8_t q_col,
    uint8_t q_row
) {
    if (!st) return;
    st->active_tab = (cur_tab < MAIN_TAB_COUNT) ? cur_tab : 0u;
    if (st->menu_mode == (uint8_t)PRO_TMENU_DRIVE) {
        st->active_row = (cur_row < DRIVE_ROW_COUNT) ? cur_row : 0u;
    } else {
        st->active_row = (cur_row < 8u) ? cur_row : 0u;
    }
    st->q_col = (q_col < 4u) ? q_col : 0u;
    st->q_row = (q_row < 4u) ? q_row : 0u;
    st->cursor_synced = 1u;
}

uint32_t pro_touch_menu_is_open_flag(uint32_t stock_menu_word) {
    return (stock_menu_word != 0u) ? 1u : 0u;
}

uint32_t pro_touch_menu_is_native_open(const uint8_t *menu_ctx_ptr) {
    if (!menu_ctx_ptr) return 0u;
    /* Guard against passing direct u8 flag *(u8*)0x01B08A24 == 1 as a pointer (prevents Data Abort!) */
    if ((uintptr_t)menu_ctx_ptr < (uintptr_t)0x00040000u) {
        return 1u;
    }
    return (menu_ctx_ptr[PRO_MENU_CTX_OPEN_OFF] != 0u) ? 1u : 0u;
}

static uint32_t pro_emit(
    ProTouchMenuState *st,
    ProMenuCmdSink sink,
    void *sink_user,
    uint32_t cmd,
    uint32_t menu_handle,
    uint32_t arg2,
    uint32_t *budget_emitted
) {
    if (*budget_emitted >= TOUCH_MAX_CMDS_STEP) return 0u;
    (*budget_emitted)++;
    st->cmds_emitted++;
    if (sink != (ProMenuCmdSink)0) {
        (void)sink(cmd, menu_handle, arg2, 0u, sink_user);
    }
    return 1u;
}

static void pro_emit_delta(
    ProTouchMenuState *st,
    ProMenuCmdSink sink,
    void *sink_user,
    uint32_t menu_handle,
    int32_t delta,
    uint32_t pos_cmd,
    uint32_t neg_cmd,
    uint32_t *emitted
) {
    uint32_t cmd = (delta > 0) ? pos_cmd : neg_cmd;
    uint32_t steps = (uint32_t)pro_iabs32(delta);
    for (uint32_t i = 0u; i < steps && *emitted < TOUCH_MAX_CMDS_STEP; i++) {
        (void)pro_emit(st, sink, sink_user, cmd, menu_handle, 1u, emitted);
    }
}

static uint32_t pro_handle_tap_main(
    ProTouchMenuState *st,
    uint16_t x,
    uint16_t y,
    uint32_t time_ms,
    uint32_t menu_handle,
    ProMenuCmdSink sink,
    void *sink_user,
    uint32_t *emitted
) {
    /* Bottom-left BACK zone */
    if (x < MAIN_TAB_MAX_X && y >= MAIN_LIST_BOT_Y) {
        st->last_tap_valid = 0u;
        (void)pro_emit(st, sink, sink_user, PRO_MCMD_BACK, menu_handle, 1u, emitted);
        return *emitted;
    }

    /* Left Tab Bar (x < 145, 7 tabs) */
    if (x < MAIN_TAB_MAX_X && y >= MAIN_LIST_TOP_Y && y < MAIN_LIST_BOT_Y) {
        uint32_t tab = (uint32_t)(y - MAIN_LIST_TOP_Y) / MAIN_TAB_H;
        if (tab >= MAIN_TAB_COUNT) tab = MAIN_TAB_COUNT - 1u;
        int32_t delta = (int32_t)tab - (int32_t)st->active_tab;
        if (delta != 0) {
            pro_emit_delta(
                st, sink, sink_user, menu_handle, delta,
                PRO_MCMD_TAB_DOWN, PRO_MCMD_TAB_UP, emitted
            );
            st->active_tab = (uint8_t)tab;
            st->active_row = 0u;
        }
        st->last_tap_valid = 0u;
        return *emitted;
    }

    /* Right Scroll Rail (x >= 960): Page Up / Page Down */
    if (x >= MAIN_SCROLL_MIN_X && y >= MAIN_LIST_TOP_Y && y < MAIN_LIST_BOT_Y) {
        uint32_t cmd = (y < MAIN_SCROLL_MID_Y) ? PRO_MCMD_PAGE_UP : PRO_MCMD_PAGE_DOWN;
        st->last_tap_valid = 0u;
        (void)pro_emit(st, sink, sink_user, cmd, menu_handle, 1u, emitted);
        return *emitted;
    }

    /* Main 8-Row List Area */
    if (x >= MAIN_TAB_MAX_X && x < MAIN_SCROLL_MIN_X &&
        y >= MAIN_LIST_TOP_Y && y < MAIN_LIST_BOT_Y) {
        uint32_t row = (uint32_t)(y - MAIN_LIST_TOP_Y) / MAIN_ROW_H;
        if (row > 7u) row = 7u;

        uint32_t is_dbl = (st->last_tap_valid &&
                           st->last_tap_zone == TAP_ZONE_MAIN &&
                           st->last_tap_idx == (uint8_t)row &&
                           (time_ms - st->last_tap_ms) <= TOUCH_DBL_TAP_MS) ? 1u : 0u;

        if ((st->cursor_synced && (uint8_t)row == st->active_row) || is_dbl) {
            (void)pro_emit(st, sink, sink_user, PRO_MCMD_OK, menu_handle, 1u, emitted);
            st->last_tap_valid = 0u;
        } else {
            int32_t delta = (int32_t)row - (int32_t)st->active_row;
            if (delta != 0) {
                pro_emit_delta(
                    st, sink, sink_user, menu_handle, delta,
                    PRO_MCMD_DOWN, PRO_MCMD_UP, emitted
                );
            }
            st->active_row = (uint8_t)row;
            st->cursor_synced = 1u;
            st->last_tap_valid = 1u;
            st->last_tap_zone = TAP_ZONE_MAIN;
            st->last_tap_idx = (uint8_t)row;
            st->last_tap_ms = time_ms;
        }
    }
    return *emitted;
}

static uint32_t pro_handle_tap_drive(
    ProTouchMenuState *st,
    uint16_t x,
    uint16_t y,
    uint32_t time_ms,
    uint32_t menu_handle,
    ProMenuCmdSink sink,
    void *sink_user,
    uint32_t *emitted
) {
    /* Bottom-left BACK zone */
    if (x < MAIN_TAB_MAX_X && y >= DRIVE_BOT_Y) {
        st->last_tap_valid = 0u;
        (void)pro_emit(st, sink, sink_user, PRO_MCMD_BACK, menu_handle, 1u, emitted);
        return *emitted;
    }

    /* Drive left vertical column (up to 10 entries, 8 stock + 2 Pro) */
    if (x < DRIVE_COL_MAX_X && y >= DRIVE_TOP_Y && y < DRIVE_BOT_Y) {
        uint32_t row = (uint32_t)(y - DRIVE_TOP_Y) / DRIVE_ROW_H;
        if (row >= DRIVE_ROW_COUNT) row = DRIVE_ROW_COUNT - 1u;

        uint32_t is_dbl = (st->last_tap_valid &&
                           st->last_tap_zone == TAP_ZONE_DRIVE &&
                           st->last_tap_idx == (uint8_t)row &&
                           (time_ms - st->last_tap_ms) <= TOUCH_DBL_TAP_MS) ? 1u : 0u;

        if ((st->cursor_synced && (uint8_t)row == st->active_row) || is_dbl) {
            (void)pro_emit(st, sink, sink_user, PRO_MCMD_OK, menu_handle, 1u, emitted);
            st->last_tap_valid = 0u;
        } else {
            int32_t delta = (int32_t)row - (int32_t)st->active_row;
            if (delta != 0) {
                pro_emit_delta(
                    st, sink, sink_user, menu_handle, delta,
                    PRO_MCMD_DOWN, PRO_MCMD_UP, emitted
                );
            }
            st->active_row = (uint8_t)row;
            st->cursor_synced = 1u;
            st->last_tap_valid = 1u;
            st->last_tap_zone = TAP_ZONE_DRIVE;
            st->last_tap_idx = (uint8_t)row;
            st->last_tap_ms = time_ms;
        }
        return *emitted;
    }

    /* Right sub-pane tap enters Drive sub-selection (e.g., Pixel Shift / Bracket) */
    if (x >= DRIVE_COL_MAX_X && y >= DRIVE_TOP_Y && y < DRIVE_BOT_Y) {
        st->last_tap_valid = 0u;
        (void)pro_emit(st, sink, sink_user, PRO_MCMD_RIGHT_ENTER, menu_handle, 1u, emitted);
    }
    return *emitted;
}

static uint32_t pro_handle_tap_qmenu(
    ProTouchMenuState *st,
    uint16_t x,
    uint16_t y,
    uint32_t time_ms,
    uint32_t menu_handle,
    ProMenuCmdSink sink,
    void *sink_user,
    uint32_t *emitted
) {
    /* Bottom-left BACK zone */
    if (x < MAIN_TAB_MAX_X && y >= QMENU_MAX_Y) {
        st->last_tap_valid = 0u;
        (void)pro_emit(st, sink, sink_user, PRO_MCMD_BACK, menu_handle, 1u, emitted);
        return *emitted;
    }

    /* 4x4 Quick Menu Grid (16 tiles) */
    if (x >= QMENU_MIN_X && x < QMENU_MAX_X && y >= QMENU_MIN_Y && y < QMENU_MAX_Y) {
        uint32_t col = (uint32_t)(x - QMENU_MIN_X) / QMENU_COL_W;
        uint32_t row = (uint32_t)(y - QMENU_MIN_Y) / QMENU_ROW_H;
        if (col > 3u) col = 3u;
        if (row > 3u) row = 3u;
        uint8_t tile_idx = (uint8_t)(row * 4u + col);

        uint32_t is_dbl = (st->last_tap_valid &&
                           st->last_tap_zone == TAP_ZONE_QMENU &&
                           st->last_tap_idx == tile_idx &&
                           (time_ms - st->last_tap_ms) <= TOUCH_DBL_TAP_MS) ? 1u : 0u;

        if (st->cursor_synced && (uint8_t)col == st->q_col && (uint8_t)row == st->q_row) {
            (void)pro_emit(st, sink, sink_user, PRO_MCMD_OK, menu_handle, 1u, emitted);
            st->last_tap_valid = 0u;
        } else {
            int32_t dcol = (int32_t)col - (int32_t)st->q_col;
            int32_t drow = (int32_t)row - (int32_t)st->q_row;
            if (dcol != 0) {
                pro_emit_delta(
                    st, sink, sink_user, menu_handle, dcol,
                    PRO_MCMD_RIGHT_ENTER, PRO_MCMD_LEFT_BACK, emitted
                );
            }
            if (drow != 0) {
                pro_emit_delta(
                    st, sink, sink_user, menu_handle, drow,
                    PRO_MCMD_DOWN, PRO_MCMD_UP, emitted
                );
            }
            st->q_col = (uint8_t)col;
            st->q_row = (uint8_t)row;
            st->cursor_synced = 1u;
            if (is_dbl) {
                (void)pro_emit(st, sink, sink_user, PRO_MCMD_OK, menu_handle, 1u, emitted);
                st->last_tap_valid = 0u;
            } else {
                st->last_tap_valid = 1u;
                st->last_tap_zone = TAP_ZONE_QMENU;
                st->last_tap_idx = tile_idx;
                st->last_tap_ms = time_ms;
            }
        }
    }
    return *emitted;
}

uint32_t pro_touch_menu_process(
    ProTouchMenuState *st,
    const ProTouchContact *contact,
    uint32_t menu_handle,
    ProMenuCmdSink sink,
    void *sink_user
) {
    if (!st || !contact) return 0u;
    if (st->menu_mode == (uint8_t)PRO_TMENU_CLOSED) return 0u;

    /* Clamp incoming I2C 0x55 coordinates strictly to 1024x768 */
    uint16_t x = (contact->x < PRO_TOUCH_LCD_W) ? contact->x : (uint16_t)(PRO_TOUCH_LCD_W - 1u);
    uint16_t y = (contact->y < PRO_TOUCH_LCD_H) ? contact->y : (uint16_t)(PRO_TOUCH_LCD_H - 1u);
    uint32_t emitted = 0u;

    if (contact->state == (uint8_t)PRO_TOUCH_STATE_CANCEL) {
        if (!st->tracking || contact->id == st->active_id) {
            st->tracking = 0u;
            st->gesture_kind = GEST_NONE;
            st->drag_accum_y = 0;
        }
        return 0u;
    }

    if (contact->state == (uint8_t)PRO_TOUCH_STATE_DOWN) {
        if (st->tracking) {
            /* Recover cleanly if a previous I2C UP packet was dropped (stale > 1.5 s) */
            if ((uint32_t)(contact->time_ms - st->last_event_ms) < TOUCH_STALE_DROP_MS) {
                /* Active primary finger still live: ignore secondary multi-touch finger */
                return 0u;
            }
        }
        st->tracking = 1u;
        st->active_id = contact->id;
        st->gesture_kind = GEST_NONE;
        st->start_x = x;
        st->start_y = y;
        st->last_x = x;
        st->last_y = y;
        st->start_ms = contact->time_ms;
        st->last_event_ms = contact->time_ms;
        st->drag_accum_y = 0;
        st->drag_emitted = 0u;
        return 0u;
    }

    /* Require active tracking matching the primary finger ID for MOVE / UP */
    if (!st->tracking || contact->id != st->active_id) {
        return 0u;
    }
    st->last_event_ms = contact->time_ms;

    int32_t total_dx = (int32_t)x - (int32_t)st->start_x;
    int32_t total_dy = (int32_t)y - (int32_t)st->start_y;
    int32_t step_dy  = (int32_t)y - (int32_t)st->last_y;
    st->last_x = x;
    st->last_y = y;

    if (contact->state == (uint8_t)PRO_TOUCH_STATE_MOVE) {
        if (st->gesture_kind == GEST_NONE) {
            /* Check right-swipe BACK first (horizontal dominance) */
            if (total_dx >= TOUCH_SWIPE_BACK_PX && total_dx > (2 * pro_iabs32(total_dy))) {
                st->gesture_kind = GEST_SWIPE_BACK;
                st->last_tap_valid = 0u;
                (void)pro_emit(st, sink, sink_user, PRO_MCMD_BACK, menu_handle, 1u, &emitted);
                return emitted;
            }
            /* Check vertical drag scroll (Main Menu list or Drive column) */
            if ((st->menu_mode == (uint8_t)PRO_TMENU_MAIN ||
                 st->menu_mode == (uint8_t)PRO_TMENU_DRIVE) &&
                pro_iabs32(total_dy) >= TOUCH_DRAG_START_PX &&
                pro_iabs32(total_dy) > pro_iabs32(total_dx)) {
                st->gesture_kind = GEST_DRAG_V;
                st->last_tap_valid = 0u;
                st->drag_accum_y = total_dy;
            }
        } else if (st->gesture_kind == GEST_DRAG_V) {
            st->drag_accum_y += step_dy;
        }

        if (st->gesture_kind == GEST_DRAG_V) {
            uint8_t max_row = (st->menu_mode == (uint8_t)PRO_TMENU_DRIVE)
                            ? (uint8_t)(DRIVE_ROW_COUNT - 1u)
                            : 7u;
            /* Dragging finger UP (negative dy) scrolls DOWN through list */
            while (st->drag_accum_y <= -TOUCH_DRAG_STEP_PX && emitted < TOUCH_MAX_CMDS_STEP) {
                st->drag_accum_y += TOUCH_DRAG_STEP_PX;
                if (pro_emit(st, sink, sink_user, PRO_MCMD_DOWN, menu_handle, 1u, &emitted)) {
                    if (st->drag_emitted < 255u) st->drag_emitted++;
                }
                if (st->active_row < max_row) st->active_row++;
            }
            /* Dragging finger DOWN (positive dy) scrolls UP through list */
            while (st->drag_accum_y >= TOUCH_DRAG_STEP_PX && emitted < TOUCH_MAX_CMDS_STEP) {
                st->drag_accum_y -= TOUCH_DRAG_STEP_PX;
                if (pro_emit(st, sink, sink_user, PRO_MCMD_UP, menu_handle, 1u, &emitted)) {
                    if (st->drag_emitted < 255u) st->drag_emitted++;
                }
                if (st->active_row > 0u) st->active_row--;
            }
        }
        return emitted;
    }

    if (contact->state == (uint8_t)PRO_TOUCH_STATE_UP) {
        uint32_t dt_ms = contact->time_ms - st->start_ms;
        uint8_t gest = st->gesture_kind;
        uint8_t move_steps = st->drag_emitted;
        st->tracking = 0u;
        st->gesture_kind = GEST_NONE;
        st->drag_accum_y = 0;
        st->drag_emitted = 0u;

        /* Late swipe-back recognition if finger lifted directly from DOWN -> UP */
        if (gest == GEST_NONE &&
            total_dx >= TOUCH_SWIPE_BACK_PX &&
            total_dx > (2 * pro_iabs32(total_dy))) {
            st->last_tap_valid = 0u;
            (void)pro_emit(st, sink, sink_user, PRO_MCMD_BACK, menu_handle, 1u, &emitted);
            return emitted;
        }

        if (gest == GEST_SWIPE_BACK) {
            return 0u; /* Already emitted BACK during MOVE */
        }

        /* Fast vertical flick on release -> Page Up / Page Down in Main Menu ONLY if
         * MOVE did not already emit row scroll steps (prevents double-scroll!). */
        if ((gest == GEST_DRAG_V || gest == GEST_NONE) &&
            move_steps == 0u &&
            st->menu_mode == (uint8_t)PRO_TMENU_MAIN &&
            dt_ms <= TOUCH_FLICK_MAX_MS &&
            pro_iabs32(total_dy) >= TOUCH_FLICK_MIN_PX &&
            pro_iabs32(total_dy) > (2 * pro_iabs32(total_dx))) {
            uint32_t cmd = (total_dy < 0) ? PRO_MCMD_PAGE_DOWN : PRO_MCMD_PAGE_UP;
            st->last_tap_valid = 0u;
            (void)pro_emit(st, sink, sink_user, cmd, menu_handle, 1u, &emitted);
            return emitted;
        }

        if (gest != GEST_NONE) {
            return 0u; /* Drag completed cleanly without flick */
        }

        /* Clean Tap dispatch by active menu mode */
        if (st->menu_mode == (uint8_t)PRO_TMENU_MAIN) {
            return pro_handle_tap_main(st, x, y, contact->time_ms, menu_handle, sink, sink_user, &emitted);
        } else if (st->menu_mode == (uint8_t)PRO_TMENU_DRIVE) {
            return pro_handle_tap_drive(st, x, y, contact->time_ms, menu_handle, sink, sink_user, &emitted);
        } else if (st->menu_mode == (uint8_t)PRO_TMENU_QMENU) {
            return pro_handle_tap_qmenu(st, x, y, contact->time_ms, menu_handle, sink, sink_user, &emitted);
        }
    }

    return emitted;
}

/* ============================================================================
 * 5. Touch in the menus (0x020ACA9C -> 0x021F856C, and 0x0124DFD8 in TSK_TOUCHPANEL)
 *
 * Stock numbers every finger that goes down (0x018A4068) and puts the number in word 0 of each touch event.
 * The touch task notes the open list for that number, so a gesture belongs to one screen from the first contact to
 * the last event. What stock sends: TAP or DOUBLETAP about 0.3 s after the lift, PRESS then UNTOUCH for a finger that
 * stays longer, FLICK alone, or DRAG ... then UNTOUCH or LONGFLICK. DRAG and the flicks carry the point of
 * the event before, which for the first of them is where the finger went down.
 * ============================================================================ */

#if defined(__arm__)
PRO_SHARED_STATE static ProTouchUiLiveState g_pro_touch_ui_live;
PRO_SHARED_STATE static uint8_t g_pro_tp_gate_forced;
#endif

/* Drawn at 1024 x 768. A row or tab edge has 4 px on each side that belong to neither. */
#define UI_TAB_X1    122
#define UI_ROW_X0    144
#define UI_FULL_X0   84      /* a page of SET UP slides over the tabs */
#define UI_ROW_Y0    96
#define UI_ROW_H10   766
#define UI_TAB_H10   865
#define UI_FOOT_Y0   712
#define UI_BACK_X0   726
#define UI_BACK_X1   942
#define UI_POP_X0    400
#define UI_POP_Y0    43
#define UI_POP_Y1    683
#define UI_POP_ROW_X 432
#define UI_POP_ROW_Y 56
#define UI_WHEEL_Y   384     /* a wheel of pictures: the value in use stays here, the others above and below it */
#define UI_WHEEL_H10 800
#define UI_WHEEL_X   736     /* the column of pictures */
#define UI_CARD_X0   288     /* the name of the value in use */
#define UI_CARD_BACK 140     /* the arrow at the left */
#define UI_EDGE      4
#define UI_SWIPE     96
#define UI_FLICK     110
#define UI_QUIET     30u     /* 0.3 s in 10 ms ticks, when Live View comes back */
#define UI_QUIET_IN  25u     /* 0.25 s when a menu stays: the second half of a double tap is not for the list that just opened */
#define UI_SLIP      38      /* half a row: a finger that slid less has tapped, where it went down */
#define UI_HOLD10    120     /* 12 px more than half a row before a drag moves on or back: a trembling finger does not flicker */
#define UI_PALM      10      /* a touch that begins this close to the edge of the screen is the hand that holds the camera */

void pro_touch_ui_live_init(ProTouchUiLiveState *st) {
    if (st) *st = (ProTouchUiLiveState){0};
}

static uint32_t pro_touch_find(const ProTouchUiLiveState *st, uint32_t id) {
    for (uint32_t i = 0u; i < 2u; ++i)
        if (__atomic_load_n(&st->id[i], __ATOMIC_ACQUIRE) == (uint16_t)id) return i;
    return 2u;
}

/* The touch task calls this once for each finger that goes down. owner: 0 stock's, 1 nobody's, else the open list.
 * held: the number of a finger that is still down, whose entry must stay, or 0. */
void pro_touch_ui_contact(ProTouchUiLiveState *st, uint32_t id, uint32_t held, uint32_t owner) {
    uint32_t i = pro_touch_find(st, id);
    if (i > 1u) i = held && st->id[id & 1u] == (uint16_t)held ? ~id & 1u : id & 1u;
    __atomic_store_n(&st->owner[i], PRO_TOUCH_NOBODY, __ATOMIC_RELEASE);
    __atomic_store_n(&st->id[i], (uint16_t)id, __ATOMIC_RELEASE);
    __atomic_store_n(&st->owner[i], owner, __ATOMIC_RELEASE);
}

uint32_t pro_touch_ui_owner(const ProTouchUiLiveState *st, uint32_t id) {
    const uint32_t i = pro_touch_find(st, id);
    return i > 1u ? PRO_TOUCH_NOBODY : __atomic_load_n(&st->owner[i], __ATOMIC_ACQUIRE);
}

static void pro_touch_finish(ProTouchUiLiveState *st, uint32_t id) {
    const uint32_t i = pro_touch_find(st, id);
    if (i < 2u)
        __atomic_store_n(&st->owner[i], PRO_TOUCH_NOBODY, __ATOMIC_RELEASE);
}

/* Which of n equal targets, or -1 on an edge or outside. size10 is in tenths of a pixel. */
static int32_t pro_touch_slot(int32_t v, int32_t size10, int32_t n) {
    if (v < 0) return -1;
    const int32_t k = v * 10 / size10, in = v - k * size10 / 10;
    return k < n && in >= UI_EDGE && in < size10 / 10 - UI_EDGE ? k : -1;
}

/* The entry at visible position pos, counting greyed rows and not hidden ones. -1: none. */
static int32_t pro_touch_entry(const ProTouchLiveMenuCtx *c, uint32_t pos) {
    for (uint32_t i = 0u; i < c->entries; ++i)
        if (c->state[i] != 3u && pos-- == 0u) return (int32_t)i;
    return -1;
}

/* Rows the cursor can stop on between here and entry to. The sign is the direction. */
static int32_t pro_touch_steps(const ProTouchLiveMenuCtx *c, uint32_t to) {
    int32_t n = 0;
    for (uint32_t i = c->row; i < to; ) n += c->state[++i] <= 1u;
    for (uint32_t i = c->row; i > to; ) n -= c->state[--i] <= 1u;
    return n;
}

#if defined(__arm__)
static uint32_t pro_touch_live_ui_menu_cmd_sink(uint32_t cmd_id, uint32_t a1, uint32_t a2, uint32_t a3, void *user);
#endif

__attribute__((noinline)) static uint32_t pro_touch_send(ProTouchUiLiveState *st, const ProTouchLiveMenuCtx *c, uint32_t cmd, uint32_t n, ProMenuCmdSink sink, void *user) {
    if (!n || !sink) return 0u;
    st->cmds_dispatched++;
#if defined(__arm__)
    (void)user;                                      /* by its name, so that the check of all calls can read it */
    return pro_touch_live_ui_menu_cmd_sink(cmd, c->menu_handle, n, 0u, (void *)0);
#else
    return sink(cmd, c->menu_handle, n, 0u, user);
#endif
}

/* n rows. The command moves the cursor and no more. Stock stores and uses the value under it only when it handles a
 * key, so in a list of values the last row is a real DOWN or UP, which is returned. */
static uint32_t pro_touch_step(ProTouchUiLiveState *st, const ProTouchLiveMenuCtx *c, int32_t n, ProMenuCmdSink sink, void *user) {
    const uint32_t rows = (uint32_t)pro_iabs32(n), key = rows && c->kind >= PRO_TOUCH_POPUP, cmd = n > 0 ? PRO_MCMD_DOWN : PRO_MCMD_UP;
    uint32_t at = c->row;                            /* where the command must end. state is stock's own, so before it */
    for (uint32_t left = rows - key; left; left -= c->state[at] <= 1u)
        if ((at += n > 0 ? 1u : ~0u) >= c->entries) return 0u;
    (void)pro_touch_send(st, c, cmd, rows - key, sink, user);
    if (!key || (rows > 1u && (!c->row_now || c->row_now(user) != at))) return 0u;   /* no key from anywhere else */
    return n > 0 ? PRO_EV_KEY_8DIR_D : PRO_EV_KEY_8DIR_U;
}

/* Moves the cursor n rows and never past an end, where stock would wrap or stop halfway. */
static uint32_t pro_touch_scroll(ProTouchUiLiveState *st, const ProTouchLiveMenuCtx *c, int32_t n, ProMenuCmdSink sink, void *user) {
    const int32_t room = pro_touch_steps(c, n > 0 ? c->entries - 1u : 0u);
    if (n > 0 ? n > room : n < room) n = room;
    return pro_touch_step(st, c, n, sink, user);
}

/* Tab k. Stock keeps SET UP in a group of its own, which only its own UP and DOWN keys enter and leave. So the way out of
 * it goes to the tab next to it first, and the rest follows with the next event (PRO_TOUCH_TAB). */
static uint32_t pro_touch_tab(ProTouchUiLiveState *st, const ProTouchLiveMenuCtx *c, int32_t k, ProMenuCmdSink sink, void *user) {
    const int32_t at = (int32_t)c->tab, setup = (int32_t)c->setup_tab;
    if (k < 0 || k == at || (c->greyed_tabs >> k & 1u)) return 0u;
    if (c->picker) {                                 /* its tabs are a list of its own: the last step is stock's key, which draws the page */
        const int32_t n = pro_iabs32(k - at) - 1;
        if (c->level == 1u && !pro_touch_send(st, c, PRO_MCMD_BACK, PRO_TOUCH_KEEP, sink, user)) return 0u;
        (void)pro_touch_send(st, c, k > at ? PRO_MCMD_DOWN : PRO_MCMD_UP, (uint32_t)n, sink, user);
        return k > at ? PRO_EV_KEY_8DIR_D : PRO_EV_KEY_8DIR_U;
    }
    /* Out of the page first. From the column of tabs, UP and DOWN go exactly as far as they are told. */
    if (c->level == 1u && !pro_touch_send(st, c, PRO_MCMD_BACK, PRO_TOUCH_KEEP, sink, user)) return 0u;
    if (at == setup) return (k < at ? PRO_EV_KEY_8DIR_U : PRO_EV_KEY_8DIR_D) | (pro_iabs32(k - at) == 1 ? 0u : PRO_TOUCH_TAB(k));
    if (at < setup ? k >= setup : k <= setup) {      /* to SET UP or past it */
        const int32_t n = at < setup ? setup - 1 - at : at - setup - 1;
        (void)pro_touch_send(st, c, at < setup ? PRO_MCMD_DOWN : PRO_MCMD_UP, (uint32_t)n, sink, user);
        return (at < setup ? PRO_EV_KEY_8DIR_D : PRO_EV_KEY_8DIR_U) | (k == setup ? 0u : PRO_TOUCH_TAB(k));
    }
    (void)pro_touch_send(st, c, k > at ? PRO_MCMD_DOWN : PRO_MCMD_UP, (uint32_t)pro_iabs32(k - at), sink, user);
    return 0u;
}

/* Columns that turn, and sliders. Only stock's own keys act here: a value above or below the marked one is that many
 * keys away, another column too. OK and BACK are the words in the last line of the screen. */
static uint32_t pro_touch_tap_keys(const ProTouchLiveMenuCtx *c, int32_t x, int32_t y) {
    const int32_t dx = c->kind == PRO_TOUCH_SLIDER ? 198 : 0;           /* there the line stands further left */
    if (y >= UI_FOOT_Y0)
        return x >= 430 - dx && x < 650 - dx ? PRO_EV_KEY_EXE_OK : x >= 720 - dx && x < 980 - dx ? PRO_EV_KEY_DISP_BACK : 0u;
    if (x < UI_FULL_X0 - 14) return PRO_EV_KEY_DISP_BACK;
    if (!c->mid) return 0u;
    if (c->kind == PRO_TOUCH_SLIDER)                                    /* + and the arrow above the number, - and the one below */
        return x >= 330 || pro_iabs32(y - (int32_t)c->mid) < 30 ? 0u : y < (int32_t)c->mid ? PRO_EV_KEY_8DIR_U : PRO_EV_KEY_8DIR_D;
    int32_t col = x >= (int32_t)c->split[0];
    if (c->split[1] && x >= (int32_t)c->split[1]) col = 2;
    int32_t n = col - (int32_t)c->tab;
    if (n) return (n > 0 ? PRO_EV_KEY_8DIR_R : PRO_EV_KEY_8DIR_L) | PRO_TOUCH_MORE(pro_iabs32(n) - 1);
    n = pro_touch_slot(y - (int32_t)c->mid + 38 + 2 * 77, UI_ROW_H10 + 1, 5) - 2;
    if (n < -2 || !n || pro_iabs32(n) >= (int32_t)c->visible) return 0u;
    if (c->ends && (uint32_t)((int32_t)c->row + n) >= c->entries) return 0u;
    return (n > 0 ? PRO_EV_KEY_8DIR_D : PRO_EV_KEY_8DIR_U) | PRO_TOUCH_MORE(pro_iabs32(n) - 1);
}

/* EDIT QUICK MENU with 16, 12, 8 or 4 places. Only stock's arrow keys: its commands for right and left change to another
 * list here. The first place is greyed, so the way into the top line goes along the line first. */
static uint32_t pro_touch_tap_grid(const ProTouchLiveMenuCtx *c, int32_t x, int32_t y) {
    if (y >= UI_FOOT_Y0) return x >= 220 && x < 440 ? PRO_EV_KEY_EXE_OK : x >= 510 && x < 730 ? PRO_EV_KEY_DISP_BACK : 0u;
    const uint32_t few = c->entries == 4u, w = few ? 2u : 4u;
    const int32_t col = pro_touch_slot(few ? x - 97 : x, few ? 4150 : 2560, (int32_t)w);
    const int32_t row = few ? pro_touch_slot(y - 131, 2540, 2) : c->entries == 8u ? pro_touch_slot(y - 159, 2240, 2) :
                        c->entries == 12u ? pro_touch_slot(y - 94, 1925, 3) : pro_touch_slot(y - 78, 1533, 4);
    if (col < 0 || row < 0 || c->state[w * (uint32_t)row + (uint32_t)col]) return 0u;
    const int32_t dx = col - (int32_t)(c->row % w), dy = row - (int32_t)(c->row / w);
    const uint32_t kx = dx > 0 ? PRO_EV_KEY_8DIR_R : PRO_EV_KEY_8DIR_L, ky = dy > 0 ? PRO_EV_KEY_8DIR_D : PRO_EV_KEY_8DIR_U;
    const uint32_t nx = (uint32_t)pro_iabs32(dx), ny = (uint32_t)pro_iabs32(dy);
    if (!nx && !ny) return PRO_EV_KEY_EXE_OK;
    if (!nx || !ny) return nx ? kx | PRO_TOUCH_MORE(nx - 1u) : ky | PRO_TOUCH_MORE(ny - 1u);
    return row ? ky | PRO_TOUCH_MORE(ny - 1u) | PRO_TOUCH_THEN(kx, nx) : kx | PRO_TOUCH_MORE(nx - 1u) | PRO_TOUCH_THEN(ky, ny);
}

static uint32_t pro_touch_tap(ProTouchUiLiveState *st, const ProTouchLiveMenuCtx *c, int32_t x, int32_t y, uint32_t twice,
                              ProMenuCmdSink sink, void *user) {
    int32_t slot;
    uint32_t top = c->top;
    if (c->kind == PRO_TOUCH_COLUMN || c->kind == PRO_TOUCH_SLIDER) return pro_touch_tap_keys(c, x, y);
    if (c->kind == PRO_TOUCH_GRID) return pro_touch_tap_grid(c, x, y);
    if (c->kind == PRO_TOUCH_LIST) {                 /* rows as on a page. What stands beside or under them does nothing */
        if (x < UI_FULL_X0) return PRO_EV_KEY_DISP_BACK;
        if (y >= UI_FOOT_Y0) return c->ends && x >= UI_BACK_X0 && x < UI_BACK_X1 ? PRO_EV_KEY_EXE_OK : 0u;
        if (x < (int32_t)c->split[0]) return 0u;
        slot = pro_touch_slot(y - UI_ROW_Y0, UI_ROW_H10, 8);
        if (c->ends && c->visible < 8u) slot -= (int32_t)(8u - c->visible) / 2;
        if (slot >= (int32_t)c->rows) return 0u;
    } else if (c->kind == PRO_TOUCH_WHEEL) {
        if (c->left_sets && y >= UI_FOOT_Y0 && x < 660)
            return x >= 130 && x < 360 ? PRO_EV_KEY_8DIR_L : x >= 420 && x < 660 ? PRO_EV_KEY_EXE_OK : 0u;
        if (x < UI_CARD_BACK) return PRO_EV_KEY_DISP_BACK;
        if (c->beside) return 0u;
        slot = pro_touch_slot(y - (UI_WHEEL_Y - 40 - 8 * 80), UI_WHEEL_H10, 16) - 8;
        if (x < UI_CARD_X0 || slot < -8 || (x < UI_WHEEL_X && slot)) return 0u;
        for (uint32_t i = 0u; i < c->row; ++i) slot += c->state[i] != 3u;
        top = 0u;
    } else if (c->kind == PRO_TOUCH_POPUP) {
        if (x < UI_POP_X0 || y < UI_POP_Y0 || y >= UI_POP_Y1) return PRO_EV_KEY_DISP_BACK;
        if (c->beside || x < UI_POP_ROW_X) return 0u;
        slot = pro_touch_slot(y - UI_POP_ROW_Y, UI_ROW_H10 + 1, 8);
        if (slot < 0) return 0u;
    } else {
        if (y >= UI_FOOT_Y0) {
            if (c->picker == 1u && x >= 440 && x < 680) return PRO_EV_KEY_EXE_OK;
            return x < UI_BACK_X0 || x >= UI_BACK_X1 ? 0u : c->picker > 1u ? PRO_EV_KEY_EXE_OK : PRO_EV_KEY_DISP_BACK;
        }
        if (c->kind == PRO_TOUCH_FULL || c->kind == PRO_TOUCH_PLACE) {
            if (x < UI_FULL_X0) return PRO_EV_KEY_DISP_BACK;
            if (x < (int32_t)c->split[0]) return 0u;                    /* the picture of the camera beside the rows */
        } else if (x < UI_TAB_X1) {
            return pro_touch_tab(st, c, pro_touch_slot(y - UI_ROW_Y0, UI_TAB_H10, (int32_t)c->tabs), sink, user);
        } else if (x < UI_ROW_X0) {
            return 0u;
        } else if (c->level == 0u) {                 /* the cursor is in the tab column: enter the page */
            return y >= UI_ROW_Y0 && pro_touch_send(st, c, PRO_MCMD_OK, PRO_TOUCH_KEEP, sink, user) ? PRO_TOUCH_AGAIN : 0u;
        }
        slot = pro_touch_slot(y - UI_ROW_Y0, UI_ROW_H10, 8);
    }
    if (slot < 0) return 0u;
    if ((c->kind == PRO_TOUCH_FULL || c->kind == PRO_TOUCH_POPUP) && !c->picker && c->visible < 8u) {     /* a short list stands in the middle */
        slot -= (int32_t)(8u - c->visible) / 2;
        if (slot < 0) return 0u;
    }
    const int32_t to = pro_touch_entry(c, top + (uint32_t)slot);
    if (to < 0 || c->state[to]) return 0u;           /* 1 is greyed as well, only the cursor may stand on it */
    if (c->kind == PRO_TOUCH_PLACE && (uint32_t)to != c->row) {      /* every key carries the line one place further */
        const int32_t n = pro_touch_steps(c, (uint32_t)to);
        return (n > 0 ? PRO_EV_KEY_8DIR_D : PRO_EV_KEY_8DIR_U) | PRO_TOUCH_MORE(pro_iabs32(n) - 1);
    }
    if ((uint32_t)to == c->row) return c->entered ? 0u : c->left_sets ? PRO_EV_KEY_8DIR_L : PRO_EV_KEY_EXE_OK;
    const uint32_t key = pro_touch_step(st, c, pro_touch_steps(c, (uint32_t)to), sink, user);
    if (key) return key | PRO_TOUCH_THEN_OK | (uint32_t)to << 16;    /* a value: stock's own key marks it, its own OK sets it */
    return (twice || c->boxes) && c->row_now && c->row_now(user) == (uint32_t)to ? PRO_EV_KEY_EXE_OK : 0u;
}

/* One touch event of a gesture that began on the list in c. Returns the key it stands for: 1 OK, 9 BACK,
 * 58 UP, 62 DOWN, 0 none. */
uint32_t gfx_pro_touch_ui_dispatch_event(
    ProTouchUiLiveState *st,
    uint32_t ev,
    const uint32_t *p,
    const ProTouchLiveMenuCtx *c,
    ProMenuCmdSink sink,
    void *user
) {
    const uint32_t id = p[0];
    if (c->kind == PRO_TOUCH_KEYS_ONLY || !c->entries || c->row >= c->entries ||
        p[1] >= PRO_TOUCH_LCD_W || p[2] >= PRO_TOUCH_LCD_H) return 0u;
    const int32_t x = (int32_t)p[1], y = (int32_t)p[2];
    const uint32_t moved = st->moved_id == (uint16_t)id ? st->moved : 0u;
    uint32_t key = 0u;

    switch (ev) {
    case PRO_EV_TP_GESTURE_PRESS:
        return 0u;
    case PRO_EV_TP_GESTURE_UNTOUCH:                 /* a slow tap */
        if (moved == 2u && c->lifted) { key = pro_touch_tap(st, c, st->from_x, st->from_y, 0u, sink, user); break; }
        if (moved || !c->lifted) { pro_touch_finish(st, id); return 0u; }
        /* fall through */
    case PRO_EV_TP_GESTURE_TAP:
    case PRO_EV_TP_GESTURE_DOUBLETAP:
        st->from_x = (uint16_t)x; st->from_y = (uint16_t)y;
        key = pro_touch_tap(st, c, x, y, ev == PRO_EV_TP_GESTURE_DOUBLETAP, sink, user);
        break;
    case PRO_EV_TP_GESTURE_DRAG:
    case PRO_EV_TP_GESTURE_FLICK:
    case PRO_EV_TP_GESTURE_LONGFLICK: {
        if (moved < 2u) {
            st->from_x = (uint16_t)p[3]; st->from_y = (uint16_t)p[4];
            st->moved = moved ? 3u : 2u; st->moved_id = (uint16_t)id; st->rows = 0;
        }
        if (st->from_x >= PRO_TOUCH_LCD_W || st->from_y >= PRO_TOUCH_LCD_H) { st->moved = 3u; return 0u; }
        const int32_t dx = x - (int32_t)st->from_x, dy = y - (int32_t)st->from_y, ax = pro_iabs32(dx), ay = pro_iabs32(dy);
        if (ax >= UI_SLIP || ay >= UI_SLIP) st->moved = 3u;
        if (st->moved == 2u) {                       /* stock calls 20 pixels a drag, a finger needs more */
            if (ev == PRO_EV_TP_GESTURE_DRAG) return 0u;
            key = pro_touch_tap(st, c, st->from_x, st->from_y, 0u, sink, user);
            break;
        }
        if (c->touch_mode != 1u || c->beside) return 0u;
        if (st->rows == 0 && dx >= UI_SWIPE && ax > 2 * ay) { key = PRO_EV_KEY_DISP_BACK; break; }
        if (st->rows == 0 && c->kind == PRO_TOUCH_COLUMN && -dx >= UI_SWIPE && ax > 2 * ay) { key = PRO_EV_KEY_8DIR_R; break; }
        if (ev == PRO_EV_TP_GESTURE_DRAG) {
            if ((st->rows == 0 && ay <= ax) || c->kind == PRO_TOUCH_GRID) return 0u;
            const int32_t row10 = c->kind == PRO_TOUCH_WHEEL ? UI_WHEEL_H10 : UI_ROW_H10;
            const int32_t off = -dy * 10 - st->rows * row10, half = row10 / 2 - UI_HOLD10;     /* from the row it is on */
            int32_t n = pro_iabs32(off) < row10 / 2 + UI_HOLD10 ? 0 : (off < 0 ? off - half : off + half) / row10;
            if (!n) return 0u;
            if (c->kind >= PRO_TOUCH_COLUMN) {       /* one key for an event. The next event brings the rest */
                n = n > 0 ? 1 : -1;
                if (c->kind == PRO_TOUCH_PLACE && !pro_touch_steps(c, n > 0 ? 0u : c->entries - 1u)) return 0u;    /* stock would go round */
                key = (n > 0) == (c->kind == PRO_TOUCH_COLUMN) ? PRO_EV_KEY_8DIR_D : PRO_EV_KEY_8DIR_U;
            } else {
                key = pro_touch_scroll(st, c, n, sink, user);
            }
            st->rows = (int8_t)(st->rows + n);
            if (key) st->cmds_dispatched++;
            return key;                              /* the drag goes on */
        }
        /* A quick finger mostly sends a few drags first, and stock then calls it LONGFLICK. It turns the page all the same,
         * counted from the row where the finger went down. */
        if (ay >= UI_FLICK && ay > 2 * ax && c->visible > c->rows && c->kind < PRO_TOUCH_COLUMN) {
            /* The first row of the next or the previous page. A popup slides instead: one row stays in view.
             * A wheel turns by the four pictures that are in view on one side. */
            uint32_t pos = 0u;
            uint32_t was = c->row;
            for (int32_t k = pro_iabs32(st->rows); k && was != (st->rows > 0 ? 0u : c->entries - 1u); k -= c->state[was] <= 1u) was += st->rows > 0 ? ~0u : 1u;
            for (uint32_t i = 0u; i < was; ++i) pos += c->state[i] != 3u;
            const uint32_t n = c->rows, page = c->kind == PRO_TOUCH_POPUP ? n - 1u : c->kind == PRO_TOUCH_WHEEL ? 4u : n;
            const uint32_t from = c->kind == PRO_TOUCH_POPUP || c->kind == PRO_TOUCH_WHEEL ? pos : pos / n * n;
            if (dy < 0 ? from + page < c->visible : from > 0u) {
                int32_t to = pro_touch_entry(c, dy < 0 ? from + page : from > page ? from - page : 0u);
                while (to >= 0 && (uint32_t)to < c->entries && c->state[to] > 1u) ++to;
                if (to >= 0 && (uint32_t)to < c->entries && (dy < 0) == ((uint32_t)to > c->row))
                    key = pro_touch_step(st, c, pro_touch_steps(c, (uint32_t)to), sink, user);
            }
        }
        break;
    }
    case PRO_EV_TP_GESTURE_LONGPRESS:               /* no tap any more, but it may still scroll */
        if (!moved) { st->moved = 1u; st->moved_id = (uint16_t)id; st->rows = 0; }
        return 0u;
    default:                                        /* two fingers */
        break;
    }
    pro_touch_finish(st, id);
    if (key) st->cmds_dispatched++;
    return key;
}

#if defined(__arm__)
static uint32_t pro_touch_valid_tbl_addr(uint32_t tbl_addr);

static uint32_t pro_touch_is_settings_or_menu_scr(uint32_t ui_mode, uint32_t scr) {
    /* 5 = SETUP/SETTINGS, 6 = the same from playback; 0x0400..0x04FF (except 0x0456 Q-Menu) = menu/setup screens;
     * 0x0112 = DRIVE menu. Never let Rear LCD taps leak through these to Touch-AF! */
    if (ui_mode - 5u < 2u) return 1u;
    if (scr == 0x0112u) return 1u;
    if (scr >= 0x0400u && scr < 0x0500u && scr != 0x0456u) return 1u;
    return 0u;
}
#endif

static void pro_touch_swallow_event(
    uint32_t *ev_id_ptr,
    uint32_t *ev_sub_ptr,
    uint32_t *ev_payload_ptr
) {
    /* Stock TSK_UI (0x01F75028) uses ev_id=0, ev_sub=0, ev_flags=0 as its empty-event
     * sentinel. Unlike UNTOUCH (0xB00C), 0 never triggers 0x021208D4 (which copies 44 B
     * of payload into touch state) or any Touch-AF handler (0x020D8620/0x020E24A0/etc.). */
    *ev_id_ptr = 0u;
    if (ev_sub_ptr) {
        *ev_sub_ptr = 0u;
    }
    if (ev_payload_ptr) {
        for (uint32_t i = 0u; i < 6u; ++i) {
            ev_payload_ptr[i] = 0u;
        }
    }
    if (ev_sub_ptr == (ev_id_ptr + 1)) {
        volatile uint16_t *ev_flag = (volatile uint16_t *)((uint8_t *)ev_id_ptr + 8u);
        *ev_flag = 0u;
    }
}

#if defined(__arm__)
extern uint32_t gfx_pro_native_menus_get_touch_menu(void) __attribute__((weak));
extern uint32_t gfx_pro_native_menus_get_display_profile(void) __attribute__((weak));
extern uint32_t gfx_pro_native_menus_peek_lcd_refresh(void) __attribute__((weak));

/* Kept in the shared area (pro_osd_abgr_hook.c), so that the slot we switch to
 * knows the panel's original values and OFF can restore them. */
#define PRO_COLOR_SHARED_MARK 0xC5u   /* reserved[0]: these originals were saved by this code */
#endif

uint32_t pro_color_profile_apply(uint32_t profile_id) {
    if (profile_id >= (uint32_t)PRO_COLOR_PROF_COUNT) return 0u;
#if defined(__arm__)
    /* Non-blocking SMP trylock so concurrent LCDC1/TSK_UI calls never race */
    uint8_t *const lock = pro_color_shared_lock();
    ProDisplayColorState *const st = pro_color_shared();
    if (__atomic_test_and_set(lock, __ATOMIC_ACQUIRE)) {
        return 0u;   /* the caller tries again on the next frame */
    }
    const uint32_t known = st->reserved[0] == PRO_COLOR_SHARED_MARK;
    const uint32_t foreign = !known && pro_color_shared_last() != 0u;

    /* Fast O(1) skip when STOCK is active & nothing is modified */
    if (profile_id == (uint32_t)PRO_COLOR_PROF_STOCK_FUJI && !foreign &&
        (!known || st->saved_valid == 0u ||
         (st->active_profile == 0u && st->reserved[1] == 0u))) {
        __atomic_clear(lock, __ATOMIC_RELEASE);
        return 1u;
    }

    uint8_t *const lcdc1_ctx = (uint8_t *)PRO_LCDC1_CTX_ADDR;
    /* Verify LCDC1 driver ctx (0x01CB15DC) is initialized and belongs to LCDC1 (id==1), never HDMI LCDC0 */
    if (lcdc1_ctx[0x40u] == 0u || lcdc1_ctx[0x00u] != 1u) {
        __atomic_clear(lock, __ATOMIC_RELEASE);
        return 0u;
    }

    volatile uint32_t *const lcdc1_mmio = (volatile uint32_t *)PRO_LCDC1_MMIO_BASE;
    if (!known) {
        pro_color_init(st);
        if (foreign) pro_color_adopt_foreign(st, lcdc1_ctx);
        st->reserved[0] = PRO_COLOR_SHARED_MARK;
    }

    uint32_t ok = pro_color_apply_profile(st, lcdc1_mmio, lcdc1_ctx, profile_id);
    __atomic_clear(lock, __ATOMIC_RELEASE);
    return ok;
#else
    return 1u;
#endif
}

void gfx_pro_display_color_sync(void) {
#if defined(__arm__)
    uint32_t prof = 0u;
    if (gfx_pro_native_menus_get_display_profile != (uint32_t (*)(void))0) {
        prof = gfx_pro_native_menus_get_display_profile();
    }
    if (prof < (uint32_t)PRO_COLOR_PROF_COUNT) {
        (void)pro_color_profile_apply(prof);
    }
#endif
}

#if defined(__arm__)
/* Times stock picked a rate, and times it got ours. For the replays and for HIL. */
uint32_t g_pro_lcd_picks[2] __attribute__((used));

static uint32_t pro_lcd_choice(void) {
    return gfx_pro_native_menus_peek_lcd_refresh != (uint32_t (*)(void))0 ? gfx_pro_native_menus_peek_lcd_refresh() : 0u;
}

/* Live View has the display give a pulse at one line of every picture, and seems to
 * wait for it. 50 Hz has 900 lines, 60.00 Hz 800 and 59.94 Hz 780. Stock picks the
 * line for 50 Hz, up to 810 and more, and on a shorter picture its driver puts the
 * last line there. So the line has to be in place before the picture gets shorter,
 * and has to stay there until it is long again:
 *   1. With the option on, and from then on until the camera is started again, no
 *      line above PRO_LCD_LINE_MAX is set.
 *   2. A shorter picture is only picked once such a line stands in the display.
 * Both hold in any order of changes and also after a switch to the other slot. */
#define PRO_LCD_LINE_MAX 704u           /* stock's own line for a slower Live View; 76 below 780 */

static uint32_t pro_lcd_line_ready(void) {
    const volatile uint8_t *const ctx = (const volatile uint8_t *)PRO_LCDC1_CTX_ADDR;
    if (ctx[0x00u] != 1u || ctx[0x40u] == 0u) return 0u;
    if ((*(const volatile uint16_t *)(const volatile void *)(ctx + 0x730u) & 0xFFFu) > PRO_LCD_LINE_MAX) return 0u;
    return (*(const volatile uint32_t *)(PRO_LCDC1_MMIO_BASE + 0x28u) & 0xFFFu) <= PRO_LCD_LINE_MAX;
}

uint32_t gfx_pro_lcd_line(uint32_t line, uint32_t display) {
    volatile uint8_t *const armed = pro_lcd_armed_shared();
    if (*armed == 0u) {
        if (pro_lcd_choice() == PRO_LCD_HZ_STOCK) return line;
        *armed = 1u;
    }
    const uint32_t ctx = ((uint32_t (*)(uint32_t))0x0124FFC0u)(display);     /* stock's own lookup, reads only */
    if (ctx != PRO_LCDC1_CTX_ADDR) return line;         /* HDMI */
    return line > PRO_LCD_LINE_MAX ? PRO_LCD_LINE_MAX : line;
}

/* 0x0235CAC8 `strh r5, [fp, #-24]`, reached only when stock sets a line (r0 was 1).
 * Taking the line away again, as at the end of Live View, does not pass here. */
__attribute__((naked)) void gfx_pro_hook_lcd_line(void) {
    __asm__ volatile(
        "push {r0, r1, r2, r3, ip, lr}\n\t"
        "mov  r1, r0\n\t"
        "uxth r0, r5\n\t"
        "bl   gfx_pro_lcd_line\n\t"
        "strh r0, [fp, #-24]\n\t"
        "pop  {r0, r1, r2, r3, ip, pc}\n\t"
    );
}

uint32_t gfx_pro_hook_lcd_pick(uint32_t index, uint32_t screen) {
    const uint32_t mode = pro_lcd_choice();
    g_pro_lcd_picks[0]++;
    if (mode == PRO_LCD_HZ_STOCK || *(const volatile uint8_t *)0x01A46189u != 0u) return index;     /* HDMI: stock's */
    const uint32_t ours = pro_lcd_rate_index(mode, screen, index, (const uint8_t *)0x016D09CCu);
    if (ours == index) return index;
    /* Asleep (13) or switching off (14, 15), now or next: never start a change of the
     * rate. If the panel already runs at ours it stays there, as stock's 50 Hz would. */
    if (*(const volatile uint8_t *)0x01CBFC98u - 13u <= 2u || *(const volatile uint8_t *)0x01CBFC9Bu - 13u <= 2u) {
        const uint32_t running = *(const volatile uint8_t *)0x01A4618Du;
        return running == 11u || running == ours ? running : index;
    }
    *pro_lcd_armed_shared() = 1u;                       /* first, so that no other line comes in between */
    pro_disp_dmb_sy();
    if (!pro_lcd_line_ready()) return index;            /* stock's rate, until Live View opens again */
    g_pro_lcd_picks[1]++;
    return ours;
}

/* 0x0228F8DC, stock's routine that picks the rate for a screen. It runs first, as it
 * is. From then on the rate is stock's own state: every later request, also at
 * switch-off, goes by it without any code of ours. */
__attribute__((naked)) void gfx_pro_tramp_lcd_pick(void) {
    __asm__ volatile(
        "push {r0, lr}\n\t"
        "bl   1f\n\t"
        "pop  {r1, lr}\n\t"
        "b    gfx_pro_hook_lcd_pick\n\t"
        "1:\n\t"
        ".word 0xe92d4830\n\t"          /* push {r4, r5, fp, lr} @ 0x0228F8DC */
        "ldr  pc, [pc, #-4]\n\t"
        ".word 0x0228f8e0\n\t"
    );
}

/* Replaces `bl 0x01251370` at 0x02389BE0. Live View reads the running rate back
 * and sorts it into classes. On this camera it always wants the class of 50 Hz,
 * which 59.94 Hz falls into as well, but 60.00 Hz has a class of its own. Report
 * it as 50 Hz while the option is on, or Live View would keep changing it back.
 * With the option at STOCK, or over HDMI, it sees the truth and changes the rate itself. */
void gfx_pro_hook_lcd_class(uint8_t *now) {
    ((void (*)(uint8_t *))0x01251370u)(now);
    if (now[3] == 0u && now[5] == 11u && pro_lcd_choice() != PRO_LCD_HZ_STOCK) now[5] = 2u;
}
#endif

#if defined(__arm__)

static uint32_t pro_touch_valid_tbl_addr(uint32_t tbl_addr) {
    /* Allow both Pro child submenus (mod SDRAM 0x00860000..0x0089EFFF) and stock RAM tables (0x01000000..0x03FFFFFF) */
    if ((tbl_addr & 3u) != 0u) return 0u;
    return ((tbl_addr >= 0x00860000u && tbl_addr < 0x0089F000u) ||
            (tbl_addr >= 0x01000000u && tbl_addr < 0x04000000u)) ? 1u : 0u;
}

#define UI32(a) (*(const volatile uint32_t *)(uintptr_t)(a))
#define UI16(a) (*(const volatile uint16_t *)(uintptr_t)(a))
#define UI8(a)  (*(const volatile uint8_t *)(uintptr_t)(a))
#define UI_TICK 0x0005C104u     /* 10 ms */
#define UI_TP   0x018A4048u     /* TSK_TOUCHPANEL: +0x2C status, +0x32 1 = finger just down, +0x34 its number. +12: second finger */
#define UI_TP_TWICE 0x018A4120u  /* the wait for a double tap in ms, as this touch uses it. Copied from 0x01813188 at each start */

/* Stock's names for its screens are at 0x010793A4. Only screens named here take touch. Every question, FORMAT_OK and the
 * RESET ones among them, has a screen of its own that is not here, so there no touch acts.
 * A list with rows, or columns and sliders with the place of the marked value and of the lines between the columns. */
#define UI_ROWS PRO_TOUCH_POPUP
static const struct { uint16_t scr; uint8_t kind; uint8_t split0, split1, mid; } k_touch_screens[] = {     /* places / 4 */
    { 0x400u, UI_ROWS, 0, 0, 0 }, { 0x407u, UI_ROWS, 0, 0, 0 },             /* MENU_REC, SETUP */
    { 0x403u, UI_ROWS, 0, 0, 0 },                                           /* the playback menu */
    { 0x410u, UI_ROWS, 0, 0, 0 }, { 0x411u, UI_ROWS, 0, 0, 0 }, { 0x412u, UI_ROWS, 0, 0, 0 }, { 0x413u, UI_ROWS, 0, 0, 0 },
    { 0x447u, UI_ROWS, 0, 0, 0 }, { 0x448u, UI_ROWS, 0, 0, 0 },             /* CONNECT_SETTING, BUTTON_SETTING */
    { 0x146u, PRO_TOUCH_FULL, 0, 0, 0 },                                    /* DISPLAY CUSTOM SETTING: OK ticks a box, and the list stays */
    { 0x140u, PRO_TOUCH_FULL, 0, 0, 0 }, { 0x13Fu, PRO_TOUCH_FULL, 0, 0, 0 },     /* EDIT/SAVE CUSTOM SETTING: C1 to C6, and what to do with one */
    { 0x462u, PRO_TOUCH_PLACE, 0, 0, 0 },                                   /* MY MENU SETTING, see pro_touch_my_setting */
    { 0x45Cu, PRO_TOUCH_GRID, 0, 0, 0 },                                    /* EDIT QUICK MENU */
    { 0x45Du, PRO_TOUCH_LIST, 21, 0, 0 },                                   /* what stands in one of its places */
    { 0x443u, UI_ROWS, 185, 0, 0 },                                         /* FN_SET_MENU: the buttons, at the right */
    { 0x444u, PRO_TOUCH_LIST, 21, 0, 0 },                                   /* what a button does: pages of eight */
    { 0x45Eu, UI_ROWS, 0, 0, 0 },                                           /* MENU_COVER_2COLUMN */
    { 0x460u, PRO_TOUCH_LIST, 21, 0, 0 },                                   /* F-LOG/HLG/RAW RECORDING: pages of five */
    { 0x463u, PRO_TOUCH_LIST, 222, 0, 1 },                                  /* AF-C CUSTOM SETTINGS */
    { 0x469u, PRO_TOUCH_LIST, 32, 0, 0 },                                   /* SHUTTER TYPE */
    { 0x46Au, PRO_TOUCH_COLUMN, 158, 0, 80 },                               /* RAW RECORDING */
    { 0x491u, PRO_TOUCH_COLUMN, 101, 175, 80 },                             /* MOVIE MODE */
    { 0x497u, PRO_TOUCH_COLUMN, 138, 0, 107 },                              /* GRAIN EFFECT */
    { 0x496u, PRO_TOUCH_SLIDER, 0, 0, 96 },                                 /* CLARITY */
};

#define UI_PLAY_ROOT 0x01526010u

static uint32_t pro_touch_in_setup(void) {
    return UI8(0x01CBFC98u) - 5u < 2u;               /* 5 from photo and movie, 6 from playback */
}

static uint32_t pro_touch_list_scr(uint32_t scr) {
    /* SET UP is stock's state machine 72: state 2 its first page, 3 every other plain list. FORMAT_OK is 10, the RESET
     * questions 61 and up. The state changes with the key, a moment before the screen number. */
    for (uint32_t i = 0u; i < sizeof k_touch_screens / sizeof k_touch_screens[0]; ++i)
        if (k_touch_screens[i].scr == scr) {
            if (scr == 0x0462u && UI16(0x02D6A89Cu) - 4u > 4u) return 0u;
            if (k_touch_screens[i].kind != UI_ROWS) return i + 1u;
            return (pro_touch_in_setup() ? UI16(0x02D6A89Cu) == (scr == 0x0407u ? 2u : 3u) : scr == 0x0400u || scr == 0x0403u) ? i + 1u : 0u;
        }
    return 0u;
}

/* Lists whose choices start something. Their rows take a key. A tap beside them closes them, as with every list. */
static uint32_t pro_touch_starts(uint32_t item) {
    return item == 0x12Bu || item == 0x15Eu;             /* FORMAT, RESET */
}

/* FORMAT and RESET, their lists and everything below them. */
static uint32_t pro_touch_danger(uint32_t tbl) {
    for (uint32_t i = 0u; i < 6u && tbl; ++i, tbl = UI32(tbl + 0x10u))
        if (pro_touch_starts(UI16(tbl + 4u))) return 1u;
    return 0u;
}

/* The playback menu's lists of values. Every other list there does something to pictures: ERASE, RESIZE, PROTECT, the orders.
 * SWITCH SLOT, SIMULTANEOUS DELETE, VOICE MEMO SETTING, DISP ASPECT, and ours from 0x700 on. */
static uint32_t pro_touch_play_value(uint32_t item) {
    return item == 0x6F8u || item == 0x6EDu || item == 0x6EBu || item == 0x6EFu || item >= 0x700u;
}

/* The top of the menu that a list hangs in: the photo, the movie, the playback or MY MENU's root. 0: any other. */
static uint32_t pro_touch_root(uint32_t tbl) {
    uint32_t top = tbl;
    for (uint32_t i = 0u; i < 6u && UI32(top + 0x10u); ++i) top = UI32(top + 0x10u);
    return top == 0x01555040u || top == 0x0151A2B0u || top == 0x0151F210u || top == UI_PLAY_ROOT ? top : 0u;
}

/* Who owns a touch that begins now: 0 stock (Live View, playback, Q menu), else the open list, else nobody. */
static uint32_t pro_touch_screen(void) {
    const uint32_t scr = UI16(0x01CC6424u), tbl = UI32(PRO_MENU_CTX_PTR_ADDR);
    const uint32_t open = UI8(PRO_MENU_OPEN_BYTE_ADDR) != 0u && pro_touch_valid_tbl_addr(tbl);
    if (scr == 0x0456u || (open && UI8(tbl + 2u) == 2u && scr != 0x045Cu)) return 0u;
    if (open) return pro_touch_list_scr(scr) ? tbl : PRO_TOUCH_NOBODY;
    return pro_touch_is_settings_or_menu_scr(UI8(0x01CBFC98u), scr) ? PRO_TOUCH_NOBODY : 0u;
}

/* SET UP takes its time to open, 1.5 s from the photo menu and more from playback. Nothing is open meanwhile. */
static uint32_t pro_touch_opening(void) {
    const uint32_t scr = UI16(0x01CC6424u);
    return pro_touch_in_setup() && UI8(PRO_MENU_OPEN_BYTE_ADDR) == 0u && (scr == 0u || scr == 0x0400u || scr == 0x0403u || scr == 0x0407u);
}

/* The hand that holds the camera: a touch that begins on the very edge of the screen. */
static uint32_t pro_touch_palm(uint32_t x, uint32_t y) {
    return x - UI_PALM >= PRO_TOUCH_LCD_W - 2u * UI_PALM || y - UI_PALM >= PRO_TOUCH_LCD_H - 2u * UI_PALM;
}

static uint32_t pro_touch_evf(void) {
    const uint32_t src_sz = UI32(PRO_LCDC1_MMIO_BASE + PRO_LCDC1_SRC_SIZE_OFF);
    return (src_sz & 0xFFFu) == 1280u && ((src_sz >> 16) & 0xFFFu) == 960u;
}

static uint32_t pro_touch_mode(void) {
    return gfx_pro_native_menus_get_touch_menu != (uint32_t (*)(void))0 ? gfx_pro_native_menus_get_touch_menu() : 0u;
}

static uint32_t pro_touch_live_ui_menu_cmd_sink(
    uint32_t cmd_id,
    uint32_t a1,
    uint32_t a2,
    uint32_t a3,
    void *user
) {
    (void)user;
    typedef uint32_t (*ui_menu_cmd_fn)(uint32_t, uint32_t, uint32_t, uint32_t);
    return ((ui_menu_cmd_fn)PRO_UI_MENU_CMD_FN_ADDR)(cmd_id, a1, a2, a3);
}

/* The list may have changed while the command ran: then no row is the one that was tapped. */
static uint32_t pro_touch_live_row(void *table) {
    return UI32(PRO_MENU_CTX_PTR_ADDR) == (uint32_t)(uintptr_t)table ? UI32(PRO_MENU_CTX_PTR_ADDR + 8u) : 0xFFFFFFFFu;
}
#endif

#if defined(__arm__)
/* The lines in MY MENU, as stock's own test for its tab counts them (0x02174F6C). It only reads settings. */
static uint32_t pro_touch_my_lines(void) {
    return ((uint32_t (*)(uint32_t))0x01F3596Cu)(((uint32_t (*)(uint32_t))0x01023130u)(0x3A9u));
}

/* MY MENU SETTING is one screen for all it does. Stock's state in SET UP says what: 4 choosing a line, with tabs of its own,
 * 5 and 7 the place for it, 6 and 8 which one to move or remove. The question after 8 is a list below that one. */
static void pro_touch_my_setting(uint32_t owner, uint32_t root, ProTouchLiveMenuCtx *c) {
    const uint32_t state = UI16(0x02D6A89Cu), below = root && UI8(root + 2u) == 5u;
    c->top    = UI32(PRO_MENU_CTX_PTR_ADDR + 0x0Cu) / 8u * 8u;
    c->level  = 2u;
    c->picker = 2u;
    if (state != 4u) {
        c->kind = state & 1u ? PRO_TOUCH_PLACE : PRO_TOUCH_FULL;
        if (!below) return;
        c->kind   = PRO_TOUCH_POPUP;                 /* CANCEL, REMOVE: keys only, beside it is BACK */
        c->beside = 1u;
        return;
    }
    const uint32_t *e = (const uint32_t *)(uintptr_t)UI32((below ? root : owner) + 0x14u);
    c->kind      = PRO_TOUCH_PAGE;
    c->level     = below;
    c->picker    = 1u;
    c->setup_tab = 99u;
    c->tab       = c->row;
    for (; c->tabs < 8u && e[2u * c->tabs] != 0x7FFFFFFEu; ++c->tabs)
        if (e[2u * c->tabs + 1u] == owner) c->tab = c->tabs;
}

/* How the open list is drawn and where its cursor is, all from stock's own tables and its live menu state. */
static void pro_touch_context(uint32_t owner, uint32_t mode, uint32_t tap, ProTouchLiveMenuCtx *c) {
    *c = (ProTouchLiveMenuCtx){0};
    c->touch_mode  = mode;
    c->menu_handle = UI16(owner);
    c->row         = UI32(PRO_MENU_CTX_PTR_ADDR + 0x08u);
    c->visible     = UI32(PRO_MENU_CTX_PTR_ADDR + 0x10u);
    c->entries     = UI32(PRO_MENU_CTX_PTR_ADDR + 0x18u);
    c->state       = (const uint8_t *)(uintptr_t)(PRO_MENU_CTX_PTR_ADDR + 0x20u);
    c->rows        = 8u;
    c->lifted      = !(UI8(UI_TP + 0x2Cu) & 0x80u);
    c->row_now     = pro_touch_live_row;
    if (c->entries > 256u) c->entries = 0u;
    const uint32_t scr = pro_touch_list_scr(UI16(0x01CC6424u)), top = pro_touch_root(owner);
    const uint32_t type = UI8(owner + 2u), root = UI32(owner + 0x10u), eight = UI32(owner + 8u) == 8u;
    const uint32_t up = root ? UI32(root + 0x10u) : 0u;
    if (!scr || !top) return;                        /* keys only */
    const uint32_t danger = pro_touch_danger(owner);
    if (danger && (k_touch_screens[scr - 1u].kind != UI_ROWS || type == 4u)) return;     /* never, whatever screen it stands on */
    const uint32_t kind = k_touch_screens[scr - 1u].kind;
    if (kind == PRO_TOUCH_GRID) {
        if (type == 2u && (c->entries == 16u || c->entries == 12u || c->entries == 8u || c->entries == 4u)) c->kind = PRO_TOUCH_GRID;
        return;
    }
    if (kind == PRO_TOUCH_PLACE) { pro_touch_my_setting(owner, root, c); return; }
    if (kind == PRO_TOUCH_FULL) {
        if ((type != 8u && type != 10u) || !eight) return;
        c->kind  = PRO_TOUCH_FULL;
        c->level = 2u;
        c->boxes = type == 8u;
        c->top   = UI32(PRO_MENU_CTX_PTR_ADDR + 0x0Cu) / 8u * 8u;
        return;
    }
    if (kind == PRO_TOUCH_LIST) {
        c->kind     = PRO_TOUCH_LIST;
        c->level    = 2u;
        c->split[0] = 4u * k_touch_screens[scr - 1u].split0;
        c->ends     = k_touch_screens[scr - 1u].mid;
        c->rows     = UI32(owner + 8u);              /* five where words of help stand below them */
        if (c->rows - 1u > 7u) c->rows = 8u;
        c->top      = UI32(PRO_MENU_CTX_PTR_ADDR + 0x0Cu) / c->rows * c->rows;
        return;
    }
    if (kind != UI_ROWS || type == 4u) {
        /* Columns: each is a list of its own below the one that holds them. A list drawn as columns on a screen that is
         * not in the table still takes drags, OK and BACK. */
        if (type != 4u && type != 5u) return;
        c->kind     = type == 4u ? PRO_TOUCH_COLUMN : PRO_TOUCH_SLIDER;
        c->level    = 2u;
        c->mid      = 4u * k_touch_screens[scr - 1u].mid;
        c->split[0] = 4u * k_touch_screens[scr - 1u].split0;
        c->split[1] = 4u * k_touch_screens[scr - 1u].split1;
        c->ends     = k_touch_screens[scr - 1u].scr == 0x497u;
        const uint32_t *e = root ? (const uint32_t *)(uintptr_t)UI32(root + 0x14u) : (const uint32_t *)0;
        for (uint32_t i = 0u; e && i < 8u && e[2u * i] != 0x7FFFFFFEu; ++i)
            if (e[2u * i + 1u] == owner) c->tab = i;
        return;
    }
    if (!root) {
        c->kind = top == 0x0151F210u ? PRO_TOUCH_KEYS_ONLY : PRO_TOUCH_PAGE;
        c->tab  = c->row;
    } else if (!up && top != 0x0151F210u) {
        c->kind  = type == 0u && eight ? PRO_TOUCH_PAGE : PRO_TOUCH_KEYS_ONLY;
        c->level = 1u;
    } else {
        /* A list of values keeps the id of the page it is drawn over. A page has an id of its own.
         * MY MENU, number 0x62 or for movies 0x69, holds lists of other pages. They keep those pages' numbers, 0x5D to 0x68. */
        c->level = 2u;
        const uint32_t item = UI16(owner + 4u), play = root == UI_PLAY_ROOT + 0x20u;     /* right below its page. SET UP's lists hang there too */
        const uint32_t mine = !up || UI16(root) == 0x62u || UI16(root) == 0x69u;
        /* Four lists of the movie page 0x66 keep 0x5E, the number of the photo page they are copied from. */
        const uint32_t over = !mine && UI16(root) != 0x66u ? UI16(root) == c->menu_handle || (play && pro_touch_play_value(item)) : c->menu_handle - 0x5Du < 12u;
        if (type == 3u)
            c->kind = over ? PRO_TOUCH_WHEEL : PRO_TOUCH_KEYS_ONLY;
        else if (type == 0u || type == 8u)
            c->kind = over ? up && UI16(up) == c->menu_handle ? PRO_TOUCH_KEYS_ONLY : PRO_TOUCH_POPUP : eight ? PRO_TOUCH_FULL : PRO_TOUCH_KEYS_ONLY;
        else
            c->kind = PRO_TOUCH_KEYS_ONLY;
        if (play && c->kind == PRO_TOUCH_FULL) c->kind = PRO_TOUCH_KEYS_ONLY;
        c->left_sets = c->kind == PRO_TOUCH_WHEEL && item - 0x3D7u < 2u;
        if (c->kind == PRO_TOUCH_FULL)               /* COMMAND DIAL SETTING looks like the list of the Fn buttons */
            c->split[0] = item == 0x320u ? 740u : 4u * k_touch_screens[scr - 1u].split0;
        c->beside = over && c->kind != PRO_TOUCH_KEYS_ONLY && play && !pro_touch_play_value(item);
    }
    if (danger) {                                    /* at most BACK beside the list */
        c->beside = c->kind == PRO_TOUCH_POPUP;
        if (!c->beside) { c->kind = PRO_TOUCH_KEYS_ONLY; return; }
    }
    if (c->level < 2u && c->kind == PRO_TOUCH_PAGE) {
        /* The last entry shows only while a custom setting is edited, by stock's own flag (its test at 0x02174F8C), and then
         * in the place of MY MENU. Playback has no such entry. SET UP is the entry with value 0x117. */
        const uint32_t *e = (const uint32_t *)(uintptr_t)UI32((root ? root : owner) + 0x14u);
        const uint32_t edit = top != UI_PLAY_ROOT && UI8(0x01CC4317u) == 1u;
        for (; c->tabs < 16u && e[2u * c->tabs] != 0x7FFFFFFEu; ++c->tabs) {
            if (e[2u * c->tabs + 1u] == owner) c->tab = c->tabs;
            if (e[2u * c->tabs] == 0x117u) c->setup_tab = c->tabs;
            /* Only an empty MY MENU is greyed. The states in the menu say nothing here: they are the page's while the
             * cursor is in one, and 3 for the group that is not shown. So stock's own count of its lines is asked. */
            if (tap && !edit && e[2u * c->tabs] == 0x114u && !pro_touch_my_lines()) c->greyed_tabs |= 1u << c->tabs;
        }
        if (c->tabs && top != UI_PLAY_ROOT) --c->tabs;
        if (edit && c->tab == c->tabs) --c->tab;
    }
    if (c->kind != PRO_TOUCH_POPUP)                  /* pages are fixed, only a popup slides */
        c->top = UI32(PRO_MENU_CTX_PTR_ADDR + 0x0Cu) / 8u * 8u;
    else
        c->top = c->visible > 8u ? UI32(PRO_MENU_CTX_PTR_ADDR + 0x14u) : 0u;
}

/* What still follows a tap: the same key again, OK on the value it chose, or the rest of the way to a tab. Only stock's
 * screen task uses it. */
static struct {
    uint32_t list, since, sent;
    uint8_t key, up;         /* up: the key to let go */
    uint8_t more, ok;        /* the same key that often again. ok: the key that sets the value */
    uint8_t row, tab;        /* the value that ok is for, or the tab to go to */
    uint8_t tries;           /* how often the last key was sent */
    uint8_t later;           /* a tap that came while SET UP was opening, and where */
    uint16_t x, y;
    uint8_t then, thens;     /* another key after that, so often */
    uint8_t moves, was;      /* the key moves the cursor, which was here. Until it has, stock did not take the key */
    uint32_t cards;          /* the status of both cards at the tap */
} g_pro_touch_next;

/* What stock compares and stores before it reports a card that came, went or failed (0x02346C00): two bytes per slot. */
static uint32_t pro_touch_cards(void) {
    const uint32_t m = UI32(0x02A44A04u);
    return m ? UI8(m + 0x40u) | UI8(m + 0x43u) << 8 | UI8(m + 0x90u) << 16 | (uint32_t)UI8(m + 0x93u) << 24 : 0u;
}

static void pro_touch_follow(uint32_t list, uint32_t r, const ProTouchLiveMenuCtx *c) {
    g_pro_touch_next.key   = (uint8_t)PRO_TOUCH_KEY(r);
    g_pro_touch_next.up    = g_pro_touch_next.key;
    g_pro_touch_next.ok    = !(r & PRO_TOUCH_THEN_OK) ? 0u : c->left_sets ? PRO_EV_KEY_8DIR_L : PRO_EV_KEY_EXE_OK;
    g_pro_touch_next.tab   = (r & 0x400u) ? (uint8_t)(r >> 16) : 0u;
    /* The entry that OK is for. For a tab, the one the key is pressed on: SET UP, or its neighbour on the way there. */
    g_pro_touch_next.row   = (uint8_t)(!(r & 0x400u) ? r >> 16 : c->tab == c->setup_tab ? c->tab : c->tab < c->setup_tab ? c->setup_tab - 1u : c->setup_tab + 1u);
    g_pro_touch_next.more  = (uint8_t)(r >> 12 & 7u);
    g_pro_touch_next.then  = (uint8_t)(r >> 16);
    g_pro_touch_next.thens = (r & 0x800u) ? (uint8_t)(r >> 24) : 0u;
    g_pro_touch_next.since = g_pro_touch_next.sent = UI32(UI_TICK);
    g_pro_touch_next.cards = pro_touch_cards();
    g_pro_touch_next.tries = 0u;
    g_pro_touch_next.was   = (uint8_t)UI32(PRO_MENU_CTX_PTR_ADDR + 8u);
    g_pro_touch_next.moves = c->kind >= PRO_TOUCH_POPUP && c->kind < PRO_TOUCH_COLUMN &&
                             (g_pro_touch_next.key == PRO_EV_KEY_8DIR_U || g_pro_touch_next.key == PRO_EV_KEY_8DIR_D);
    g_pro_touch_next.list  = g_pro_touch_next.ok || g_pro_touch_next.tab || g_pro_touch_next.more || g_pro_touch_next.thens || g_pro_touch_next.moves ? list : 0u;
}

/* The next event of stock's screen task, or -50 when none came for ms. The same call on the same mailbox as stock's own
 * read at 0x021F856C, which has no limit, and the same copying after it. */
static int32_t pro_touch_wait(uint32_t *ev, uint32_t *sub, uint32_t *payload, int32_t ms) {
    uint32_t m[3] = { 0u, 0u, 0x03362048u };
    const int32_t r = ((int32_t (*)(uint32_t, uint32_t *, int32_t))0x012B6EE8u)(1u, m, ms);
    if (r) return r;
    *ev  = UI32(0x03362048u);
    *sub = UI32(0x0336204Cu);
    if (*ev == 0x8044u) *(volatile uint32_t *)(uintptr_t)0x019F975Cu += 1u;
    for (uint32_t i = 0u; i < 12u; ++i) payload[i] = UI32(0x03362050u + 4u * i);
    return 0;
}

#define UI_OVER 0xFFFFu

/* A tap on the list that is open now, and what has to follow it. */
static uint32_t pro_touch_act(ProTouchUiLiveState *st, uint32_t r, uint32_t owner, uint32_t mode, ProTouchLiveMenuCtx *c) {
    const uint32_t tbl = UI32(PRO_MENU_CTX_PTR_ADDR);
    if (r == PRO_TOUCH_AGAIN) {                      /* the tap was on a row while the cursor stood in the tabs */
        r = 0u;
        if (tbl != owner && pro_touch_screen() == tbl) {
            pro_touch_context(tbl, mode, 0u, c);
            c->entered = 1u;
            if (c->kind == PRO_TOUCH_PAGE && c->level == 1u)
                r = pro_touch_tap(st, c, st->from_x, st->from_y, 0u, pro_touch_live_ui_menu_cmd_sink, (void *)(uintptr_t)tbl);
        }
    }
    if (r) pro_touch_follow(tbl, r, c);
    return PRO_TOUCH_KEY(r);
}

/* The key that has to come next. 0: none yet, wait. UI_OVER: it is over. */
static uint32_t pro_touch_next_key(void) {
    const uint32_t tbl = UI32(PRO_MENU_CTX_PTR_ADDR), passed = UI32(UI_TICK) - g_pro_touch_next.sent;
    if ((g_pro_touch_next.later || g_pro_touch_next.tab) && pro_touch_opening()) return 0u;
    if (g_pro_touch_next.later) {
        const uint32_t now = pro_touch_screen();
        if (now == PRO_TOUCH_NOBODY && pro_touch_in_setup()) return 0u;
        g_pro_touch_next.later = 0u;
        ProTouchUiLiveState *const st = &g_pro_touch_ui_live;
        ProTouchLiveMenuCtx c;
        if (now <= PRO_TOUCH_NOBODY || !pro_touch_in_setup()) return UI_OVER;      /* something else opened: not what was tapped */
        pro_touch_context(tbl, pro_touch_mode(), 1u, &c);
        if (c.kind != PRO_TOUCH_PAGE && c.kind != PRO_TOUCH_FULL) return UI_OVER;
        st->from_x = g_pro_touch_next.x;
        st->from_y = g_pro_touch_next.y;
        const uint32_t r = pro_touch_tap(st, &c, st->from_x, st->from_y, 0u, pro_touch_live_ui_menu_cmd_sink, (void *)(uintptr_t)tbl);
        /* MENU/OK leads back into a list of SET UP. The finger did not see it: a row is marked, no key is sent */
        if (c.kind == PRO_TOUCH_FULL && PRO_TOUCH_KEY(r)) return UI_OVER;
        const uint32_t key = pro_touch_act(st, r, tbl, pro_touch_mode(), &c);
        return key ? key : UI_OVER;
    }
    /* On the way to a tab the page is closed for a moment before stock says that SET UP is coming. */
    if (UI8(PRO_MENU_OPEN_BYTE_ADDR) == 0u) return g_pro_touch_next.tab ? 0u : UI_OVER;
    if (g_pro_touch_next.tab) {
        /* The key has moved the cursor to the tab beside. Wait until that one stands. */
        if (pro_touch_screen() != tbl) return 0u;
        ProTouchLiveMenuCtx c;
        pro_touch_context(tbl, 1u, 1u, &c);
        if (c.kind != PRO_TOUCH_PAGE || c.tab == g_pro_touch_next.row || pro_touch_in_setup() != (c.tab == c.setup_tab)) return 0u;
        const uint32_t r = pro_touch_tab(&g_pro_touch_ui_live, &c, (int32_t)g_pro_touch_next.tab - 1, pro_touch_live_ui_menu_cmd_sink, (void *)(uintptr_t)tbl);
        pro_touch_follow(tbl, r, &c);
        return r ? PRO_TOUCH_KEY(r) : UI_OVER;
    }
    if (tbl != g_pro_touch_next.list || pro_touch_screen() != tbl) return UI_OVER;    /* closed, or a question stands before it */
    if (g_pro_touch_next.more || g_pro_touch_next.thens) {
        if (passed < 6u) return 0u;
        if (!g_pro_touch_next.more) {
            g_pro_touch_next.key   = g_pro_touch_next.then;
            g_pro_touch_next.more  = g_pro_touch_next.thens;
            g_pro_touch_next.thens = 0u;
        }
        --g_pro_touch_next.more;
        g_pro_touch_next.since = UI32(UI_TICK);
        return g_pro_touch_next.key;
    }
    const uint32_t row = UI32(PRO_MENU_CTX_PTR_ADDR + 8u);
    uint32_t key = g_pro_touch_next.key;
    if (!g_pro_touch_next.moves || row != g_pro_touch_next.was) {
        if (g_pro_touch_next.moves) g_pro_touch_next.moves = g_pro_touch_next.tries = 0u;
        if (row != g_pro_touch_next.row || !g_pro_touch_next.ok) return UI_OVER;
        key = g_pro_touch_next.ok;
    }
    if (g_pro_touch_next.tries && passed < 6u) return 0u;      /* 60 ms before the same key again */
    if (g_pro_touch_next.tries++ > 3u) return UI_OVER;
    return key;
}

/* The few events that may pass while a tap waits, by the names stock has for them at 0x01044800 and 0x01074000. All others
 * end it: keys, power, battery, heat, sleep, cards, doors, lens, Playback, and every number that is not known here. */
static uint32_t pro_touch_passes(uint32_t ev) {
    const uint32_t tab = g_pro_touch_next.tab, value = !tab && !g_pro_touch_next.later;
    return ev == 0x8029u || ev == 0x8053u ||         /* COMPLETE, ACCEPT: SET UP has opened, a page has changed */
           ev == 0x8044u || ev == 0x8046u ||         /* UPDATE_REC, UPDATE_SYS: draw again */
           /* A new value: stock draws again and takes no OK meanwhile. UPDATE_MEDIA: the number of photos left, but
            * also a card that comes, goes or fails (0x023469B0). Then the tap is over. TIMING_POWER_SAVE_NONOPE_OFF: a setting was
            * changed, so the camera is not idle (0x020CD1A4) */
           (value && (ev == 0xA0BCu || (ev == 0x8045u && pro_touch_cards() == g_pro_touch_next.cards))) ||
           (tab && ev == 0xA005u) ||                 /* MODECHG: only on the way to a tab, from or to SET UP */
           ev - PRO_EV_TP_GESTURE_UNTOUCH <= PRO_EV_TP_GESTURE_PINCH_END - PRO_EV_TP_GESTURE_UNTOUCH;     /* a new tap takes its place */
}

/* Before stock waits for its next event. A key is two events for stock, the second with 0x800 when it is let go. While one
 * is held stock takes no other. So ours is let go at once. A key that still has to follow waits until stock had nothing
 * else to do for 20 ms, or for 30 ms: in movie mode there is always something. Stock also takes no key for some 50 ms after
 * a new film, not from its own buttons either. So the arrow is sent again until the cursor has moved, and OK until the
 * list has closed, at most four times and only on the same value of the same list.
 * Returns 0: wait as stock does. 1: ours. 2: an event of stock's. */
uint32_t gfx_pro_touch_ui_next(uint32_t *ev, uint32_t *sub, uint32_t *payload) {
    if (g_pro_touch_next.up) {
        pro_touch_swallow_event(ev, sub, payload);
        *ev = 0x800u | g_pro_touch_next.up;
        g_pro_touch_next.up = 0u;
        return 1u;
    }
    if (g_pro_touch_next.list == 0u) return 0u;
    for (uint32_t due = UI32(UI_TICK) - g_pro_touch_next.sent >= 3u;
         UI32(UI_TICK) - g_pro_touch_next.since <= (g_pro_touch_next.later || g_pro_touch_next.tab ? 500u : 100u); due = 1u) {
        const uint32_t key = due ? pro_touch_next_key() : 0u;
        if (key == UI_OVER) break;
        if (key) {
            pro_touch_swallow_event(ev, sub, payload);        /* an empty event, then the key */
            *ev = key;
            g_pro_touch_next.up   = (uint8_t)key;
            g_pro_touch_next.sent = UI32(UI_TICK);
            if (key == PRO_EV_KEY_EXE_OK || key == PRO_EV_KEY_8DIR_L) g_pro_touch_ui_live.quiet = UI32(UI_TICK);
            return 1u;
        }
        const int32_t w = pro_touch_wait(ev, sub, payload, 20);
        if (w == 0) {
            if (!pro_touch_passes(*ev)) {      /* stock has something else to do: the tap is over */
                g_pro_touch_next.list  = 0u;
                g_pro_touch_next.later = 0u;
            }
            return 2u;
        }
        if (w != -50) break;
    }
    g_pro_touch_next.list  = 0u;                     /* after a second it is not what the finger meant. SET UP has five */
    g_pro_touch_next.later = 0u;
    return 0u;
}
#endif

void gfx_pro_hook_touch_ui_recv(
    uint32_t *ev_id_ptr,
    uint32_t *ev_sub_ptr,
    uint32_t *ev_payload_ptr
) {
    if (!ev_id_ptr || !ev_sub_ptr || !ev_payload_ptr) return;

#if defined(__arm__)
    const uint32_t ev_id = *ev_id_ptr;
    /* Keys, timers and power-off leave here. Nothing above or in this line writes memory. */
    if (ev_id < PRO_EV_TP_GESTURE_UNTOUCH || ev_id > PRO_EV_TP_GESTURE_PINCH_END) return;

    const uint32_t mode = pro_touch_mode();
    if (mode == 0u) return;                          /* OFF: stock's event as it came */

    ProTouchUiLiveState *const st = &g_pro_touch_ui_live;
    const uint32_t now = pro_touch_screen();
    st->touch_hits++;
    const uint32_t owner = pro_touch_ui_owner(st, ev_payload_ptr[0]);
    if (owner == 0u) {
        /* Stock's from the first contact on. Under a menu it only learns that the finger is gone. */
        if (ev_id != PRO_EV_TP_GESTURE_UNTOUCH && (now || UI8(PRO_TP_ENABLE_BYTE_ADDR) == 0u))
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        return;
    }

    if (owner == PRO_TOUCH_LATER) {                  /* only a tap waits until SET UP stands, and only the last one */
        const uint32_t id = ev_payload_ptr[0], x = ev_payload_ptr[1], y = ev_payload_ptr[2];
        const uint32_t used = st->moved && st->moved_id == (uint16_t)id;
        if (!used && ev_id != PRO_EV_TP_GESTURE_PRESS) {
            if (ev_id <= PRO_EV_TP_GESTURE_DOUBLETAP && ev_id != PRO_EV_TP_GESTURE_LONGPRESS && !pro_touch_evf()) {
                g_pro_touch_next.x     = (uint16_t)x;
                g_pro_touch_next.y     = (uint16_t)y;
                g_pro_touch_next.tab   = g_pro_touch_next.more = g_pro_touch_next.thens = g_pro_touch_next.ok = g_pro_touch_next.moves = 0u;
                g_pro_touch_next.later = 1u;
                g_pro_touch_next.list  = PRO_TOUCH_LATER;
                g_pro_touch_next.since = g_pro_touch_next.sent = UI32(UI_TICK);
            }
            st->moved    = 1u;                       /* this finger has said what it had to */
            st->moved_id = (uint16_t)id;
        }
        pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        return;
    }

    uint32_t r = 0u;
    if (owner == now && owner != PRO_TOUCH_NOBODY && !pro_touch_evf()) {
        ProTouchLiveMenuCtx c;
        pro_touch_context(owner, mode, ev_id != PRO_EV_TP_GESTURE_DRAG, &c);
        if (ev_id == PRO_EV_TP_GESTURE_DRAG && g_pro_touch_next.list == owner && g_pro_touch_next.moves && c.row == g_pro_touch_next.was &&
            UI32(UI_TICK) - g_pro_touch_next.since <= 100u) {
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);    /* the row before is still on its way. The finger's next point counts */
            return;
        }
        r = gfx_pro_touch_ui_dispatch_event(st, ev_id, ev_payload_ptr, &c, pro_touch_live_ui_menu_cmd_sink, (void *)(uintptr_t)owner);
        r = pro_touch_act(st, r, owner, mode, &c);
    }
    const uint32_t key = PRO_TOUCH_KEY(r);
    pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
    if (key) {
        *ev_id_ptr = key;
        if (key == PRO_EV_KEY_EXE_OK || key == PRO_EV_KEY_DISP_BACK) st->quiet = UI32(UI_TICK);   /* the screen changes */
    }
#endif
}

uint32_t gfx_pro_hook_tp_gate(void) {
#if defined(__arm__)
    if (pro_touch_mode() == 0u) {                    /* OFF: stock's own answer, and nothing else */
        if (g_pro_tp_gate_forced) g_pro_tp_gate_forced = 0u;
        return UI8(PRO_TP_ENABLE_BYTE_ADDR);
    }
    const uint32_t now = pro_touch_screen();
    {
        for (uint32_t f = 0u; f < 2u; ++f) {
            const uint32_t tp = UI_TP + 12u * f;
            /* Stock keeps a quick tap back for 0.3 s, in case it becomes a double tap. With 0 here, its own code sends it at
             * once. Only for a touch that began on a list, just as it lifts, and while a list is still shown: in Live View
             * the wait stays. Stock copies the word anew for every touch. */
            if (UI8(tp + 0x32u) == 3u && now > PRO_TOUCH_NOBODY &&
                pro_touch_ui_owner(&g_pro_touch_ui_live, UI32(tp + 0x34u)) > PRO_TOUCH_NOBODY)
                *(volatile uint32_t *)(uintptr_t)UI_TP_TWICE = 0u;
            if (UI8(tp + 0x32u) != 1u) continue;
            /* Shortly after OK or BACK a new touch still means the screen that is going away. */
            const uint32_t late = UI32(UI_TICK) - g_pro_touch_ui_live.quiet < (now ? UI_QUIET_IN : UI_QUIET), other = UI_TP + 12u * (1u - f);
            pro_touch_ui_contact(&g_pro_touch_ui_live, UI32(tp + 0x34u),
                                 UI8(other + 0x32u) - 1u < 2u ? UI32(other + 0x34u) : 0u,
                                 late || (now && (f || pro_touch_palm(UI16(tp + 0x2Eu), UI16(tp + 0x30u)))) ? PRO_TOUCH_NOBODY :
                                 now == PRO_TOUCH_NOBODY && pro_touch_opening() ? PRO_TOUCH_LATER : now);
        }
    }

    /* Stock TOUCH SCREEN SETTING is ON -> leave TSK_TOUCHPANEL untouched. */
    if (UI8(PRO_TP_ENABLE_BYTE_ADDR) != 0u) {
        g_pro_tp_gate_forced = 0u;
        return 1u;
    }

    if (now > PRO_TOUCH_NOBODY && !pro_touch_evf()) {
        if (g_pro_tp_gate_forced == 0u) {
            /* Clear stale gesture state on 0 -> 1 transition (pure leaf @ 0x0124FC70). */
            g_pro_tp_gate_forced = 1u;
            typedef void (*tp_clear_fn)(void);
            ((tp_clear_fn)PRO_TP_GESTURE_CLEAR_FN_ADDR)();
        }
        return 1u;
    }

    g_pro_tp_gate_forced = 0u;
    return 0u;
#else
    return 0u;
#endif
}

#if defined(__arm__)
__attribute__((naked)) uint32_t gfx_pro_tramp_touch_ui_recv(uint32_t *req) {
    __asm__ volatile(
        "push {r4, lr}\n\t"
        "mov  r4, r0\n\t"
        "ldr  r0, [r4, #4]\n\t"
        "ldr  r1, [r4, #8]\n\t"
        "ldr  r2, [r4, #12]\n\t"
        "bl   gfx_pro_touch_ui_next\n\t"
        "cmp  r0, #0\n\t"
        "bne  2f\n\t"
        "mov  r0, r4\n\t"
        "movw r12, #0x856c\n\t"
        "movt r12, #0x021f\n\t"
        "blx  r12\n\t"
        "cmp  r0, #0\n\t"
        "bne  1f\n\t"
        "2:\n\t"
        "ldr  r0, [r4, #4]\n\t"
        "ldr  r1, [r4, #8]\n\t"
        "ldr  r2, [r4, #12]\n\t"
        "bl   gfx_pro_hook_touch_ui_recv\n\t"
        "mov  r0, #0\n\t"
        "1:\n\t"
        "pop  {r4, pc}\n\t"
    );
}

/* Replaces `ldrb r3, [r4, #3]` @ 0x0124DFD8 (exp_orig 0xE5D43003).
 * Preserves r4..r11 and 8B SP alignment; returns effective touch-enable flag in r3. */
__attribute__((naked)) void gfx_pro_tramp_tp_gate(void) {
    __asm__ volatile(
        "push {r4, lr}\n\t"
        "bl   gfx_pro_hook_tp_gate\n\t"
        "mov  r3, r0\n\t"
        "pop  {r4, pc}\n\t"
    );
}
#endif

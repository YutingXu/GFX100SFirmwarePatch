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

static void pro_memcpy_u8(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        dst[i] = src[i];
    }
}

static uint32_t pro_memeq_u8(const uint8_t *a, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        if (a[i] != b[i]) {
            return 0u;
        }
    }
    return 1u;
}

static uint32_t pro_read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           ((uint32_t)p[3]);
}

static uint16_t pro_read_be16(const uint8_t *p) {
    return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static int32_t pro_iabs32(int32_t v) {
    return (v < 0) ? -v : v;
}

/* ============================================================================
 * 1. Rear LCD 60.00 Hz / 59.94 Hz RAM-Mirror Controller
 * ========================================================================== */

void pro_lcd60_init(ProLcd60HzState *st) {
    if (!st) return;
    uint8_t *raw = (uint8_t *)st;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(*st); i++) {
        raw[i] = 0u;
    }
}

uint32_t pro_lcd60_validate_mirror(const uint8_t *eeprom_mirror, uint32_t mirror_size) {
    if (!eeprom_mirror) return 0u;
    if (mirror_size < (PRO_LCD_PER4_50HZ_OFF + PRO_LCD_PERIOD_SIZE)) return 0u;

    /*
     * Verify untouched stock Rear LCD template slots 1 (60.00 Hz) & 3 (59.94 Hz):
     *   - Slot 1 @ 0x4f0: Htotal = 1125 (0x0465), Vtotal = 800 (0x0320), period = 900,000 (0x000DBBA0)
     *   - Slot 3 @ 0x524: Htotal = 1155 (0x0483), Vtotal = 780 (0x030C), period = 900,900 (0x000DBF24)
     * Note: bytes [1..2] hold BE16 Htotal, bytes [12..13] hold BE16 Vtotal.
     */
    uint16_t s1_htot = pro_read_be16(eeprom_mirror + PRO_LCD_SLOT1_60HZ_OFF + 1u);
    uint16_t s1_vtot = pro_read_be16(eeprom_mirror + PRO_LCD_SLOT1_60HZ_OFF + 12u);
    uint32_t p1_val  = pro_read_be32(eeprom_mirror + PRO_LCD_PER1_60HZ_OFF);

    uint16_t s3_htot = pro_read_be16(eeprom_mirror + PRO_LCD_SLOT3_5994HZ_OFF + 1u);
    uint16_t s3_vtot = pro_read_be16(eeprom_mirror + PRO_LCD_SLOT3_5994HZ_OFF + 12u);
    uint32_t p3_val  = pro_read_be32(eeprom_mirror + PRO_LCD_PER3_5994HZ_OFF);

    if (s1_htot != 1125u || s1_vtot != 800u || p1_val != PRO_LCD_PERIOD_60HZ_VAL) {
        return 0u;
    }
    if (s3_htot != 1155u || s3_vtot != 780u || p3_val != PRO_LCD_PERIOD_5994HZ_VAL) {
        return 0u;
    }
    return 1u;
}

static inline void pro_disp_dmb_sy(void) {
#if defined(__arm__)
    __asm__ volatile("dmb sy" ::: "memory");
#endif
}

static void pro_disp_clean_dcache(const void *ptr, uint32_t len) {
#if defined(__arm__)
    if (!ptr || len == 0u) return;
    uintptr_t cur = ((uintptr_t)ptr) & ~(uintptr_t)31u;
    uintptr_t end = ((uintptr_t)ptr) + (uintptr_t)len;
    __asm__ volatile("dmb sy" ::: "memory");
    while (cur < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(cur) : "memory");
        cur += 32u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)ptr;
    (void)len;
#endif
}

static uint32_t pro_lcd60_slots_are_stock_50hz(const uint8_t *eeprom_mirror) {
    static const uint32_t k_slot_offs[3] = {
        PRO_LCD_SLOT0_50HZ_OFF, PRO_LCD_SLOT2_50HZ_OFF, PRO_LCD_SLOT4_50HZ_OFF
    };
    static const uint32_t k_per_offs[3] = {
        PRO_LCD_PER0_50HZ_OFF, PRO_LCD_PER2_50HZ_OFF, PRO_LCD_PER4_50HZ_OFF
    };
    for (uint32_t i = 0u; i < 3u; i++) {
        uint16_t htot = pro_read_be16(eeprom_mirror + k_slot_offs[i] + 1u);
        uint16_t vtot = pro_read_be16(eeprom_mirror + k_slot_offs[i] + 12u);
        uint32_t per  = pro_read_be32(eeprom_mirror + k_per_offs[i]);
        if (htot != 1200u || vtot != 900u || per != PRO_LCD_PERIOD_50HZ_VAL) {
            return 0u;
        }
    }
    return 1u;
}

static uint32_t pro_lcd60_write_slots(
    uint8_t *eeprom_mirror,
    const uint8_t *slot0_src,
    const uint8_t *slot2_src,
    const uint8_t *slot4_src,
    const uint8_t *per0_src,
    const uint8_t *per2_src,
    const uint8_t *per4_src
) {
    static const uint16_t k_dst_offs[6] = {
        PRO_LCD_SLOT0_50HZ_OFF, PRO_LCD_SLOT2_50HZ_OFF, PRO_LCD_SLOT4_50HZ_OFF,
        PRO_LCD_PER0_50HZ_OFF,  PRO_LCD_PER2_50HZ_OFF,  PRO_LCD_PER4_50HZ_OFF
    };
    const uint8_t *const srcs[6] = {
        slot0_src, slot2_src, slot4_src,
        per0_src,  per2_src,  per4_src
    };
    uint32_t changed = 0u;
    pro_disp_dmb_sy();

    for (uint32_t i = 0u; i < 6u; i++) {
        uint32_t sz = (i < 3u) ? PRO_LCD_SLOT_SIZE : PRO_LCD_PERIOD_SIZE;
        uint8_t *dst = eeprom_mirror + k_dst_offs[i];
        if (!pro_memeq_u8(dst, srcs[i], sz)) {
            pro_memcpy_u8(dst, srcs[i], sz);
            changed = 1u;
        }
    }

    if (changed) {
        pro_disp_clean_dcache(
            eeprom_mirror + PRO_LCD_SLOT0_50HZ_OFF,
            (PRO_LCD_PER4_50HZ_OFF + PRO_LCD_PERIOD_SIZE) - PRO_LCD_SLOT0_50HZ_OFF
        );
    }
    return changed;
}

uint32_t pro_lcd60_apply(
    ProLcd60HzState *st,
    uint8_t *eeprom_mirror,
    uint32_t mirror_size,
    uint32_t mode,
    uint32_t pal_25p_50p_active,
    ProLcdReloadFn reload_cb
) {
    if (!st || mode > (uint32_t)PRO_LCD_HZ_59_94) return 0u;
    if (!pro_lcd60_validate_mirror(eeprom_mirror, mirror_size)) return 0u;

    /* Snapshot exact original 3x26 B + 3x4 B once before any mutation.
     * Refuse to snapshot if slots 0/2/4 are NOT stock 50.00 Hz (prevents warm-boot
     * snapshotting an already-patched 60 Hz mirror as stock!). */
    if (!st->saved_valid) {
        if (!pro_lcd60_slots_are_stock_50hz(eeprom_mirror)) {
            return 0u;
        }
        pro_memcpy_u8(st->orig_slot0, eeprom_mirror + PRO_LCD_SLOT0_50HZ_OFF, PRO_LCD_SLOT_SIZE);
        pro_memcpy_u8(st->orig_slot2, eeprom_mirror + PRO_LCD_SLOT2_50HZ_OFF, PRO_LCD_SLOT_SIZE);
        pro_memcpy_u8(st->orig_slot4, eeprom_mirror + PRO_LCD_SLOT4_50HZ_OFF, PRO_LCD_SLOT_SIZE);
        pro_memcpy_u8(st->orig_per0,  eeprom_mirror + PRO_LCD_PER0_50HZ_OFF,  PRO_LCD_PERIOD_SIZE);
        pro_memcpy_u8(st->orig_per2,  eeprom_mirror + PRO_LCD_PER2_50HZ_OFF,  PRO_LCD_PERIOD_SIZE);
        pro_memcpy_u8(st->orig_per4,  eeprom_mirror + PRO_LCD_PER4_50HZ_OFF,  PRO_LCD_PERIOD_SIZE);
        st->saved_valid = 1u;
        st->applied_mode = (uint8_t)PRO_LCD_HZ_STOCK;
    }

    st->requested_mode = (uint8_t)mode;
    st->pal_bypass_active = (pal_25p_50p_active != 0u) ? 1u : 0u;

    /* PAL 25p/50p auto-bypass: keep stock 50.00 Hz cleanly while recording PAL */
    uint32_t eff_mode = (pal_25p_50p_active != 0u) ? (uint32_t)PRO_LCD_HZ_STOCK : mode;

    uint32_t changed = 0u;
    if (eff_mode == (uint32_t)PRO_LCD_HZ_STOCK) {
        changed = pro_lcd60_write_slots(
            eeprom_mirror,
            st->orig_slot0, st->orig_slot2, st->orig_slot4,
            st->orig_per0,  st->orig_per2,  st->orig_per4
        );
        if (changed) st->restore_count++;
    } else {
        uint32_t slot_off = (eff_mode == (uint32_t)PRO_LCD_HZ_60_00) ? PRO_LCD_SLOT1_60HZ_OFF : PRO_LCD_SLOT3_5994HZ_OFF;
        uint32_t per_off  = (eff_mode == (uint32_t)PRO_LCD_HZ_60_00) ? PRO_LCD_PER1_60HZ_OFF  : PRO_LCD_PER3_5994HZ_OFF;
        const uint8_t *tpl_slot = eeprom_mirror + slot_off;
        const uint8_t *tpl_per  = eeprom_mirror + per_off;
        changed = pro_lcd60_write_slots(
            eeprom_mirror,
            tpl_slot, tpl_slot, tpl_slot,
            tpl_per,  tpl_per,  tpl_per
        );
        if (changed) st->patch_count++;
    }

    st->applied_mode = (uint8_t)eff_mode;
    if (changed && reload_cb != (ProLcdReloadFn)0) {
        reload_cb();
    }
    return 1u;
}

uint32_t pro_lcd60_restore(
    ProLcd60HzState *st,
    uint8_t *eeprom_mirror,
    uint32_t mirror_size,
    ProLcdReloadFn reload_cb
) {
    if (!st || !st->saved_valid) return 0u;
    if (!pro_lcd60_validate_mirror(eeprom_mirror, mirror_size)) return 0u;

    uint32_t changed = pro_lcd60_write_slots(
        eeprom_mirror,
        st->orig_slot0, st->orig_slot2, st->orig_slot4,
        st->orig_per0,  st->orig_per2,  st->orig_per4
    );
    st->requested_mode = (uint8_t)PRO_LCD_HZ_STOCK;
    st->applied_mode = (uint8_t)PRO_LCD_HZ_STOCK;
    st->pal_bypass_active = 0u;
    if (changed) {
        st->restore_count++;
        if (reload_cb != (ProLcdReloadFn)0) {
            reload_cb();
        }
    }
    return 1u;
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
 * Verified GFX100S 2.13 LCDC1 1D LUT segment spacing headers:
 *   Bank 0 (+0x448/+0x44c): 07 07 06 06 05 05 04 04 04 04 -> 0x44556677, 0x00000044
 *   Bank 1 (+0x490/+0x494): 05 05 05 05 06 06 06 06 06 06 -> 0x66665555, 0x00000066
 * Baseline 32 monotonic 10-bit knots (0..1023) matching EEPROM 0x0e96 (Bank 0)
 * and 0x0f54 (Bank 1).
 */
#define PRO_LUT0_HDR0  0x44556677u
#define PRO_LUT0_HDR1  0x00000044u
#define PRO_LUT1_HDR0  0x66665555u
#define PRO_LUT1_HDR1  0x00000066u

static const uint16_t k_lut0_base_knots[PRO_LCDC1_LUT_KNOT_COUNT] = {
       0u,   84u,  170u,  255u,  340u,  426u,  511u,  554u,
     596u,  639u,  682u,  724u,  767u,  788u,  810u,  831u,
     852u,  874u,  895u,  906u,  916u,  927u,  938u,  948u,
     959u,  970u,  980u,  991u, 1002u, 1012u, 1023u, 1023u
};

static const uint16_t k_lut1_base_knots[PRO_LCDC1_LUT_KNOT_COUNT] = {
       0u,   29u,   48u,   70u,   91u,  112u,  133u,  154u,
     174u,  196u,  216u,  236u,  257u,  277u,  318u,  358u,
     400u,  441u,  481u,  523u,  564u,  605u,  647u,  688u,
     729u,  772u,  814u,  855u,  897u,  939u,  980u, 1023u
};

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

void pro_color_build_lut_bank(
    uint32_t profile_id,
    uint32_t bank_idx,
    uint32_t out_words[PRO_LCDC1_LUT_BANK_WORDS]
) {
    if (!out_words) return;
    if (profile_id >= (uint32_t)PRO_COLOR_PROF_COUNT) {
        profile_id = (uint32_t)PRO_COLOR_PROF_STOCK_FUJI;
    }

    const uint16_t *base_knots = (bank_idx == 0u) ? k_lut0_base_knots : k_lut1_base_knots;
    out_words[0] = (bank_idx == 0u) ? PRO_LUT0_HDR0 : PRO_LUT1_HDR0;
    out_words[1] = (bank_idx == 0u) ? PRO_LUT0_HDR1 : PRO_LUT1_HDR1;

    uint16_t prev = 0u;
    for (uint32_t w = 0u; w < 16u; w++) {
        uint32_t i0 = w * 2u;
        uint32_t i1 = i0 + 1u;

        int32_t v0 = (int32_t)base_knots[i0] + (int32_t)k_lut_delta[profile_id][i0];
        if (v0 < 0) v0 = 0;
        if (v0 > 1023) v0 = 1023;
        if ((uint16_t)v0 < prev) v0 = (int32_t)prev;
        prev = (uint16_t)v0;

        int32_t v1 = (int32_t)base_knots[i1] + (int32_t)k_lut_delta[profile_id][i1];
        if (v1 < 0) v1 = 0;
        if (v1 > 1023) v1 = 1023;
        if ((uint16_t)v1 < prev) v1 = (int32_t)prev;
        prev = (uint16_t)v1;

        out_words[2u + w] = ((uint32_t)v0 & 0x03FFu) | (((uint32_t)v1 & 0x03FFu) << 16);
    }
}

void pro_color_notify_panel_switch(ProDisplayColorState *st) {
    if (!st) return;
    /* Rear LCD <-> EVF panel switch loads a different factory CCM+LUT into LCDC1:
     * invalidate snapshot so next apply/restore never clobbers EVF with LCD calibration! */
    st->saved_valid = 0u;
}

static void pro_color_build_lut_from_saved(
    const uint32_t *saved_bank_opt,
    uint32_t profile_id,
    uint32_t bank_idx,
    uint32_t out_words[PRO_LCDC1_LUT_BANK_WORDS]
) {
    uint32_t exp_hdr0 = (bank_idx == 0u) ? PRO_LUT0_HDR0 : PRO_LUT1_HDR0;
    uint32_t exp_hdr1 = (bank_idx == 0u) ? PRO_LUT0_HDR1 : PRO_LUT1_HDR1;
    uint32_t use_saved = 0u;

    if (saved_bank_opt && saved_bank_opt[0] == exp_hdr0 && saved_bank_opt[1] == exp_hdr1) {
        /* Validate saved per-unit knots are monotonic 10-bit before building relative to them */
        use_saved = 1u;
        uint32_t prev_k = 0u;
        for (uint32_t w = 0u; w < 16u; w++) {
            uint32_t k0 = saved_bank_opt[2u + w] & 0xFFFFu;
            uint32_t k1 = (saved_bank_opt[2u + w] >> 16) & 0xFFFFu;
            if (k0 > 1023u || k1 > 1023u || k0 < prev_k || k1 < k0) {
                use_saved = 0u;
                break;
            }
            prev_k = k1;
        }
    }

    if (!use_saved) {
        pro_color_build_lut_bank(profile_id, bank_idx, out_words);
        return;
    }

    if (profile_id >= (uint32_t)PRO_COLOR_PROF_COUNT) {
        profile_id = (uint32_t)PRO_COLOR_PROF_STOCK_FUJI;
    }
    out_words[0] = exp_hdr0;
    out_words[1] = exp_hdr1;
    uint16_t prev = 0u;
    for (uint32_t w = 0u; w < 16u; w++) {
        uint32_t i0 = w * 2u;
        uint32_t i1 = i0 + 1u;
        int32_t b0 = (int32_t)(saved_bank_opt[2u + w] & 0x03FFu);
        int32_t b1 = (int32_t)((saved_bank_opt[2u + w] >> 16) & 0x03FFu);

        int32_t v0 = b0 + (int32_t)k_lut_delta[profile_id][i0];
        if (v0 < 0) v0 = 0;
        if (v0 > 1023) v0 = 1023;
        if ((uint16_t)v0 < prev) v0 = (int32_t)prev;
        prev = (uint16_t)v0;

        int32_t v1 = b1 + (int32_t)k_lut_delta[profile_id][i1];
        if (v1 < 0) v1 = 0;
        if (v1 > 1023) v1 = 1023;
        if ((uint16_t)v1 < prev) v1 = (int32_t)prev;
        prev = (uint16_t)v1;

        out_words[2u + w] = ((uint32_t)v0 & 0x03FFu) | (((uint32_t)v1 & 0x03FFu) << 16);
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

uint32_t pro_color_apply_profile(
    ProDisplayColorState *st,
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx_opt,
    uint32_t profile_id
) {
    if (!st || !lcdc1_mmio || profile_id >= (uint32_t)PRO_COLOR_PROF_COUNT) {
        return 0u;
    }

    /* Save stock LCDC1 CCM & LUT registers once before any modification */
    if (!st->saved_valid) {
        uint32_t ccm_word_base = PRO_LCDC1_CCM_REG_OFF >> 2;
        for (uint32_t i = 0u; i < PRO_LCDC1_CCM_REG_COUNT; i++) {
            st->saved_ccm_regs[i] = lcdc1_mmio[ccm_word_base + i];
        }
        uint32_t lut_word_base = PRO_LCDC1_LUT0_REG_OFF >> 2;
        for (uint32_t i = 0u; i < PRO_LCDC1_LUT_TOTAL_WORDS; i++) {
            st->saved_lut_regs[i] = lcdc1_mmio[lut_word_base + i];
        }
        pro_ccm_unpack_regs(st->saved_ccm_regs, &st->stock_ccm);

        /* If MMIO CCM was all-zero (uninitialized test buffer), default base to Identity */
        int32_t diag_sum = (int32_t)st->stock_ccm.m[0]
                         + (int32_t)st->stock_ccm.m[4]
                         + (int32_t)st->stock_ccm.m[8];
        if (diag_sum == 0) {
            st->stock_ccm = k_profile_ccm[PRO_COLOR_PROF_STOCK_FUJI];
        }
        st->saved_valid = 1u;
    }

    if (profile_id == (uint32_t)PRO_COLOR_PROF_STOCK_FUJI) {
        return pro_color_restore_stock(st, lcdc1_mmio, lcdc1_ctx_opt);
    }

    ProCcm3x3 composed;
    pro_ccm_compose_normalized(
        &st->stock_ccm,
        &k_profile_ccm[profile_id],
        k_profile_row_sums[profile_id],
        &composed
    );

    uint32_t ccm_regs[PRO_LCDC1_CCM_REG_COUNT];
    pro_ccm_pack_regs(&composed, st->saved_ccm_regs, ccm_regs);
    pro_color_write_ccm(lcdc1_mmio, lcdc1_ctx_opt, ccm_regs);

    uint32_t lut_bank[PRO_LCDC1_LUT_BANK_WORDS];
    for (uint32_t b = 0u; b < 2u; b++) {
        pro_color_build_lut_from_saved(
            st->saved_lut_regs + b * PRO_LCDC1_LUT_BANK_WORDS,
            profile_id, b, lut_bank
        );
        pro_color_write_lut_bank(lcdc1_mmio, lcdc1_ctx_opt, b, lut_bank);
    }

    st->active_profile = (uint8_t)profile_id;
    return 1u;
}

uint32_t pro_color_restore_stock(
    ProDisplayColorState *st,
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx_opt
) {
    if (!st || !st->saved_valid || !lcdc1_mmio) return 0u;
    pro_color_write_ccm(lcdc1_mmio, lcdc1_ctx_opt, st->saved_ccm_regs);
    pro_color_write_lut_bank(lcdc1_mmio, lcdc1_ctx_opt, 0u, st->saved_lut_regs);
    pro_color_write_lut_bank(
        lcdc1_mmio, lcdc1_ctx_opt, 1u, st->saved_lut_regs + PRO_LCDC1_LUT_BANK_WORDS
    );
    st->active_profile = (uint8_t)PRO_COLOR_PROF_STOCK_FUJI;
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
 * 5. Live GFX100S 2.13 TSK_UI Touch-in-Menus Hook (0x020ACA9C -> 0x021F856C)
 *    100% integer-only / VFPv4-D16 safe (ZERO NEON, ZERO D16..D31, ZERO flash writes)
 * ============================================================================ */

#if defined(__arm__)
PRO_SHARED_STATE static ProTouchUiLiveState g_pro_touch_ui_live;
PRO_SHARED_STATE static uint8_t g_pro_tp_gate_forced;
#endif

static void pro_touch_ui_reset_drag(ProTouchUiLiveState *st) {
    st->drag_active   = 0u;
    st->drag_emitted  = 0u;
    st->swipe_emitted = 0u;
    st->start_drag_x  = 0;
    st->start_drag_y  = 0;
    st->drag_accum_y  = 0;
}

static uint32_t pro_touch_clamp_coord(uint32_t v, uint32_t max_v) {
    return (v <= max_v) ? v : max_v;
}

#if defined(__arm__)
static uint32_t pro_touch_valid_tbl_addr(uint32_t tbl_addr);
#endif

static uint32_t pro_touch_tab_from_handle(uint32_t menu_handle, uint32_t fallback_tab, uint32_t is_movie) {
    /* Verified STILL_ROOT (0x01555040): 93=IQ, 94=AFMF, 95=SHOOT, 96=FLASH, 97(144/145/146/148)=SETUP(4), 98=MYMENU(5), 99=DRIVE(6)
     * Verified MOVIE_ROOT (0x0151A2B0): 100..104=0..4, 97=SETUP(5), 105=MYMENU(6), 106=DRIVE(7) */
    if (menu_handle == 97u) {
        return (is_movie != 0u) ? 5u : 4u;
    }
    static const uint8_t k_ids[17]  = {
        93u, 94u, 95u, 96u, 144u, 145u, 146u, 148u, 98u, 99u,
        100u, 101u, 102u, 103u, 104u, 105u, 106u
    };
    static const uint8_t k_tabs[17] = {
        0u, 1u, 2u, 3u, 4u, 4u, 4u, 4u, 5u, 6u,
        0u, 1u, 2u, 3u, 4u, 6u, 7u
    };
    for (uint32_t i = 0u; i < 17u; i++) {
        if (menu_handle == (uint32_t)k_ids[i]) return (uint32_t)k_tabs[i];
    }
    return (fallback_tab < MAIN_TAB_COUNT) ? fallback_tab : 0u;
}

void pro_touch_ui_live_init(ProTouchUiLiveState *st) {
    if (!st) return;
    pro_touch_ui_reset_drag(st);
    st->active_tab       = 0u;
    st->prev_drag_y      = 0;
    st->last_menu_handle = 0u;
    st->touch_hits       = 0u;
    st->cmds_dispatched  = 0u;
}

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
static uint32_t pro_touch_is_settings_or_menu_scr(uint32_t ui_mode, uint32_t scr) {
    /* 5 = SETUP/SETTINGS; 0x0400..0x04FF (except 0x0456 Q-Menu) = menu/setup screens;
     * 0x0112 = DRIVE menu. Never let Rear LCD taps leak through these to Touch-AF! */
    if (ui_mode == 5u) return 1u;
    if (scr == 0x0112u) return 1u;
    if (scr >= 0x0400u && scr < 0x0500u && scr != 0x0456u) return 1u;
    return 0u;
}
#endif

static void pro_touch_rewrite_key_event(
    uint32_t *ev_id_ptr,
    uint32_t *ev_sub_ptr,
    uint32_t key_ev_id
) {
    *ev_id_ptr = key_ev_id;
    if (ev_sub_ptr) {
        *ev_sub_ptr = 0u;
    }
    /* Stock TSK_UI (0x01F75170) inspects *(uint16_t *)(ev_id_ptr + 2) (offset +8)
     * when ev_id == 9 (DISP_B). Clear it only when ev_sub_ptr is contiguous at +4. */
    if (ev_sub_ptr == (ev_id_ptr + 1)) {
        volatile uint16_t *ev_flag = (volatile uint16_t *)((uint8_t *)ev_id_ptr + 8u);
        *ev_flag = 0u;
    }
}

static uint32_t pro_touch_ui_emit_cmd(
    ProTouchUiLiveState *st,
    ProMenuCmdSink cmd_sink,
    void *sink_user,
    uint32_t cmd_id,
    uint32_t menu_handle,
    uint32_t arg2
) {
    if (cmd_sink) {
        (void)cmd_sink(cmd_id, menu_handle, arg2, 0u, sink_user);
    }
    st->cmds_dispatched++;
    return 1u;
}

uint32_t gfx_pro_touch_ui_dispatch_event(
    ProTouchUiLiveState *st,
    uint32_t *ev_id_ptr,
    uint32_t *ev_sub_ptr,
    uint32_t *ev_payload_ptr,
    const ProTouchLiveMenuCtx *ctx,
    ProMenuCmdSink cmd_sink,
    void *sink_user
) {
    if (!st || !ev_id_ptr || !ev_payload_ptr || !ctx) return 0u;

    uint32_t ev_id = *ev_id_ptr;

    /* Pass through all non-touch events untouched; clear drag flags on physical nav keys */
    if (ev_id < PRO_EV_TP_GESTURE_UNTOUCH || ev_id > PRO_EV_TP_GESTURE_PINCH_END) {
        if (ev_id == PRO_EV_KEY_EXE_OK || ev_id == PRO_EV_KEY_DISP_BACK ||
            (ev_id >= PRO_EV_KEY_8DIR_U && ev_id <= PRO_EV_KEY_8DIR_PUSH)) {
            pro_touch_ui_reset_drag(st);
        }
        return 0u;
    }

    /* Feature OFF, menu closed, or horizontal Q-Menu (menu_type=2) -> leave stock touch untouched */
    if (ctx->touch_mode == 0u || ctx->menu_open == 0u || ctx->menu_type == 2u) {
        pro_touch_ui_reset_drag(st);
        return 0u;
    }

    /* Clear stale gesture state if active menu changed mid-touch (e.g. without UNTOUCH) */
    if (ctx->menu_handle != st->last_menu_handle) {
        pro_touch_ui_reset_drag(st);
        st->last_menu_handle = ctx->menu_handle;
    }

    st->touch_hits++;
    const uint32_t allow_drag_flick = (ctx->touch_mode == 1u) ? 1u : 0u; /* 1=TAP+DRAG, 2=TAP ONLY */
    const uint32_t menu_handle      = ctx->menu_handle;
    uint32_t actions = 0u;

    /* Compute active menu row geometry upfront so BACK zone never hijacks DRIVE row 9 (LIVE GND) */
    const uint32_t is_drive = (ctx->menu_type == 13u) ? 1u : 0u;
    uint32_t vis_rows = ctx->items_per_page;
    if (is_drive) {
        if (vis_rows == 0u || vis_rows > DRIVE_ROW_COUNT) vis_rows = DRIVE_ROW_COUNT;
    } else {
        if (vis_rows == 0u || vis_rows > 12u) vis_rows = 8u;
    }
    const uint32_t row_y0 = is_drive ? DRIVE_TOP_Y : MAIN_LIST_TOP_Y;
    const uint32_t row_h  = is_drive
        ? DRIVE_ROW_H
        : ((vis_rows > 8u) ? ((MAIN_LIST_BOT_Y - MAIN_LIST_TOP_Y) / vis_rows) : MAIN_ROW_H);
    const uint32_t back_min_y = (is_drive && vis_rows >= DRIVE_ROW_COUNT) ? DRIVE_BOT_Y : MAIN_LIST_BOT_Y;

    if (ev_id == PRO_EV_TP_GESTURE_UNTOUCH) {
        pro_touch_ui_reset_drag(st);
        pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        return 0u;
    }

    /* Suppress LONGPRESS / PINCH / 2-finger DRAG (0xB015) / 2-finger END (0xB016) inside menus */
    if (ev_id == PRO_EV_TP_GESTURE_LONGPRESS ||
        ev_id == PRO_EV_TP_GESTURE_PINCH ||
        ev_id == PRO_EV_TP_GESTURE_DRAG_END ||
        ev_id == PRO_EV_TP_GESTURE_PINCH_END) {
        pro_touch_ui_reset_drag(st);
        pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        return 0u;
    }

    if (ev_id == PRO_EV_TP_GESTURE_PRESS) {
        int32_t x = (int32_t)pro_touch_clamp_coord(ev_payload_ptr[1], PRO_TOUCH_LCD_W - 1u);
        int32_t y = (int32_t)pro_touch_clamp_coord(ev_payload_ptr[2], PRO_TOUCH_LCD_H - 1u);
        pro_touch_ui_reset_drag(st);
        st->drag_active  = 1u;
        st->start_drag_x = x;
        st->start_drag_y = y;
        st->prev_drag_y  = y;
        pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        return 0u;
    }

    if (ev_id == PRO_EV_TP_GESTURE_TAP || ev_id == PRO_EV_TP_GESTURE_DOUBLETAP) {
        uint32_t x = pro_touch_clamp_coord(ev_payload_ptr[1], PRO_TOUCH_LCD_W - 1u);
        uint32_t y = pro_touch_clamp_coord(ev_payload_ptr[2], PRO_TOUCH_LCD_H - 1u);
        pro_touch_ui_reset_drag(st);

        /* 1. Bottom BACK bar zone (bottom-left Fuji BACK hint or bottom-right corner) -> DISP/BACK (9) */
        if (y >= back_min_y && (x < MAIN_TAB_MAX_X || x >= 870u)) {
            pro_touch_rewrite_key_event(ev_id_ptr, ev_sub_ptr, PRO_EV_KEY_DISP_BACK);
            st->cmds_dispatched++;
            return 1u;
        }

        /* 2. Right Scroll Rail (x >= MAIN_SCROLL_MIN_X): Page Up / Page Down (multi-page only) */
        if (x >= MAIN_SCROLL_MIN_X && y >= MAIN_LIST_TOP_Y && y < MAIN_LIST_BOT_Y) {
            if (ctx->total_items == 0u || ctx->total_items > vis_rows) {
                uint32_t cmd = (y < MAIN_SCROLL_MID_Y) ? PRO_MCMD_PAGE_UP : PRO_MCMD_PAGE_DOWN;
                actions += pro_touch_ui_emit_cmd(st, cmd_sink, sink_user, cmd, menu_handle, 1u);
            }
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
            return actions;
        }

        /* 3. Left Tab Column (x < MAIN_TAB_MAX_X): step out of child submenu (is_child>=2), or switch top-level tab (is_child==0/1) */
        if (x < MAIN_TAB_MAX_X && !is_drive) {
            if (ctx->is_child >= 2u) {
                pro_touch_rewrite_key_event(ev_id_ptr, ev_sub_ptr, PRO_EV_KEY_DISP_BACK);
                st->cmds_dispatched++;
                return 1u;
            }
            if (y >= MAIN_LIST_TOP_Y && y < MAIN_LIST_BOT_Y) {
                uint32_t tapped_tab = (y - MAIN_LIST_TOP_Y) / MAIN_TAB_H;
                if (tapped_tab >= MAIN_TAB_COUNT) tapped_tab = MAIN_TAB_COUNT - 1u;
                uint32_t is_movie = 0u;
#if defined(__arm__)
                if (menu_handle == 97u) {
                    const uint32_t tbl_addr = *(const volatile uint32_t *)PRO_MENU_CTX_PTR_ADDR;
                    if (pro_touch_valid_tbl_addr(tbl_addr) &&
                        *(const volatile uint32_t *)(tbl_addr + 0x10u) == 0x0151A2B0u) {
                        is_movie = 1u;
                    }
                }
#endif
                uint32_t cur_tab = pro_touch_tab_from_handle(menu_handle, st->active_tab, is_movie);
                int32_t diff = (int32_t)tapped_tab - (int32_t)cur_tab;
                if (diff != 0) {
                    uint32_t cmd = (diff > 0) ? 6u : 7u; /* Verified 0x01F3C510: 6=NEXT_TAB, 7=PREV_TAB */
                    int32_t steps = pro_iabs32(diff);
                    if (steps > 6) steps = 6;
                    for (int32_t s = 0; s < steps; ++s) {
                        actions += pro_touch_ui_emit_cmd(st, cmd_sink, sink_user, cmd, menu_handle, 1u);
                    }
                    st->active_tab = (uint8_t)tapped_tab;
                }
            }
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
            return actions;
        }

        /* 4. Main / Submenu / Drive item row hit-test */
        if (y >= row_y0 && y < row_y0 + vis_rows * row_h) {
            uint32_t tapped_row = (y - row_y0) / row_h;
            if (tapped_row >= vis_rows) tapped_row = vis_rows - 1u;

            /* Stock GFX100S 2.13 @ 0x01F3BE04..0x01F3BE1C computes cur_page=(ipp+0x01B07E88)/ipp
             * and 0x01F3BBB8 paginates in fixed vis_rows blocks (0..7, 8..15, ...). Honor an explicit
             * ctx->page_top only when distinct from cur_idx and within the active window (so live
             * 0x01B07E88==cur_idx never breaks 2nd-tap!). */
            uint32_t page_top = (ctx->cur_idx / vis_rows) * vis_rows;
            if (ctx->page_top != ctx->cur_idx &&
                ctx->page_top < ctx->cur_idx &&
                (ctx->cur_idx - ctx->page_top) < vis_rows) {
                page_top = ctx->page_top;
            }
            if (ctx->total_items > 0u) {
                if (ctx->total_items <= page_top || tapped_row >= (ctx->total_items - page_top)) {
                    pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
                    return 0u;
                }
            }
            uint32_t cur_row = ctx->cur_idx - page_top;

            int32_t delta = (int32_t)tapped_row - (int32_t)cur_row;
            if (delta != 0) {
                uint32_t cmd = (delta > 0) ? PRO_MCMD_DOWN : PRO_MCMD_UP;
                int32_t steps = pro_iabs32(delta);
                if (steps > (int32_t)vis_rows) steps = (int32_t)vis_rows;
                for (int32_t s = 0; s < steps; ++s) {
                    actions += pro_touch_ui_emit_cmd(st, cmd_sink, sink_user, cmd, menu_handle, 1u);
                }
                if (ev_id == PRO_EV_TP_GESTURE_DOUBLETAP) {
                    pro_touch_rewrite_key_event(ev_id_ptr, ev_sub_ptr, PRO_EV_KEY_EXE_OK);
                    st->cmds_dispatched++;
                    actions++;
                } else {
                    pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
                }
                return actions;
            }

            /* Tapped already-highlighted row -> native MENU/OK (ev_id = 1) */
            pro_touch_rewrite_key_event(ev_id_ptr, ev_sub_ptr, PRO_EV_KEY_EXE_OK);
            st->cmds_dispatched++;
            return 1u;
        }

        pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        return 0u;
    }

    if (ev_id == PRO_EV_TP_GESTURE_DRAG || ev_id == PRO_EV_TP_GESTURE_FLICK || ev_id == PRO_EV_TP_GESTURE_LONGFLICK) {
        if (!allow_drag_flick) {
            if (ev_id != PRO_EV_TP_GESTURE_DRAG) pro_touch_ui_reset_drag(st);
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
            return 0u;
        }
        /* Verified at 0x0124EB38 / 0x0124EAA0 / 0x0124FBF4 AND stock decoder 0x01F3D340..0x01F3D36C:
         * [1]=cur_x, [2]=cur_y, [3]=prev_x, [4]=prev_y (dx = [1]-[3], dy = [2]-[4]). */
        int32_t cur_x  = (int32_t)pro_touch_clamp_coord(ev_payload_ptr[1], PRO_TOUCH_LCD_W - 1u);
        int32_t cur_y  = (int32_t)pro_touch_clamp_coord(ev_payload_ptr[2], PRO_TOUCH_LCD_H - 1u);
        int32_t prev_x = (int32_t)pro_touch_clamp_coord(ev_payload_ptr[3], PRO_TOUCH_LCD_W - 1u);
        int32_t prev_y = (int32_t)pro_touch_clamp_coord(ev_payload_ptr[4], PRO_TOUCH_LCD_H - 1u);

        if (ev_id == PRO_EV_TP_GESTURE_DRAG) {
            if (!st->drag_active) {
                st->drag_active  = 1u;
                st->start_drag_x = prev_x;
                st->start_drag_y = prev_y;
                st->prev_drag_y  = prev_y;
                st->drag_accum_y = 0;
            }
            int32_t total_dx = cur_x - st->start_drag_x;
            int32_t total_dy = cur_y - st->start_drag_y;
            int32_t abs_dx   = pro_iabs32(total_dx);
            int32_t abs_dy   = pro_iabs32(total_dy);
            if (!st->swipe_emitted && total_dx >= TOUCH_SWIPE_BACK_PX && total_dx > (2 * abs_dy)) {
                st->swipe_emitted = 1u;
                pro_touch_rewrite_key_event(ev_id_ptr, ev_sub_ptr, PRO_EV_KEY_DISP_BACK);
                st->cmds_dispatched++;
                return 1u;
            }
            if ((ctx->total_items == 0u || ctx->total_items > 1u) &&
                (st->drag_emitted != 0u || (abs_dy >= TOUCH_DRAG_START_PX && abs_dy > abs_dx))) {
                if (st->drag_emitted == 0u && st->drag_accum_y == 0) {
                    st->drag_accum_y = total_dy;
                } else {
                    st->drag_accum_y += (cur_y - st->prev_drag_y);
                }
                st->prev_drag_y = cur_y;
                while (st->drag_accum_y <= -TOUCH_DRAG_STEP_PX && actions < 4u) {
                    st->drag_accum_y += TOUCH_DRAG_STEP_PX;
                    actions += pro_touch_ui_emit_cmd(st, cmd_sink, sink_user, PRO_MCMD_DOWN, menu_handle, 1u);
                    st->drag_emitted = 1u;
                }
                while (st->drag_accum_y >= TOUCH_DRAG_STEP_PX && actions < 4u) {
                    st->drag_accum_y -= TOUCH_DRAG_STEP_PX;
                    actions += pro_touch_ui_emit_cmd(st, cmd_sink, sink_user, PRO_MCMD_UP, menu_handle, 1u);
                    st->drag_emitted = 1u;
                }
            } else {
                st->prev_drag_y = cur_y;
            }
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
            return actions;
        }

        /* FLICK / LONGFLICK: use cumulative delta from PRESS when active, else stock cur - prev */
        int32_t total_dx = cur_x - (st->drag_active ? st->start_drag_x : prev_x);
        int32_t total_dy = cur_y - (st->drag_active ? st->start_drag_y : prev_y);
        int32_t abs_dx   = pro_iabs32(total_dx);
        int32_t abs_dy   = pro_iabs32(total_dy);
        if (!st->swipe_emitted && abs_dx >= TOUCH_SWIPE_BACK_PX && abs_dx > (2 * abs_dy)) {
            uint32_t key = (total_dx > 0) ? PRO_EV_KEY_DISP_BACK : PRO_EV_KEY_EXE_OK;
            pro_touch_ui_reset_drag(st);
            pro_touch_rewrite_key_event(ev_id_ptr, ev_sub_ptr, key);
            st->cmds_dispatched++;
            return 1u;
        }
        if (st->drag_emitted == 0u &&
            (ctx->total_items == 0u || ctx->total_items > vis_rows) &&
            abs_dy >= TOUCH_FLICK_MIN_PX && abs_dy > (2 * abs_dx)) {
            uint32_t cmd = (total_dy < 0) ? PRO_MCMD_PAGE_DOWN : PRO_MCMD_PAGE_UP;
            actions += pro_touch_ui_emit_cmd(st, cmd_sink, sink_user, cmd, menu_handle, 1u);
        }
        pro_touch_ui_reset_drag(st);
        pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        return actions;
    }

    pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
    return 0u;
}

#if defined(__arm__)
extern uint32_t gfx_pro_native_menus_get_touch_menu(void) __attribute__((weak));
extern uint32_t gfx_pro_native_menus_get_display_profile(void) __attribute__((weak));
extern uint32_t gfx_pro_native_menus_get_lcd_refresh(void) __attribute__((weak));

static ProDisplayColorState g_pro_color_live;
static uint32_t g_pro_color_last_src_sz;
static uint8_t  g_pro_color_lock;

static ProLcd60HzState g_pro_lcd60_live;
static uint8_t  g_pro_lcd60_lock;
#endif

uint32_t pro_color_profile_apply(uint32_t profile_id) {
    if (profile_id >= (uint32_t)PRO_COLOR_PROF_COUNT) return 0u;
#if defined(__arm__)
    /* Non-blocking SMP trylock so concurrent LCDC1/TSK_UI calls never race */
    if (__atomic_test_and_set(&g_pro_color_lock, __ATOMIC_ACQUIRE)) {
        return 0u;
    }

    /* Fast O(1) skip when STOCK is active & nothing was ever modified */
    if (profile_id == (uint32_t)PRO_COLOR_PROF_STOCK_FUJI && g_pro_color_live.saved_valid == 0u) {
        __atomic_clear(&g_pro_color_lock, __ATOMIC_RELEASE);
        return 1u;
    }

    uint8_t *const lcdc1_ctx = (uint8_t *)PRO_LCDC1_CTX_ADDR;
    /* Verify LCDC1 driver ctx (0x01CB15DC) is initialized and belongs to LCDC1 (id==1), never HDMI LCDC0 */
    if (lcdc1_ctx[0x40u] == 0u || lcdc1_ctx[0x00u] != 1u) {
        __atomic_clear(&g_pro_color_lock, __ATOMIC_RELEASE);
        return 0u;
    }

    volatile uint32_t *const lcdc1_mmio = (volatile uint32_t *)PRO_LCDC1_MMIO_BASE;
    const uint32_t cur_src_sz = lcdc1_mmio[PRO_LCDC1_SRC_SIZE_OFF >> 2] & 0x0FFF0FFFu;
    if (cur_src_sz != 0u) {
        if (g_pro_color_last_src_sz != 0u && cur_src_sz != g_pro_color_last_src_sz) {
            /* Rear LCD (1024x768) <-> EVF (1280x960) switch: never clobber new panel's factory LUT/CCM! */
            pro_color_notify_panel_switch(&g_pro_color_live);
        }
        g_pro_color_last_src_sz = cur_src_sz;
    }

    if (profile_id == (uint32_t)PRO_COLOR_PROF_STOCK_FUJI && g_pro_color_live.saved_valid == 0u) {
        __atomic_clear(&g_pro_color_lock, __ATOMIC_RELEASE);
        return 1u;
    }
    if (g_pro_color_live.saved_valid != 0u && g_pro_color_live.active_profile == (uint8_t)profile_id) {
        __atomic_clear(&g_pro_color_lock, __ATOMIC_RELEASE);
        return 1u;
    }

    uint32_t ok = pro_color_apply_profile(&g_pro_color_live, lcdc1_mmio, lcdc1_ctx, profile_id);
    __atomic_clear(&g_pro_color_lock, __ATOMIC_RELEASE);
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

uint32_t pro_lcd60_sync_live(uint32_t mode, uint32_t pal_25p_50p_active) {
    if (mode > (uint32_t)PRO_LCD_HZ_59_94) return 0u;
#if defined(__arm__)
    if (__atomic_test_and_set(&g_pro_lcd60_lock, __ATOMIC_ACQUIRE)) {
        return 0u;
    }

    const uint8_t pal = (pal_25p_50p_active != 0u) ? 1u : 0u;
    if (mode == (uint32_t)PRO_LCD_HZ_STOCK && g_pro_lcd60_live.saved_valid == 0u) {
        __atomic_clear(&g_pro_lcd60_lock, __ATOMIC_RELEASE);
        return 1u;
    }
    if (g_pro_lcd60_live.saved_valid != 0u &&
        g_pro_lcd60_live.requested_mode == (uint8_t)mode &&
        g_pro_lcd60_live.pal_bypass_active == pal) {
        __atomic_clear(&g_pro_lcd60_lock, __ATOMIC_RELEASE);
        return 1u;
    }

    uint8_t *const eeprom_mirror = *(uint8_t *const volatile *)PRO_EEPROM_MIRROR_PTR_ADDR;
    const uintptr_t addr = (uintptr_t)eeprom_mirror;
    if (addr < 0x00040000u || addr >= 0x40000000u) {
        __atomic_clear(&g_pro_lcd60_lock, __ATOMIC_RELEASE);
        return 0u;
    }

    /* Intentionally pass NULL reload_cb: verified 0x012642A4 loads static ROM HDMI table 0x016D4DC8,
     * NOT the EEPROM mirror (real mirror period reader is 0x01270458/0x012708BC). */
    uint32_t ok = pro_lcd60_apply(
        &g_pro_lcd60_live,
        eeprom_mirror,
        PRO_EEPROM_MIRROR_SIZE,
        mode,
        pal,
        (ProLcdReloadFn)0
    );
    __atomic_clear(&g_pro_lcd60_lock, __ATOMIC_RELEASE);
    return ok;
#else
    (void)pal_25p_50p_active;
    return 1u;
#endif
}

void gfx_pro_lcd60_sync(uint32_t pal_25p_50p_active) {
#if defined(__arm__)
    uint32_t mode = 0u;
    if (gfx_pro_native_menus_get_lcd_refresh != (uint32_t (*)(void))0) {
        mode = gfx_pro_native_menus_get_lcd_refresh();
    }
    if (mode <= (uint32_t)PRO_LCD_HZ_59_94) {
        (void)pro_lcd60_sync_live(mode, pal_25p_50p_active);
    }
#else
    (void)pal_25p_50p_active;
#endif
}

#if defined(__arm__)

static uint32_t pro_touch_valid_tbl_addr(uint32_t tbl_addr) {
    /* Allow both Pro child submenus (mod SDRAM 0x00860000..0x0089EFFF) and stock RAM tables (0x01000000..0x03FFFFFF) */
    if ((tbl_addr & 3u) != 0u) return 0u;
    return ((tbl_addr >= 0x00860000u && tbl_addr < 0x0089F000u) ||
            (tbl_addr >= 0x01000000u && tbl_addr < 0x04000000u)) ? 1u : 0u;
}

static uint32_t pro_touch_live_ui_menu_cmd_sink(
    uint32_t cmd_id,
    uint32_t a1,
    uint32_t a2,
    uint32_t a3,
    void *user
) {
    (void)user;
    /* Guard against stock 0x01F35148 NULL-dereferencing *(0x01B07E7C) if menu closed mid-loop */
    if (*(const volatile uint8_t *)PRO_MENU_OPEN_BYTE_ADDR == 0u ||
        !pro_touch_valid_tbl_addr(*(const volatile uint32_t *)PRO_MENU_CTX_PTR_ADDR)) {
        return 0u;
    }
    typedef uint32_t (*ui_menu_cmd_fn)(uint32_t, uint32_t, uint32_t, uint32_t);
    return ((ui_menu_cmd_fn)PRO_UI_MENU_CMD_FN_ADDR)(cmd_id, a1, a2, a3);
}
#endif

void gfx_pro_hook_touch_ui_recv(
    uint32_t *ev_id_ptr,
    uint32_t *ev_sub_ptr,
    uint32_t *ev_payload_ptr
) {
    if (!ev_id_ptr || !ev_sub_ptr || !ev_payload_ptr) return;

#if defined(__arm__)
    uint32_t ev_id = *ev_id_ptr;
    if (ev_id < PRO_EV_TP_GESTURE_UNTOUCH || ev_id > PRO_EV_TP_GESTURE_PINCH_END) {
        if (ev_id == PRO_EV_KEY_EXE_OK || ev_id == PRO_EV_KEY_DISP_BACK ||
            (ev_id >= PRO_EV_KEY_8DIR_U && ev_id <= PRO_EV_KEY_8DIR_PUSH)) {
            pro_touch_ui_reset_drag(&g_pro_touch_ui_live);
        }
        return;
    }

    const uint8_t open_flag  = *(const volatile uint8_t *)PRO_MENU_OPEN_BYTE_ADDR;
    const uint32_t tbl_addr  = *(const volatile uint32_t *)PRO_MENU_CTX_PTR_ADDR;
    const uint32_t ui_mode   = *(const volatile uint8_t *)0x01CBFC98u;
    const uint32_t scr_no    = *(const volatile uint16_t *)0x01CC6424u;
    const uint32_t in_menu_scr = pro_touch_is_settings_or_menu_scr(ui_mode, scr_no);
    const uint32_t valid_tbl = pro_touch_valid_tbl_addr(tbl_addr);
    const uint32_t is_qmenu  = (scr_no == 0x0456u ||
                                (open_flag != 0u && valid_tbl && *(const volatile uint8_t *)(tbl_addr + 2u) == 2u))
                               ? 1u : 0u;

    /* Never let Rear LCD taps pass through to Live View Touch-AF while ANY full-screen
     * menu or Settings screen is active (even if touch_mode == 0 or open_flag lags 0
     * during ui_mode==5 SETUP transitions!). Leave stock Q-Menu touch untouched. */
    uint32_t touch_mode = 0u;
    if (gfx_pro_native_menus_get_touch_menu != (uint32_t (*)(void))0) {
        touch_mode = gfx_pro_native_menus_get_touch_menu();
    }
    if (touch_mode == 0u) {
        if (!is_qmenu && (in_menu_scr || (open_flag != 0u && valid_tbl))) {
            pro_touch_ui_reset_drag(&g_pro_touch_ui_live);
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        }
        return;
    }

    if (open_flag == 0u || !valid_tbl) {
        pro_touch_ui_reset_drag(&g_pro_touch_ui_live);
        /* Swallow taps during Settings/menu transitions (ui_mode==5 / scr=0x04xx / 0x0112)
         * AND stale post-close events when stock TOUCH SCREEN SETTING is OFF. */
        if (in_menu_scr ||
            (*(const volatile uint8_t *)PRO_TP_ENABLE_BYTE_ADDR == 0u &&
             ev_id != PRO_EV_TP_GESTURE_UNTOUCH)) {
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        }
        return;
    }

    /* When EVF eye-sensor switches LCDC1 output to EVF (1280x960), suppress Rear LCD menu taps */
    const uint32_t src_sz = *(const volatile uint32_t *)(PRO_LCDC1_MMIO_BASE + PRO_LCDC1_SRC_SIZE_OFF);
    if ((src_sz & 0xFFFu) == 1280u && ((src_sz >> 16) & 0xFFFu) == 960u) {
        pro_touch_ui_reset_drag(&g_pro_touch_ui_live);
        if (!is_qmenu) {
            pro_touch_swallow_event(ev_id_ptr, ev_sub_ptr, ev_payload_ptr);
        }
        return;
    }

    /* Query live stock menu descriptor via 0x010223E4 (supports both root and child submenus!) */
    uint32_t info_words[11];
    for (uint32_t i = 0u; i < 11u; ++i) info_words[i] = 0u;
    const uint8_t *info_buf = (const uint8_t *)(const void *)info_words;
    typedef uint32_t (*menu_get_info_fn)(void *);
    uint32_t ok = ((menu_get_info_fn)PRO_MENU_GET_INFO_FN_ADDR)(info_words);

    uint32_t ipp = *(const volatile uint32_t *)(tbl_addr + 8u);
    uint32_t items_per_page = (ipp >= 1u && ipp <= 12u) ? ipp : 8u;

    /* Prefer info_buf+0x20 when valid; else fallback to verified total_items @ 0x01B07E7C+0x10 (0x010224e0) */
    uint32_t total_items = ok ? (*(const uint32_t *)(const void *)(info_buf + 0x20u)) : 0u;
    if (total_items == 0u || total_items > 256u) {
        uint32_t raw_tot = *(const volatile uint32_t *)(PRO_MENU_CTX_PTR_ADDR + 0x10u);
        total_items = (raw_tot <= 256u) ? raw_tot : 0u;
    }

    ProTouchLiveMenuCtx ctx;
    ctx.touch_mode     = touch_mode;
    ctx.menu_open      = 1u;
    ctx.is_child       = ok ? (uint32_t)info_buf[0] : 0u;
    ctx.menu_handle    = ok ? (uint32_t)(*(const uint16_t *)(const void *)(info_buf + 2u))
                            : (uint32_t)(*(const volatile uint16_t *)tbl_addr);
    ctx.menu_type      = ok ? (uint32_t)info_buf[4]
                            : (uint32_t)(*(const volatile uint8_t *)(tbl_addr + 2u));
    ctx.cur_idx        = ok ? (*(const uint32_t *)(const void *)(info_buf + 0x18u))
                            : (*(const volatile uint32_t *)(PRO_MENU_CTX_PTR_ADDR + 0x08u));
    ctx.items_per_page = items_per_page;
    ctx.page_top       = (ctx.cur_idx / items_per_page) * items_per_page;
    ctx.total_items    = total_items;

    (void)gfx_pro_touch_ui_dispatch_event(
        &g_pro_touch_ui_live,
        ev_id_ptr,
        ev_sub_ptr,
        ev_payload_ptr,
        &ctx,
        pro_touch_live_ui_menu_cmd_sink,
        (void *)0
    );
#else
    (void)ev_id_ptr;
    (void)ev_sub_ptr;
    (void)ev_payload_ptr;
#endif
}

uint32_t gfx_pro_hook_tp_gate(void) {
#if defined(__arm__)
    /* Fast path: stock TOUCH SCREEN SETTING is already ON -> leave TSK_TOUCHPANEL untouched. */
    if (*(const volatile uint8_t *)PRO_TP_ENABLE_BYTE_ADDR != 0u) {
        g_pro_tp_gate_forced = 0u;
        return 1u;
    }

    uint32_t touch_mode = 0u;
    if (gfx_pro_native_menus_get_touch_menu != (uint32_t (*)(void))0) {
        touch_mode = gfx_pro_native_menus_get_touch_menu();
    }
    const uint8_t open_flag = *(const volatile uint8_t *)PRO_MENU_OPEN_BYTE_ADDR;
    const uint32_t tbl_addr = *(const volatile uint32_t *)PRO_MENU_CTX_PTR_ADDR;
    const uint32_t src_sz   = *(const volatile uint32_t *)(PRO_LCDC1_MMIO_BASE + PRO_LCDC1_SRC_SIZE_OFF);
    const uint32_t is_evf   = ((src_sz & 0xFFFu) == 1280u && ((src_sz >> 16) & 0xFFFu) == 960u) ? 1u : 0u;

    if (touch_mode != 0u && open_flag != 0u && is_evf == 0u &&
        pro_touch_valid_tbl_addr(tbl_addr) &&
        *(const volatile uint8_t *)(tbl_addr + 2u) != 2u) { /* skip horizontal Q-Menu */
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
        "movw r12, #0x856c\n\t"
        "movt r12, #0x021f\n\t"
        "blx  r12\n\t"
        "cmp  r0, #0\n\t"
        "bne  1f\n\t"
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

/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro v0.1 — Open-Standard Cinema Log Curve Engine & SD /LOG/ Loader
 *
 * Strictly freestanding ARMv7 Cortex-A7 VFPv4-D16:
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31 / Q8..Q15
 *   - ZERO libm / libc / *UND*, ZERO third-party trademarks in .rodata
 *   - ZERO 64-bit EABI division, ZERO dynamic allocation, ZERO flash/BKUP writes
 */

#include "pro_cinema_log_luts.h"

/* ============================================================================
 * 1. Self-Contained IEEE-754 Single-Precision log2f / log10f / lnf / sqrtf
 *    Accuracy: log2f max abs error < 1e-6 across [1e-6, 1e4], zero libm calls.
 * ========================================================================== */

static inline uint32_t f32_to_bits(float x) {
    union { float f; uint32_t u; } v;
    v.f = x;
    return v.u;
}

static inline float bits_to_f32(uint32_t u) {
    union { uint32_t u; float f; } v;
    v.u = u;
    return v.f;
}

static inline int f32_is_finite(float x) {
    return ((f32_to_bits(x) & 0x7F800000u) != 0x7F800000u);
}

static inline uint16_t load_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline float load_le_f32(const uint8_t *p) {
    return bits_to_f32(load_le32(p));
}

float pro_log_fast_log2f(float x) {
    if (x <= 1.0e-12f) {
        return -39.8631371f;
    }
    uint32_t bits = f32_to_bits(x);
    int32_t exp = (int32_t)((bits >> 23) & 0xFFu) - 127;
    /* Normalize mantissa m into [1.0, 2.0) */
    float m = bits_to_f32((bits & 0x007FFFFFu) | 0x3F800000u);
    /* Range-reduce m into [sqrt(0.5), sqrt(2.0)] for tighter polynomial error */
    if (m > 1.41421356f) {
        m *= 0.5f;
        exp += 1;
    }
    /* t = (m - 1) / (m + 1) in [-0.17157, +0.17157]
     * ln(m) = 2 * t * (1 + t^2/3 + t^4/5 + t^6/7 + t^8/9) */
    float t  = (m - 1.0f) / (m + 1.0f);
    float t2 = t * t;
    float p  = 0.11111111f;
    p = p * t2 + 0.14285714f;
    p = p * t2 + 0.20000000f;
    p = p * t2 + 0.33333333f;
    p = p * t2 + 1.0f;
    float ln_m = 2.0f * t * p;
    return (float)exp + ln_m * 1.4426950408889634f; /* 1 / ln(2) */
}

static inline float fast_log10f(float x) {
    return pro_log_fast_log2f(x) * 0.3010299956639812f; /* log10(2) */
}

static inline float fast_lnf(float x) {
    return pro_log_fast_log2f(x) * 0.6931471805599453f; /* ln(2) */
}

static inline float fast_sqrtf(float x) {
    if (x <= 0.0f) return 0.0f;
#if defined(__arm__) && defined(__VFP_FP__) && !defined(__SOFTFP__)
    float r;
    __asm__ volatile("vsqrt.f32 %0, %1" : "=t"(r) : "t"(x));
    return r;
#else
    /* Fast IEEE-754 seed + 3 Newton-Raphson iterations (<1e-7 rel error, zero libm) */
    float y = bits_to_f32(0x1FBD1DF5u + (f32_to_bits(x) >> 1));
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    return y;
#endif
}

static inline float clamp01(float x) {
    if (!f32_is_finite(x) || x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    return x;
}

static inline int32_t round_clamp_i32(float x, int32_t lo, int32_t hi) {
    int32_t v = (int32_t)(x + (x >= 0.0f ? 0.5f : -0.5f));
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

uint32_t pro_log_crc32(const uint8_t *data, uint32_t len) {
    if (!data && len > 0u) return 0u;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (uint32_t b = 0u; b < 8u; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

/* ============================================================================
 * 2. Open-Standard Built-In Log Specifications & D65 CCMs (Q10)
 *    All CCM row sums == 1024 exact (zero neutral white-point shift!).
 * ========================================================================== */

static const ProCinemaLogSpec k_log_specs[PRO_LOG_COUNT] = {
    /* 0: PRO_LOG_NONE */
    { "STOCK", 1u, 1u, 1u, 0u, 1.0f, 468u, 0u,
      { 1024, 0, 0,  0, 1024, 0,  0, 0, 1024 } },

    /* 1: ACEScct (Academy S-2016-001, AP1) — VUI (2, 2, 2) */
    { "ACEScct", 2u, 2u, 2u, 0u, 32.0f, 423u, 75u,
      { 994, 24, 6,  12, 996, 16,  4, 20, 1000 } },

    /* 2: ITU-R BT.2100 HLG (BT.2020) — VUI (9, 18, 9) */
    { "HLG BT.2020", 9u, 18u, 9u, 0u, 1.0f, 688u, 0u,
      { 1024, 0, 0,  0, 1024, 0,  0, 0, 1024 } },

    /* 3: OpenLog-14 (C1-smooth BT.2020 log) — VUI (9, 2, 9) */
    { "OpenLog-14", 9u, 2u, 9u, 0u, 16.0f, 405u, 113u,
      { 1024, 0, 0,  0, 1024, 0,  0, 0, 1024 } },

    /* 4: OpenLog-15 (C1-smooth wide-DR log) — VUI (2, 2, 2) */
    { "OpenLog-15", 2u, 2u, 2u, 0u, 32.0f, 353u, 29u,
      { 972, 46, 6,  24, 962, 38,  8, 16, 1000 } },

    /* 5: OpenLog-12 (Rec709-Knee, C1-smooth log) — VUI (1, 2, 1) */
    { "OpenLog-12 (Rec709-Knee)", 1u, 2u, 1u, 0u, 8.0f, 465u, 191u,
      { 1024, 0, 0,  0, 1024, 0,  0, 0, 1024 } },

    /* 6: Parametric CineLog (C1-smooth neutral) — VUI (9, 2, 9) */
    { "Parametric CineLog", 9u, 2u, 9u, 0u, 16.0f, 417u, 146u,
      { 1024, 0, 0,  0, 1024, 0,  0, 0, 1024 } },
};

const ProCinemaLogSpec *pro_log_get_spec(ProCinemaLogProfile profile) {
    if ((uint32_t)profile == 0u || (uint32_t)profile >= (uint32_t)PRO_LOG_COUNT) {
        return (const ProCinemaLogSpec *)0;
    }
    return &k_log_specs[(uint32_t)profile];
}

uint32_t pro_log_get_vui(ProCinemaLogProfile profile,
                         uint8_t *out_prim, uint8_t *out_xfer, uint8_t *out_mat) {
    const ProCinemaLogSpec *sp = pro_log_get_spec(profile);
    if (!sp) return 0u;
    if (out_prim) *out_prim = sp->vui_primaries;
    if (out_xfer) *out_xfer = sp->vui_transfer;
    if (out_mat)  *out_mat  = sp->vui_matrix;
    return 1u;
}

/* ============================================================================
 * 3. Built-In Open-Standard & Generic Parametric OETF Evaluation
 * ========================================================================== */

static float eval_parametric_oetf(float x, uint8_t log_base,
                                  float a, float b, float c, float d,
                                  float cut, float gain, float offset) {
    if (x < 0.0f) x = 0.0f;
    if (x >= cut) {
        float arg = a * x + b;
        float lg;
        if (log_base == (uint8_t)PRO_LOG_BASE_LOG2) {
            lg = pro_log_fast_log2f(arg);
        } else if (log_base == (uint8_t)PRO_LOG_BASE_LN) {
            lg = fast_lnf(arg);
        } else {
            lg = fast_log10f(arg);
        }
        return clamp01(c * lg + d);
    }
    return clamp01(gain * x + offset);
}

float pro_log_eval_oetf(ProCinemaLogProfile profile, float x) {
    if (x < 0.0f) x = 0.0f;

    switch (profile) {
        case PRO_LOG_ACESCCT: {
            /* Academy ACEScct S-2016-001:
             *   x > 0.0078125 : (log2(x) + 9.72) / 17.52
             *   x <= 0.0078125: 10.5402377416545 * x + 0.0729055341958355 */
            if (x > 0.0078125f) {
                return clamp01((pro_log_fast_log2f(x) + 9.72f) * (1.0f / 17.52f));
            }
            return clamp01(10.54023774f * x + 0.072905534f);
        }

        case PRO_LOG_HLG_BT2020: {
            /* ITU-R BT.2100 HLG OETF (scene-linear [0..1] -> [0..1]):
             *   x <= 1/12 : sqrt(3 * x)
             *   x >  1/12 : a * ln(12 * x - b) + c */
            if (x <= (1.0f / 12.0f)) {
                return clamp01(fast_sqrtf(3.0f * x));
            }
            return clamp01(0.17883277f * fast_lnf(12.0f * x - 0.28466892f) + 0.55991073f);
        }

        case PRO_LOG_OPENLOG_14:
            /* C1-continuous log10 curve (black=113, mid18=405) */
            return eval_parametric_oetf(x, PRO_LOG_BASE_LOG10,
                                        5.5f, 0.06f, 0.245f, 0.391f,
                                        0.01f, 5.088798f, 0.109983f);

        case PRO_LOG_OPENLOG_15:
            /* C1-continuous log2 curve (black=29, mid18=353, peak=32.0) */
            return eval_parametric_oetf(x, PRO_LOG_BASE_LOG2,
                                        16.0f, 0.25f, 0.088f, 0.200f,
                                        0.005f, 6.155499f, 0.028470f);

        case PRO_LOG_OPENLOG_12:
            /* C1-continuous display log (black=191, mid18=465, peak=8.0) */
            return eval_parametric_oetf(x, PRO_LOG_BASE_LOG10,
                                        8.0f, 0.125f, 0.255f, 0.405f,
                                        0.01f, 4.321760f, 0.186280f);

        case PRO_LOG_PARAMETRIC:
            /* Default clean C1-continuous parametric curve (black=146, mid18=417) */
            return eval_parametric_oetf(x, PRO_LOG_BASE_LOG10,
                                        6.0f, 0.08f, 0.240f, 0.392f,
                                        0.01f, 4.467029f, 0.142400f);

        default:
            return clamp01(x);
    }
}

uint16_t pro_log_eval_10b(ProCinemaLogProfile profile, float x_linear) {
    float v = pro_log_eval_oetf(profile, x_linear) * 1023.0f;
    return (uint16_t)round_clamp_i32(v, 0, 1023);
}

/* ============================================================================
 * 4. Hardware LUT Builders (1D 10-bit, 16^3 12-bit 3D LUT, RECC/LV Tone Stage)
 * ========================================================================== */

static void cinema_log_dcache_clean(const void *ptr, uint32_t len) {
#if defined(__arm__) && !defined(PRO_CINEMA_LOG_HOST_TEST)
    if (!ptr || len == 0u) return;
    uint32_t cur = ((uint32_t)(uintptr_t)ptr) & ~63u;
    uint32_t end = (uint32_t)(uintptr_t)ptr + len;
    __asm__ volatile("dmb sy" ::: "memory");
    while (cur < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(cur) : "memory");
        if (cur > 0xFFFFFFBFu) break;
        cur += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)ptr;
    (void)len;
#endif
}

uint32_t pro_log_build_lut1d_10b(ProCinemaLogProfile profile,
                                 uint16_t out_10b[PRO_LOG_1DLUT_LEN]) {
    const ProCinemaLogSpec *sp = pro_log_get_spec(profile);
    if (!sp || !out_10b) return 0u;

    float scale = sp->linear_max * (1.0f / 1023.0f);
    uint16_t prev = 0u;
    for (uint32_t i = 0u; i < PRO_LOG_1DLUT_LEN; i++) {
        uint16_t c = pro_log_eval_10b(profile, (float)i * scale);
        if (c < prev) c = prev;
        out_10b[i] = c;
        prev = c;
    }
    return 1u;
}

/* When the color matrix is identity all three axes use the same transfer.
 * Emit the 16 red-fastest rows in each plane in XP4 upload order. Keep the
 * halfword stores valid for every alignment supported by the public API. */
static void expand_transfer_axis(const uint16_t axis[PRO_LOG_GRID_DIM], uint16_t *dst) {
    for (unsigned b = 0; b < PRO_LOG_GRID_DIM; ++b) {
        for (unsigned g = 0; g < PRO_LOG_GRID_DIM; ++g) {
            uint16_t blue = axis[b], green = axis[g];
            for (unsigned r = 0; r < PRO_LOG_GRID_DIM; ++r) {
                *dst++ = axis[r];
                *dst++ = green;
                *dst++ = blue;
                *dst++ = 0;
            }
        }
    }
}

uint32_t pro_log_build_hw_3dlut_12b(ProCinemaLogProfile profile,
                                    uint16_t *out_lut_4096x4,
                                    uint32_t clean_dcache) {
    const ProCinemaLogSpec *sp = pro_log_get_spec(profile);
    if (!sp || !out_lut_4096x4) return 0u;

    const int16_t *m = sp->ccm_q10;
    float step = sp->linear_max * (1.0f / 15.0f);
    if (m[0] == 1024 && m[4] == 1024 && m[8] == 1024 &&
        !(m[1] | m[2] | m[3] | m[5] | m[6] | m[7])) {
        uint16_t axis[PRO_LOG_GRID_DIM];
        for (unsigned i = 0; i < PRO_LOG_GRID_DIM; ++i) {
            float y = pro_log_eval_oetf(profile, (float)i * step);
            axis[i] = (uint16_t)round_clamp_i32(y * 4095.0f, 0, 4095);
        }
        expand_transfer_axis(axis, out_lut_4096x4);
        if (clean_dcache) cinema_log_dcache_clean(out_lut_4096x4, PRO_LOG_3DLUT_BYTES);
        return 1u;
    }
    float c00 = (float)m[0] * (1.0f / 1024.0f);
    float c01 = (float)m[1] * (1.0f / 1024.0f);
    float c02 = (float)m[2] * (1.0f / 1024.0f);
    float c10 = (float)m[3] * (1.0f / 1024.0f);
    float c11 = (float)m[4] * (1.0f / 1024.0f);
    float c12 = (float)m[5] * (1.0f / 1024.0f);
    float c20 = (float)m[6] * (1.0f / 1024.0f);
    float c21 = (float)m[7] * (1.0f / 1024.0f);
    float c22 = (float)m[8] * (1.0f / 1024.0f);

    /* XP4 16^3 LUT layout verified @ 0x017F1C8C: [b][g][r][4] = u16(R,G,B,0) */
    for (uint32_t ri = 0u; ri < PRO_LOG_GRID_DIM; ri++) {
        float rl = (float)ri * step;
        for (uint32_t gi = 0u; gi < PRO_LOG_GRID_DIM; gi++) {
            float gl = (float)gi * step;
            for (uint32_t bi = 0u; bi < PRO_LOG_GRID_DIM; bi++) {
                float bl = (float)bi * step;
                float tr = c00 * rl + c01 * gl + c02 * bl;
                float tg = c10 * rl + c11 * gl + c12 * bl;
                float tb = c20 * rl + c21 * gl + c22 * bl;
                uint16_t ro = (uint16_t)round_clamp_i32(pro_log_eval_oetf(profile, tr) * 4095.0f, 0, 4095);
                uint16_t go = (uint16_t)round_clamp_i32(pro_log_eval_oetf(profile, tg) * 4095.0f, 0, 4095);
                uint16_t bo = (uint16_t)round_clamp_i32(pro_log_eval_oetf(profile, tb) * 4095.0f, 0, 4095);
                /* XP4 increments red first, then green, then blue. */
                uint32_t idx = 4u * (ri + 16u * (gi + 16u * bi));
                out_lut_4096x4[idx + 0u] = ro;
                out_lut_4096x4[idx + 1u] = go;
                out_lut_4096x4[idx + 2u] = bo;
                out_lut_4096x4[idx + 3u] = 0u;
            }
        }
    }

    if (clean_dcache) {
        cinema_log_dcache_clean(out_lut_4096x4, PRO_LOG_3DLUT_BYTES);
    }
    return 1u;
}

uint32_t pro_log_pack_isp_tone_stage(ProCinemaLogProfile profile,
                                     ProIspToneStage16 *out_stage) {
    const ProCinemaLogSpec *sp = pro_log_get_spec(profile);
    if (!sp || !out_stage) return 0u;

    const int16_t *m = sp->ccm_q10;
    out_stage->ccm_packed[0] = ((uint32_t)(uint16_t)m[0]) | ((uint32_t)(uint16_t)m[1] << 16);
    out_stage->ccm_packed[1] = ((uint32_t)(uint16_t)m[2]) | ((uint32_t)(uint16_t)m[3] << 16);
    out_stage->ccm_packed[2] = ((uint32_t)(uint16_t)m[4]) | ((uint32_t)(uint16_t)m[5] << 16);
    out_stage->ccm_packed[3] = ((uint32_t)(uint16_t)m[6]) | ((uint32_t)(uint16_t)m[7] << 16);
    out_stage->ccm_packed[4] = ((uint32_t)(uint16_t)m[8]);
    out_stage->ccm_packed[5] = 0u;

    out_stage->widths[0] = 0x04040404u;
    out_stage->widths[1] = 0x04040404u;

    float step = sp->linear_max * (1.0f / 15.0f);
    uint32_t prev = 0u;
    for (uint32_t i = 0u; i < PRO_LOG_TONE_KNOTS; i++) {
        uint32_t y12 = (uint32_t)round_clamp_i32(pro_log_eval_oetf(profile, (float)i * step) * 4095.0f, 0, 4095);
        if (y12 < prev) y12 = prev;
        out_stage->curve_r[i] = y12;
        out_stage->curve_g[i] = y12;
        out_stage->curve_b[i] = y12;
        prev = y12;
    }
    return 1u;
}

static uint32_t write_vui_mirror_triplet(uint8_t prim, uint8_t xfer, uint8_t mat,
                                         uint8_t *ee_vui_18b, uint32_t ee_vui_len) {
    if (!ee_vui_18b || ee_vui_len < 18u) return 0u;
    for (uint32_t i = 0u; i < 6u; i++) {
        ee_vui_18b[i * 3u + 0u] = prim;
        ee_vui_18b[i * 3u + 1u] = xfer;
        ee_vui_18b[i * 3u + 2u] = mat;
    }
    cinema_log_dcache_clean(ee_vui_18b, 18u);
    return 1u;
}

uint32_t pro_log_write_vui_eeprom_mirror(ProCinemaLogProfile profile,
                                         uint8_t *ee_vui_18b,
                                         uint32_t ee_vui_len) {
    const ProCinemaLogSpec *sp = pro_log_get_spec(profile);
    if (!sp) return 0u;
    return write_vui_mirror_triplet(sp->vui_primaries, sp->vui_transfer, sp->vui_matrix,
                                    ee_vui_18b, ee_vui_len);
}

/* ============================================================================
 * 5. User-Loaded SD `/LOG/<name>.flog` v1 Profile Parser & 3D LUT Builder
 * ========================================================================== */

static void copy_sd_name(char dst[PRO_LOG_SD_NAME_MAX], const char *src, uint32_t src_max) {
    uint32_t i = 0u;
    while (i + 1u < PRO_LOG_SD_NAME_MAX && i < src_max && src[i] != '\0') {
        char ch = src[i];
        dst[i] = (ch >= 0x20 && ch <= 0x7E) ? ch : '?';
        i++;
    }
    dst[i] = '\0';
}

uint32_t pro_log_parse_sd_profile(const uint8_t *buf, uint32_t len,
                                  ProSdLogProfile *out) {
    if (!buf || !out || len < PRO_LOG_SD_HDR_BYTES) return 0u;
    out->valid = 0u;

    /* 1. Header fields & CRC32 check (bytes 0x00..0x1B) */
    uint32_t magic   = load_le32(buf + 0x00u);
    uint8_t  version = buf[0x04u];
    uint8_t  kind    = buf[0x05u];
    uint8_t  prim    = buf[0x06u];
    uint8_t  xfer    = buf[0x07u];
    uint8_t  mat     = buf[0x08u];
    uint8_t  flags   = buf[0x09u];
    uint32_t plen    = load_le32(buf + 0x0Cu);
    uint32_t pcrc    = load_le32(buf + 0x10u);
    float    lin_max = load_le_f32(buf + 0x14u);
    uint16_t mid_g   = load_le16(buf + 0x18u);
    uint16_t blk_c   = load_le16(buf + 0x1Au);
    uint32_t hcrc    = load_le32(buf + 0x1Cu);

    if (magic != PRO_LOG_SD_MAGIC || version != PRO_LOG_SD_VERSION) return 0u;
    if (pro_log_crc32(buf, 0x1Cu) != hcrc) return 0u;
    if (!f32_is_finite(lin_max) || lin_max < 0.125f || lin_max > 256.0f) return 0u;
    if (mid_g > 1023u || blk_c > 1023u) return 0u;

    /* 2. Kind & payload length / CRC32 verification */
    uint32_t expect_plen = (kind == (uint8_t)PRO_LOG_SD_KIND_PARAM)
        ? PRO_LOG_SD_PARAM_BYTES
        : ((kind == (uint8_t)PRO_LOG_SD_KIND_LUT1D_10B ||
            kind == (uint8_t)PRO_LOG_SD_KIND_LUT1D_12B)
           ? PRO_LOG_SD_LUT1D_BYTES : 0u);
    if (expect_plen == 0u || plen != expect_plen) return 0u;
    if (len < PRO_LOG_SD_HDR_BYTES + plen) return 0u;

    const uint8_t *payload = buf + PRO_LOG_SD_HDR_BYTES;
    if (pro_log_crc32(payload, plen) != pcrc) return 0u;

    out->kind           = kind;
    out->vui_primaries  = prim;
    out->vui_transfer   = xfer;
    out->vui_matrix     = mat;
    out->log_base       = 0u;
    out->mid_grey_10b   = mid_g;
    out->black_code_10b = blk_c;
    out->pad0           = 0u;
    out->linear_max     = lin_max;

    if (kind == (uint8_t)PRO_LOG_SD_KIND_PARAM) {
        float a      = load_le_f32(payload + 0x00u);
        float b      = load_le_f32(payload + 0x04u);
        float c      = load_le_f32(payload + 0x08u);
        float d      = load_le_f32(payload + 0x0Cu);
        float cut    = load_le_f32(payload + 0x10u);
        float gain   = load_le_f32(payload + 0x14u);
        float offset = load_le_f32(payload + 0x18u);
        uint32_t base = load_le32(payload + 0x34u);

        if (!f32_is_finite(a) || !f32_is_finite(b) || !f32_is_finite(c) ||
            !f32_is_finite(d) || !f32_is_finite(cut) || !f32_is_finite(gain) ||
            !f32_is_finite(offset)) {
            return 0u;
        }
        if (base > (uint32_t)PRO_LOG_BASE_LN) return 0u;

        out->a        = a;
        out->b        = b;
        out->c        = c;
        out->d        = d;
        out->cut      = cut;
        out->gain     = gain;
        out->offset   = offset;
        out->log_base = (uint8_t)base;
        copy_sd_name(out->name, (const char *)(payload + 0x1Cu), PRO_LOG_SD_NAME_MAX);

        float scale = lin_max * (1.0f / 1023.0f);
        uint16_t prev = 0u;
        for (uint32_t i = 0u; i < PRO_LOG_1DLUT_LEN; i++) {
            float y = eval_parametric_oetf((float)i * scale, out->log_base,
                                           a, b, c, d, cut, gain, offset);
            uint16_t q = (uint16_t)round_clamp_i32(y * 1023.0f, 0, 1023);
            if ((flags & PRO_LOG_SD_FLAG_MONOTONIC) && q < prev) q = prev;
            out->lut1d_10b[i] = q;
            prev = q;
        }
    } else {
        out->a = 0.0f; out->b = 0.0f; out->c = 0.0f; out->d = 0.0f;
        out->cut = 0.0f; out->gain = 0.0f; out->offset = 0.0f;
        copy_sd_name(out->name, "SD User Log", 11u);

        uint16_t prev = 0u;
        uint32_t is_12b = (kind == (uint8_t)PRO_LOG_SD_KIND_LUT1D_12B) ? 1u : 0u;
        for (uint32_t i = 0u; i < PRO_LOG_1DLUT_LEN; i++) {
            uint16_t raw = load_le16(payload + i * 2u);
            uint16_t q;
            if (is_12b) {
                if (raw > 4095u) return 0u;
                q = (uint16_t)(((uint32_t)raw * 1023u + 2047u) / 4095u);
                if (q > 1023u) q = 1023u;
            } else {
                if (raw > 1023u) return 0u;
                q = raw;
            }
            if ((flags & PRO_LOG_SD_FLAG_MONOTONIC) && q < prev) q = prev;
            out->lut1d_10b[i] = q;
            prev = q;
        }
    }

    out->valid = 1u;
    return 1u;
}

static uint16_t sd_eval_12b_at_norm(const ProSdLogProfile *sd, float x_linear) {
    if (sd->kind == (uint8_t)PRO_LOG_SD_KIND_PARAM) {
        float y = eval_parametric_oetf(x_linear, sd->log_base,
                                       sd->a, sd->b, sd->c, sd->d,
                                       sd->cut, sd->gain, sd->offset);
        return (uint16_t)round_clamp_i32(y * 4095.0f, 0, 4095);
    }
    /* Linearly interpolate 1024-entry 10-bit table -> 12-bit code */
    float pos = clamp01(x_linear / sd->linear_max) * 1023.0f;
    uint32_t i0 = (uint32_t)pos;
    if (i0 >= 1023u) {
        uint32_t v = ((uint32_t)sd->lut1d_10b[1023u] * 4095u + 511u) / 1023u;
        return (uint16_t)(v > 4095u ? 4095u : v);
    }
    float frac = pos - (float)i0;
    float y0 = (float)sd->lut1d_10b[i0];
    float y1 = (float)sd->lut1d_10b[i0 + 1u];
    float y10 = y0 + (y1 - y0) * frac;
    return (uint16_t)round_clamp_i32(y10 * (4095.0f / 1023.0f), 0, 4095);
}

uint32_t pro_log_sd_build_hw_3dlut_12b(const ProSdLogProfile *sd,
                                       uint16_t *out_lut_4096x4,
                                       uint32_t clean_dcache) {
    if (!sd || !sd->valid || !out_lut_4096x4) return 0u;
    float step = sd->linear_max * (1.0f / 15.0f);
    uint16_t axis[PRO_LOG_GRID_DIM];
    for (uint32_t k = 0u; k < PRO_LOG_GRID_DIM; k++) {
        axis[k] = sd_eval_12b_at_norm(sd, (float)k * step);
    }

    expand_transfer_axis(axis, out_lut_4096x4);
    if (clean_dcache) {
        cinema_log_dcache_clean(out_lut_4096x4, PRO_LOG_3DLUT_BYTES);
    }
    return 1u;
}

uint32_t pro_log_sd_write_vui_eeprom_mirror(const ProSdLogProfile *sd,
                                            uint8_t *ee_vui_18b,
                                            uint32_t ee_vui_len) {
    if (!sd || !sd->valid) return 0u;
    return write_vui_mirror_triplet(sd->vui_primaries, sd->vui_transfer, sd->vui_matrix,
                                    ee_vui_18b, ee_vui_len);
}

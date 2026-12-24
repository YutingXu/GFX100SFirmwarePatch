/* SPDX-License-Identifier: GPL-2.0-only
 * NATURAL and NATURAL REPRO film looks for GFX100S 2.13.
 *
 * Runs after the stock stage builders, for Live View and still processing:
 *   stage 4  0x0219A7C4  3x3 matrix blended by white balance
 *   stage 5  0x0219B05C  31-knot, 14-bit tone curve
 *   stage 7  0x02194D58  chroma by luma, five bands
 * Stage 8 is the 16^3 table built here and routed by pro_hw_lut_rawconv.c.
 * Integer only. No state: every result depends on the film choice and cfg. */
#include "pro_natural_color_isp.h"
#include "pro_hdr_still.h"
#include "pro_picture.h"

/* Stage 4: Dual-illuminant IMX461 3x3 Q10 CCMs (every row sums to exact 1024) */
static const int16_t k_ccm_d65_q10[9] = {
     1171,    30,  -177,
     -144,  1423,  -255,
       -9,  -336,  1369
};

static const int16_t k_ccm_stda_q10[9] = {
     1016,   268,  -260,
     -202,  1289,   -63,
       26,  -470,  1468
};

/* Stock DR100..DR800 1/3-EV gain percentages for cfg[+0x98] = 0..9 */
static const uint16_t k_dr_gain_pct[10] = {
    800u, 632u, 503u, 400u, 316u, 251u, 200u, 158u, 126u, 100u
};

/* Stage 5: Stock GFX100S 10-segment log2 Bezier widths (W_k = 16 << w, sum = 8192) */
static const uint8_t k_tone_widths[10] = {
    3u, 3u, 4u, 5u, 6u, 6u, 6u, 7u, 6u, 6u
};

/* Stage 5: 31-knot 14-bit cubic Bezier curve — NATURAL (Standard filmic toe+shoulder) */
static const uint16_t k_tone_nat_std[31] = {
        0u,  1498u,  2291u,  2943u,  3601u,  4116u,  4577u,  5492u,
     6182u,  6795u,  8004u,  8878u,  9630u, 11113u, 12070u, 12829u,
    13580u, 14105u, 14515u, 14923u, 15212u, 15437u, 15880u, 16077u,
    16204u, 16265u, 16305u, 16333u, 16360u, 16375u, 16383u
};

/* Stage 5: 31-knot 14-bit cubic Bezier curve — NAT REPRO (1.70x linear reproduction) */
static const uint16_t k_tone_nat_rep[31] = {
        0u,  2030u,  2264u,  2910u,  3436u,  3831u,  4187u,  4888u,
     5415u,  5890u,  6827u,  7530u,  8164u,  9415u, 10353u, 11200u,
    12039u, 12762u, 13427u, 14090u, 14690u, 15251u, 16383u, 16383u,
    16383u, 16383u, 16383u, 16383u, 16383u, 16383u, 16383u
};

/* Stage 7: 5-band Chroma-by-Luma bounds & bands (C0-continuous across all 4 thresholds) */
static const uint8_t k_luma_bounds[4] = { 32u, 96u, 192u, 232u };

static const struct { int16_t slope; uint16_t gain; } k_luma_bands_std[5] = {
    {  224, 216u },
    {   48, 238u },
    {    0, 256u },
    {  -77, 314u },
    { -267, 486u }
};

/* Stage 8: 16-parameter Q10 harmonic chromaticity warp (h[0..7], s[0..7]) */
static const int16_t k_s8_std_5550_q10[16] = {
      18,   22,   12,  -14,    0,   25,    4,   -8,
    1018,   40,   32,   29,   -6,    5,   33,  -24
};

static const int16_t k_s8_std_3050_q10[16] = {
      72,   35,   28,   18,  -32,   44,   -1,   -6,
    1068,   26,   33,   59,   -5,   23,   57,  -87
};

static const int16_t k_s8_rep_5550_q10[16] = {
      -4,  -15,   -2,    0,  -25,    8,    6,    2,
    1149,    3,   52,   33,  -27,   13,   -4,  -68
};

static const int16_t k_s8_rep_3050_q10[16] = {
      66,    0,   18,   49,  -54,   16,    8,    5,
    1183,   13,   43,   76,  -13,   20,   30, -122
};

/* Exact 16-grid sRGB EOTF in Q15 (round(srgb_eotf(i/15) * 32768)) */
static const uint16_t k_srgb_eotf_q15[16] = {
        0u,   184u,   524u,  1085u,  1894u,  2977u,  4354u,  6045u,
     8068u, 10438u, 13172u, 16284u, 19786u, 23693u, 28016u, 32768u
};

/* Piecewise-linear sRGB OETF Q15 -> u12 [0..4095]:
 *   x <= 103:        exact linear segment ((x * 1653 + 512) >> 10)
 *   0..2048 step 64: k_srgb_oetf_lo[33] (captures steep toe < 1 LSB)
 *   2048..32768 step 512: k_srgb_oetf_hi[61] (< 0.4 LSB) */
static const uint16_t k_srgb_oetf_lo[33] = {
       0u,  103u,  203u,  281u,  347u,  403u,  452u,  497u,
     538u,  577u,  613u,  647u,  679u,  710u,  739u,  767u,
     794u,  820u,  845u,  870u,  894u,  917u,  939u,  961u,
     982u, 1003u, 1023u, 1043u, 1062u, 1081u, 1099u, 1118u,
    1136u
};

static const uint16_t k_srgb_oetf_hi[61] = {
    1136u, 1268u, 1386u, 1493u, 1591u, 1683u, 1768u, 1849u,
    1926u, 1998u, 2068u, 2135u, 2199u, 2261u, 2321u, 2379u,
    2436u, 2490u, 2543u, 2595u, 2646u, 2695u, 2743u, 2790u,
    2836u, 2881u, 2925u, 2969u, 3011u, 3053u, 3094u, 3134u,
    3174u, 3213u, 3252u, 3289u, 3327u, 3363u, 3400u, 3435u,
    3471u, 3505u, 3540u, 3574u, 3607u, 3640u, 3673u, 3705u,
    3737u, 3769u, 3800u, 3831u, 3861u, 3891u, 3921u, 3951u,
    3980u, 4009u, 4038u, 4067u, 4095u
};


static inline uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void wr_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int32_t iabs32(int32_t v) {
    return (v < 0) ? -v : v;
}

/* Exact 32-bit integer floor(sqrt(x)), zero float/div64 */
static uint32_t isqrt32(uint32_t x) {
    uint32_t res = 0u;
    uint32_t bit = 1u << 30;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0u) {
        if (x >= res + bit) {
            x -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

/* Fast integer sRGB OETF: Q15 [0..32768] -> u12 [0..4095], < 1.0 LSB max err */
static uint16_t srgb_oetf_q15_to_u12(int32_t x) {
    if (x <= 0) return 0u;
    if (x >= 32768) return 4095u;
    if (x <= 103) {
        return (uint16_t)(((uint32_t)x * 1653u + 512u) >> 10);
    }
    if (x < 2048) {
        uint32_t idx = (uint32_t)x >> 6;
        uint32_t frac = (uint32_t)x & 63u;
        uint32_t y0 = k_srgb_oetf_lo[idx];
        uint32_t y1 = k_srgb_oetf_lo[idx + 1u];
        return (uint16_t)(y0 + (((y1 - y0) * frac + 32u) >> 6));
    }
    {
        uint32_t off = (uint32_t)(x - 2048);
        uint32_t idx = off >> 9;
        uint32_t frac = off & 511u;
        uint32_t y0 = k_srgb_oetf_hi[idx];
        uint32_t y1 = k_srgb_oetf_hi[idx + 1u];
        return (uint16_t)(y0 + (((y1 - y0) * frac + 256u) >> 9));
    }
}

uint32_t pro_natcolor_srgb_u12(int32_t q15) { return srgb_oetf_q15_to_u12(q15); }

/* Live View fills +A8/+AA/+AC (R,G,B). The still builder clears those three and
 * fills +13C/+13E/+140 (G,R,B). Live View never initialises +13C, so test it last.
 * 0 = 3050 K, 1024 = 5550 K. Missing or zero gains select 5550 K. */
uint32_t pro_natcolor_wb_alpha_q10(const uint8_t *cfg) {
    uint32_t r, b;
    if (!cfg) return 1024u;
    if (rd_u16_le(cfg + 0xAAu)) {
        r = rd_u16_le(cfg + 0xA8u);
        b = rd_u16_le(cfg + 0xACu);
    } else if (rd_u16_le(cfg + 0x13Cu)) {
        r = rd_u16_le(cfg + 0x13Eu);
        b = rd_u16_le(cfg + 0x140u);
    } else {
        return 1024u;
    }
    if (!r || !b) return 1024u;
    r = (r << 10) / b;
    if (r >= 1044u) return 1024u; /* Also keeps the product below inside 32 bits. */
    return r <= 440u ? 0u : (r - 440u) * 1024u / 604u;
}

/* The F-Log/HLG matrices and curves (cfg +142) always stay stock. */
static uint32_t stage_mode(const uint8_t *cfg) {
    return cfg && !cfg[0x142u] ? gfx_pro_natcolor_mode() : PRO_NATCOLOR_OFF;
}

static int32_t blend_q10(int32_t warm, int32_t day, uint32_t alpha) {
    int32_t p = (day - warm) * (int32_t)alpha;
    return warm + (p >= 0 ? (p + 512) >> 10 : -((512 - p) >> 10));
}

static int32_t dr_gain_pct(const uint8_t *cfg) {
    uint32_t i = cfg[0x98u];
    if (cfg[0x6Fu] != 7u || !cfg[0x99u]) return 100;
    return i < 10u ? k_dr_gain_pct[i] : i <= 12u ? cfg[0x9Au] : 100;
}

/* out: u8 enable, pad, s16 m[9] */
static void natural_ccm(uint8_t *out, const uint8_t *cfg) {
    uint32_t hdr = pro_hdr_still_cfg(cfg);
    if (!out || (!hdr && !stage_mode(cfg))) return;
    uint32_t alpha = pro_natcolor_wb_alpha_q10(cfg);
    int32_t gain = hdr ? 100 : dr_gain_pct(cfg);
    int16_t m[9];
    for (uint32_t row = 0; row < 3u; ++row) {
        int32_t v[3], sum = 0;
        for (uint32_t c = 0; c < 3u; ++c) {
            v[c] = blend_q10(k_ccm_stda_q10[row * 3u + c], k_ccm_d65_q10[row * 3u + c], alpha);
            sum += v[c];
        }
        v[row] += 1024 - sum; /* Keep neutral exact. */
        for (uint32_t c = 0; c < 3u; ++c) {
            m[row * 3u + c] = (int16_t)v[c];
            int32_t x = v[c] * gain;
            x = x >= 0 ? (x + 50) / 100 : -((50 - x) / 100);
            /* Same limits as the stock register packer (signed 13 bits). */
            wr_u16_le(out + 2u + (row * 3u + c) * 2u, (uint16_t)clamp_i32(x, -4096, 4095));
        }
    }
    out[0] = 1u;
    if (hdr) pro_hdr_still_ccm(out, m);
}

/* out: u16 r[31], g[31], b[31], u8 widths[10]. The five values at +DA stay stock. */
static void natural_tone(const uint8_t *cfg, uint8_t *out) {
    uint32_t mode = stage_mode(cfg), hdr = pro_hdr_still_cfg(cfg);
    if (out && hdr) {
        pro_hdr_still_tone(out, hdr == PRO_HDR_STILL_PQ, (uint32_t)dr_gain_pct(cfg));
        return;
    }
    if (!out || !mode) return;
    const uint16_t *k = mode == PRO_NATCOLOR_REPRO ? k_tone_nat_rep : k_tone_nat_std;
    for (uint32_t i = 0; i < 31u; ++i)
        for (uint32_t c = 0; c < 3u; ++c) wr_u16_le(out + c * 62u + i * 2u, k[i]);
    for (uint32_t i = 0; i < 10u; ++i) out[0xBAu + i] = k_tone_widths[i];
}

/* A recipe adjusts whichever film is on, so it runs last. */
void gfx_pro_natcolor_post_ccm(uint8_t *out, const uint8_t *cfg) {
    natural_ccm(out, cfg);
    pro_picture_ccm(out, cfg);
}

void gfx_pro_natcolor_post_tone(const uint8_t *cfg, uint8_t *out) {
    natural_tone(cfg, out);
    pro_picture_tone(cfg, out);
}

void gfx_pro_natcolor_post_chroma(const uint8_t *cfg, uint8_t *out) {
    uint32_t mode = pro_hdr_still_cfg(cfg) ? PRO_NATCOLOR_REPRO : stage_mode(cfg);
    if (!out || !mode) return;
    out[4] = 1u;
    for (uint32_t i = 0; i < 4u; ++i) out[0x5Cu + i] = k_luma_bounds[i];
    for (uint32_t i = 0; i < 5u; ++i) {
        uint32_t flat = mode == PRO_NATCOLOR_REPRO;
        wr_u16_le(out + 0x60u + i * 4u, flat ? 0u : (uint16_t)k_luma_bands_std[i].slope);
        wr_u16_le(out + 0x62u + i * 4u, flat ? 256u : k_luma_bands_std[i].gain);
    }
}

void pro_natcolor_build_unity_lut(uint16_t *dst_u16_4096x4,
                                  uint32_t is_repro,
                                  uint32_t alpha_q10) {
    const int16_t *p3050;
    const int16_t *p5550;
    int32_t p[16];
    uint32_t i, b, g, r;

    if (!dst_u16_4096x4) {
        return;
    }
    if (alpha_q10 > 1024u) {
        alpha_q10 = 1024u;
    }

    p3050 = is_repro ? k_s8_rep_3050_q10 : k_s8_std_3050_q10;
    p5550 = is_repro ? k_s8_rep_5550_q10 : k_s8_std_5550_q10;

    for (i = 0u; i < 16u; i++) p[i] = blend_q10(p3050[i], p5550[i], alpha_q10);

    for (b = 0u; b < 16u; b++) {
        int32_t lb = (int32_t)k_srgb_eotf_q15[b];
        uint16_t bv_id = (uint16_t)(b * 273u);
        for (g = 0u; g < 16u; g++) {
            int32_t lg = (int32_t)k_srgb_eotf_q15[g];
            uint16_t gv_id = (uint16_t)(g * 273u);
            for (r = 0u; r < 16u; r++) {
                uint32_t idx = (r + (g << 4) + (b << 8)) << 2;
                uint16_t rv_id = (uint16_t)(r * 273u);
                int32_t lr;
                int32_t Y, Cb, Cr;
                int32_t avg3, dr3, dg3, db3, dmax3;
                int32_t sat_q12, w_sat_q10;
                int32_t cb_q12, cr_q12;
                uint32_t r2_q24, r_q12;
                int32_t c1, s1, c2, s2, c3, s3, c4, s4;
                int32_t dth_q14, r_clamp_q14, sr_q14;
                int32_t d_q14, scale_q14;
                int32_t d2, d3, d4, cd, sd;
                int32_t cb_rot, cr_rot, cb_new, cr_new;
                int32_t ro_lin, go_lin, bo_lin;

                /* Exact unity grey-axis lock (0 LSB drift guaranteed) */
                if (r == g && g == b) {
                    dst_u16_4096x4[idx + 0u] = rv_id;
                    dst_u16_4096x4[idx + 1u] = gv_id;
                    dst_u16_4096x4[idx + 2u] = bv_id;
                    dst_u16_4096x4[idx + 3u] = 0u;
                    continue;
                }

                lr = (int32_t)k_srgb_eotf_q15[r];

                /* BT.601 linear RGB (Q15) -> (Y, Cb, Cr) (Q15) */
                Y  = ( 9794 * lr + 19222 * lg +  3752 * lb + 16384) >> 15;
                Cb = (-5528 * lr - 10856 * lg + 16384 * lb) >> 15;
                Cr = (16384 * lr - 13707 * lg -  2677 * lb) >> 15;

                if (Y <= 3) {
                    dst_u16_4096x4[idx + 0u] = rv_id;
                    dst_u16_4096x4[idx + 1u] = gv_id;
                    dst_u16_4096x4[idx + 2u] = bv_id;
                    dst_u16_4096x4[idx + 3u] = 0u;
                    continue;
                }

                /* Near-neutral desaturation gate: 0.5% .. 7.0% linear RGB spread */
                avg3 = lr + lg + lb;
                dr3 = iabs32(3 * lr - avg3);
                dg3 = iabs32(3 * lg - avg3);
                db3 = iabs32(3 * lb - avg3);
                dmax3 = (dr3 > dg3) ? dr3 : dg3;
                if (db3 > dmax3) dmax3 = db3;

                if (avg3 <= 0) {
                    w_sat_q10 = 0;
                } else {
                    sat_q12 = (int32_t)(((uint32_t)dmax3 << 12) / (uint32_t)avg3);
                    w_sat_q10 = clamp_i32(((sat_q12 - 20) * 1024 + 133) / 266, 0, 1024);
                }

                if (w_sat_q10 == 0) {
                    dst_u16_4096x4[idx + 0u] = rv_id;
                    dst_u16_4096x4[idx + 1u] = gv_id;
                    dst_u16_4096x4[idx + 2u] = bv_id;
                    dst_u16_4096x4[idx + 3u] = 0u;
                    continue;
                }

                /* Chromaticity (cb, cr) in Q12 and radius r = sqrt(cb^2 + cr^2) */
                cb_q12 = (Cb * 4096) / Y;
                cr_q12 = (Cr * 4096) / Y;
                r2_q24 = (uint32_t)(cb_q12 * cb_q12) + (uint32_t)(cr_q12 * cr_q12);
                r_q12 = isqrt32(r2_q24);
                if (r_q12 == 0u) {
                    dst_u16_4096x4[idx + 0u] = rv_id;
                    dst_u16_4096x4[idx + 1u] = gv_id;
                    dst_u16_4096x4[idx + 2u] = bv_id;
                    dst_u16_4096x4[idx + 3u] = 0u;
                    continue;
                }

                /* Unit direction (c1, s1) in Q14 (16384 = 1.0) */
                c1 = (cb_q12 * 16384) / (int32_t)r_q12;
                s1 = (cr_q12 * 16384) / (int32_t)r_q12;

                /* Exact Chebyshev recurrences in Q14 (max intermediate < 5.4e8) */
                c2 = ((2 * c1 * c1) >> 14) - 16384;
                s2 = (2 * s1 * c1) >> 14;
                c3 = ((2 * c1 * c2) >> 14) - c1;
                s3 = ((2 * c1 * s2) >> 14) - s1;
                c4 = ((2 * c2 * c2) >> 14) - 16384;
                s4 = (2 * s2 * c2) >> 14;

                /* 4th-order Fourier hue delta (Q14 rad) */
                dth_q14 = (p[0] * s1 + p[1] * c1 + p[2] * s2 + p[3] * c2 +
                           p[4] * s3 + p[5] * c3 + p[6] * s4 + p[7] * c4) >> 10;

                /* 3rd-order Fourier + radial chroma scale (Q14, 16384 = 1.0) */
                r_clamp_q14 = (r_q12 > 6144u) ? 24576 : (int32_t)(r_q12 << 2);
                sr_q14 = (p[8] << 4) +
                         ((p[9]  * s1 + p[10] * c1 + p[11] * s2 + p[12] * c2 +
                           p[13] * s3 + p[14] * c3 + p[15] * r_clamp_q14) >> 10);

                /* Gate by near-neutral weight w_sat_q10 */
                d_q14 = (dth_q14 * w_sat_q10) >> 10;
                scale_q14 = 16384 + (((sr_q14 - 16384) * w_sat_q10) >> 10);

                /* 3-term small-angle Taylor (cos d, sin d) in Q14 (|d| < 0.25 rad) */
                d2 = (d_q14 * d_q14) >> 14;
                d3 = (d2 * d_q14) >> 14;
                d4 = (d2 * d2) >> 14;
                cd = 16384 - (d2 >> 1) + (d4 / 24);
                sd = d_q14 - (d3 / 6);

                /* Rotate & scale (Cb, Cr) directly in Q15 (preserves Y exactly!) */
                cb_rot = (Cb * cd - Cr * sd) >> 14;
                cr_rot = (Cb * sd + Cr * cd) >> 14;
                cb_new = (cb_rot * scale_q14) >> 14;
                cr_new = (cr_rot * scale_q14) >> 14;

                /* Inverse BT.601 (Y, Cb_new, Cr_new) -> linear RGB (Q15) */
                ro_lin = Y + ((22974 * cr_new + 8192) >> 14);
                go_lin = Y + ((-5663 * cb_new - 11706 * cr_new + 8192) >> 14);
                bo_lin = Y + ((29016 * cb_new + 8192) >> 14);

                dst_u16_4096x4[idx + 0u] = srgb_oetf_q15_to_u12(ro_lin);
                dst_u16_4096x4[idx + 1u] = srgb_oetf_q15_to_u12(go_lin);
                dst_u16_4096x4[idx + 2u] = srgb_oetf_q15_to_u12(bo_lin);
                dst_u16_4096x4[idx + 3u] = 0u;
            }
        }
    }
}

#if defined(__arm__)
/* Run the whole stock builder, then replace its fields when a NATURAL film is on.
 * r4/r5 are callee-saved across stock. Its r0..r3 results are handed back. */
#define NATCOLOR_TRAMP(name, displaced, resume, post)       \
    __attribute__((naked)) void name(void) {                \
        __asm__ volatile(                                   \
            "push {r4, r5, r6, lr}\n"                       \
            "mov  r4, r0\n"                                 \
            "mov  r5, r1\n"                                 \
            "adr  lr, 1f\n"                                 \
            ".word " displaced "\n"                         \
            "ldr  pc, [pc, #-4]\n"                          \
            ".word " resume "\n"                            \
            "1:\n"                                          \
            "push {r0-r3}\n"                                \
            "mov  r0, r4\n"                                 \
            "mov  r1, r5\n"                                 \
            "bl   " post "\n"                               \
            "pop  {r0-r3}\n"                                \
            "pop  {r4, r5, r6, pc}\n");                     \
    }
NATCOLOR_TRAMP(gfx_pro_tramp_natcolor_ccm, "0xE92D49F0", "0x0219A7C8", "gfx_pro_natcolor_post_ccm")
NATCOLOR_TRAMP(gfx_pro_tramp_natcolor_tone, "0xE92D49F0", "0x0219B060", "gfx_pro_natcolor_post_tone")
NATCOLOR_TRAMP(gfx_pro_tramp_natcolor_chroma, "0xE92D4870", "0x02194D5C", "gfx_pro_natcolor_post_chroma")
#endif

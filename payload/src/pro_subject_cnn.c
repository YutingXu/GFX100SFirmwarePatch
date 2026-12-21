/*
 * GFX100S Pro Firmware Suite — ARMv7-A SMLAD INT8 Tiny-CNN Subject Detector
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-mcpu=cortex-a7 -mfpu=vfpv4-d16
 * -mfloat-abi=softfp -Os -Wall -Wextra -Werror`):
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31 / Q8..Q15
 *   - ZERO libc / malloc / float / __aeabi_ldivmod / __aeabi_uldivmod
 *   - Real ARMv7-A DSP `sxtb16` + `smlad` 4-MAC/iter inner loop for PW 1x1
 *   - Honest `GSC1` loader with IEEE CRC32 validation (0 embedded fake weights)
 */

#include "pro_subject_cnn.h"

#define SUBJ_OFF_WEIGHTS   64u
#define SUBJ_OFF_BIASES    (SUBJ_OFF_WEIGHTS + PRO_SUBJ_TOTAL_WEIGHTS)
#define SUBJ_OFF_MULTS     (SUBJ_OFF_BIASES + (PRO_SUBJ_TOTAL_CH * 4u))
#define SUBJ_OFF_SHIFTS    (SUBJ_OFF_MULTS + (PRO_SUBJ_TOTAL_CH * 4u))

/* Layer offsets in packed model arrays (verified by static assert below). */
enum {
    L_STEM   = 0,
    L_DS1_DW = 1,
    L_DS1_PW = 2,
    L_DS2_DW = 3,
    L_DS2_PW = 4,
    L_DS3_DW = 5,
    L_DS3_PW = 6,
    L_DS4_DW = 7,
    L_DS4_PW = 8,
    L_DS5_DW = 9,
    L_DS5_PW = 10,
    L_HEAD   = 11
};

typedef struct LayerDesc {
    uint16_t w_off;
    uint16_t ch_off;
    uint16_t in_c;
    uint16_t out_c;
} LayerDesc;

static const LayerDesc k_layers[PRO_SUBJ_NUM_LAYERS] = {
#ifdef GFX_SUBJECT_SPECIALIST_BENCH
    /* Same strides, half-width hidden layers, binary 5-channel head. */
    {     0u,   0u,  1u,  8u },
    {    72u,   8u,  8u,  8u },
    {   144u,  16u,  8u, 16u },
    {   272u,  32u, 16u, 16u },
    {   416u,  48u, 16u, 32u },
    {   928u,  80u, 32u, 32u },
    {  1216u, 112u, 32u, 48u },
    {  2752u, 160u, 48u, 48u },
    {  3184u, 208u, 48u, 64u },
    {  6256u, 272u, 64u, 64u },
    {  6832u, 336u, 64u, 64u },
    { 10928u, 400u, 64u,  5u }
#else
    {     0u,   0u,   1u,  16u }, /* stem   3x3 s2:   144 B */
    {   144u,  16u,  16u,  16u }, /* ds1_dw 3x3 s2:   144 B */
    {   288u,  32u,  16u,  32u }, /* ds1_pw 1x1:      512 B */
    {   800u,  64u,  32u,  32u }, /* ds2_dw 3x3 s2:   288 B */
    {  1088u,  96u,  32u,  64u }, /* ds2_pw 1x1:    2,048 B */
    {  3136u, 160u,  64u,  64u }, /* ds3_dw 3x3 s2:   576 B */
    {  3712u, 224u,  64u,  96u }, /* ds3_pw 1x1:    6,144 B */
    {  9856u, 320u,  96u,  96u }, /* ds4_dw 3x3 s1:   864 B */
    { 10720u, 416u,  96u, 128u }, /* ds4_pw 1x1:   12,288 B */
    { 23008u, 544u, 128u, 128u }, /* ds5_dw 3x3 s1: 1,152 B */
    { 24160u, 672u, 128u, 128u }, /* ds5_pw 1x1:   16,384 B */
    { 40544u, 800u, 128u,  11u }  /* head   1x1:    1,408 B -> total 41,952 B, 811 ch */
#endif
};

/* Compile-time sanity checks on ABI and budget. */
typedef char assert_hdr_64[(sizeof(ProSubjModelHeader) == 64u) ? 1 : -1];
typedef char assert_model_fit[(PRO_SUBJ_MODEL_EXACT_BYTES <= PRO_SUBJ_MAX_MODEL_BYTES) ? 1 : -1];
#ifdef GFX_SUBJECT_SPECIALIST_BENCH
typedef char assert_head_end[((10928u + 64u * 5u) == PRO_SUBJ_TOTAL_WEIGHTS) ? 1 : -1];
typedef char assert_ch_end[((400u + 5u) == PRO_SUBJ_TOTAL_CH) ? 1 : -1];
#else
typedef char assert_head_end[((40544u + 1408u) == PRO_SUBJ_TOTAL_WEIGHTS) ? 1 : -1];
typedef char assert_ch_end[((800u + 11u) == PRO_SUBJ_TOTAL_CH) ? 1 : -1];
#endif
typedef char assert_arena_fit[(PRO_SUBJ_BUF_A_BYTES >= (48u * 48u * 16u / PRO_SUBJ_WIDTH_DIV)) ? 1 : -1];
typedef char assert_arena_b_fit[(PRO_SUBJ_BUF_B_BYTES >= (24u * 24u * 32u / PRO_SUBJ_WIDTH_DIV)) ? 1 : -1];

/* ============================================================================
 * 1. CRC32 & Quantization Helpers (Pure Integer, Zero UB, Zero div64)
 * ============================================================================ */

uint32_t gfx_pro_subject_cnn_crc32(const uint8_t *data, uint32_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t i;

    for (i = 0u; i < len; ++i) {
        uint32_t b;
        crc ^= (uint32_t)data[i];
        for (b = 0u; b < 8u; ++b) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static inline int8_t requant_i32_to_i8(int32_t acc,
                                       int32_t bias,
                                       int32_t mult_q31,
                                       uint8_t shift,
                                       uint32_t relu) {
#ifdef GFX_SUBJECT_PACKED_BENCH
    /* A right shift of 31+s, s>=2, rounds at bit 30+s in the high
     * word. The low product word then cannot affect the output. */
    int32_t total;
    if (relu && shift >= 2u && !__builtin_add_overflow(acc, bias, &total)) {
        int32_t hi = (int32_t)(((int64_t)total * mult_q31) >> 32);
        if (hi < 0) return 0;
        unsigned s = shift > 30u ? 30u : shift;
        uint32_t rounded = ((uint32_t)hi + (1u << (s-2))) >> (s-1);
        return (int8_t)(rounded > 127 ? 127 : rounded);
    }
#endif
    int64_t sum = (int64_t)acc + (int64_t)bias;
    int64_t prod = sum * (int64_t)mult_q31;
    uint32_t total_shift = 31u + (uint32_t)((shift <= 30u) ? shift : 30u);
    int32_t q;

    /* Round-to-nearest away-from-zero using unsigned magnitude (zero shift UB). */
    if (prod >= 0) {
        uint64_t u = (uint64_t)prod + (1ull << (total_shift - 1u));
        uint64_t r = u >> total_shift;
        q = (r > 127ull) ? 127 : (int32_t)r;
    } else if (relu != 0u) {
        return 0;
    } else {
        uint64_t u = (uint64_t)(-(prod + 1)) + 1ull;
        uint64_t r = (u + (1ull << (total_shift - 1u))) >> total_shift;
        q = (r > 128ull) ? -128 : -(int32_t)r;
    }

    if (relu != 0u && q < 0) {
        q = 0;
    }
    return (int8_t)q;
}

/* ============================================================================
 * 2. ARMv7-A DSP `SMLAD` INT8 Dot Product (2 MACs per Instruction, 0 NEON)
 * ============================================================================ */

int32_t gfx_pro_subject_cnn_dot_i8(const int8_t *a, const int8_t *w, uint32_t n) {
    int32_t acc = 0;
    uint32_t i = 0u;

#if defined(__arm__) && defined(__ARM_FEATURE_DSP)
    if ((((uintptr_t)a | (uintptr_t)w) & 3u) == 0u) {
        const uint32_t *a32 = (const uint32_t *)a;
        const uint32_t *w32 = (const uint32_t *)w;
        uint32_t words = n >> 2;
        uint32_t k;

        for (k = 0u; k < words; ++k) {
            uint32_t av = a32[k];
            uint32_t wv = w32[k];
            uint32_t a_lo, a_hi, w_lo, w_hi;
            __asm__(
                "sxtb16 %0, %4\n"
                "sxtb16 %1, %4, ror #8\n"
                "sxtb16 %2, %5\n"
                "sxtb16 %3, %5, ror #8\n"
                "smlad  %6, %0, %2, %6\n"
                "smlad  %6, %1, %3, %6\n"
                : "=&r"(a_lo), "=&r"(a_hi), "=&r"(w_lo), "=&r"(w_hi),
                  "+r"(av), "+r"(wv), "+r"(acc)
            );
        }
        i = words << 2;
    }
#endif
    for (; i < n; ++i) {
        acc += (int32_t)a[i] * (int32_t)w[i];
    }
    return acc;
}

/*
 * Dual-output-channel pointwise inner loop: unpacks each 4-byte activation
 * word ONCE with `sxtb16` and reuses it across 2 output channels (cuts input
 * unpack overhead in half on Cortex-A7!).
 */
static inline void pw_dot2_i8(const int8_t *a,
                              const int8_t *w0,
                              const int8_t *w1,
                              uint32_t      in_c,
                              int32_t      *out_acc0,
                              int32_t      *out_acc1) {
    int32_t acc0 = 0;
    int32_t acc1 = 0;
    uint32_t i = 0u;

#if defined(__arm__) && defined(__ARM_FEATURE_DSP)
    if ((((uintptr_t)a | (uintptr_t)w0 | (uintptr_t)w1) & 3u) == 0u) {
        const uint32_t *a32  = (const uint32_t *)a;
        const uint32_t *w032 = (const uint32_t *)w0;
        const uint32_t *w132 = (const uint32_t *)w1;
        uint32_t words = in_c >> 2;
        uint32_t k;

        for (k = 0u; k < words; ++k) {
            uint32_t av = a32[k];
            uint32_t u0 = w032[k];
            uint32_t u1 = w132[k];
            uint32_t a_lo, a_hi, t_lo, t_hi;
            __asm__(
                "sxtb16 %0, %4\n"
                "sxtb16 %1, %4, ror #8\n"
                "sxtb16 %2, %5\n"
                "sxtb16 %3, %5, ror #8\n"
                "smlad  %6, %0, %2, %6\n"
                "smlad  %6, %1, %3, %6\n"
                "sxtb16 %2, %7\n"
                "sxtb16 %3, %7, ror #8\n"
                "smlad  %8, %0, %2, %8\n"
                "smlad  %8, %1, %3, %8\n"
                : "=&r"(a_lo), "=&r"(a_hi), "=&r"(t_lo), "=&r"(t_hi),
                  "+r"(av), "+r"(u0), "+r"(acc0), "+r"(u1), "+r"(acc1)
            );
        }
        i = words << 2;
    }
#endif
    for (; i < in_c; ++i) {
        int32_t x = (int32_t)a[i];
        acc0 += x * (int32_t)w0[i];
        acc1 += x * (int32_t)w1[i];
    }
    *out_acc0 = acc0;
    *out_acc1 = acc1;
}

/* ============================================================================
 * 3. Convolution & Downsample Operators (Zero malloc, Zero float)
 * ============================================================================ */

static void downsample_y_to_96x96(const uint8_t *src,
                                  uint32_t       src_w,
                                  uint32_t       src_h,
                                  uint32_t       src_stride,
                                  int8_t        *dst96) {
    /* 16.16 fixed-point nearest sampling; 32-bit unsigned division only. */
    uint32_t step_x = (src_w << 16) / PRO_SUBJ_IN_W;
    uint32_t step_y = (src_h << 16) / PRO_SUBJ_IN_H;
    uint32_t py = step_y >> 1;
    uint32_t oy;

    for (oy = 0u; oy < PRO_SUBJ_IN_H; ++oy) {
        uint32_t sy = py >> 16;
        const uint8_t *row;
        uint32_t px = step_x >> 1;
        uint32_t ox;

        if (sy >= src_h) {
            sy = src_h - 1u;
        }
        row = src + (sy * src_stride);

        for (ox = 0u; ox < PRO_SUBJ_IN_W; ++ox) {
            uint32_t sx = px >> 16;
            if (sx >= src_w) {
                sx = src_w - 1u;
            }
            /* Center u8 [0..255] -> i8 [-128..127] */
            dst96[(oy * PRO_SUBJ_IN_W) + ox] = (int8_t)((int32_t)row[sx] - 128);
            px += step_x;
        }
        py += step_y;
    }
}

typedef struct ModelPtrs {
    const int8_t  *weights;
    const int32_t *biases;
    const int32_t *mults;
    const uint8_t *shifts;
#ifdef GFX_SUBJECT_PACKED_BENCH
    const uint32_t *packed;
#endif
} ModelPtrs;

#ifdef GFX_SUBJECT_PACKED_BENCH
static uint32_t pack_pair(const int8_t *x) {
    return (uint16_t)x[0] | ((uint32_t)(uint16_t)x[1] << 16);
}

static void pack_filters(ProSubjCnnCtx *ctx) {
    /* Eight stem filters. The first eight taps fit in four words per
     * channel, within the unused stem slice of the existing packed array. */
    const int8_t *stem = (const int8_t *)(ctx->model_base + SUBJ_OFF_WEIGHTS);
    for (unsigned c = 0; c < 8; ++c)
        for (unsigned i = 0; i < 4; ++i)
            ctx->packed[4*c+i] = pack_pair(stem + 9*c + 2*i);
    for (unsigned id = L_DS1_PW; id <= L_DS5_PW; id += 2) {
        const LayerDesc *ld = k_layers + id;
        const int8_t *src = (const int8_t *)(ctx->model_base + SUBJ_OFF_WEIGHTS + ld->w_off);
        uint32_t *dst = ctx->packed + ld->w_off/2;
        for (unsigned c = 0; c < ld->out_c; c += 4)
            for (unsigned i = 0; i < ld->in_c; i += 2)
                for (unsigned j = c; j < c+4; ++j)
                    *dst++ = pack_pair(src+j*ld->in_c+i);
    }
}

static inline int32_t dot_pair(uint32_t a, uint32_t b, int32_t acc) {
#if defined(__arm__) && defined(__ARM_FEATURE_DSP)
    return __builtin_arm_smlad(a, b, acc);
#else
    return acc + (int16_t)a*(int16_t)b + (int16_t)(a>>16)*(int16_t)(b>>16);
#endif
}

#endif

static void conv3x3_s2_stem(const int8_t    *in_img,
                            int8_t          *out,
                            const ModelPtrs *mp) {
    const LayerDesc *ld = &k_layers[L_STEM];
    const int8_t  *w_base = mp->weights + ld->w_off;
    const int32_t *b_base = mp->biases + ld->ch_off;
    const int32_t *m_base = mp->mults + ld->ch_off;
    const uint8_t *s_base = mp->shifts + ld->ch_off;
    uint32_t oy, ox;

    for (oy = 0u; oy < 48u; ++oy) {
        int32_t iy0 = (int32_t)(oy << 1) - 1;
        for (ox = 0u; ox < 48u; ++ox) {
            int32_t ix0 = (int32_t)(ox << 1) - 1;
            int8_t patch[9];
            uint32_t ky, kx, oc;
            int8_t *dst_px = out + (((oy * 48u) + ox) * ld->out_c);

            for (ky = 0u; ky < 3u; ++ky) {
                int32_t iy = iy0 + (int32_t)ky;
                uint32_t row_ok = ((uint32_t)iy < PRO_SUBJ_IN_H) ? 1u : 0u;
                for (kx = 0u; kx < 3u; ++kx) {
                    int32_t ix = ix0 + (int32_t)kx;
                    if (row_ok != 0u && (uint32_t)ix < PRO_SUBJ_IN_W) {
                        patch[(ky * 3u) + kx] = in_img[((uint32_t)iy * PRO_SUBJ_IN_W) + (uint32_t)ix];
                    } else {
                        patch[(ky * 3u) + kx] = 0;
                    }
                }
            }

#ifdef GFX_SUBJECT_PACKED_BENCH
            const uint32_t a = pack_pair(patch), b = pack_pair(patch+2);
            const uint32_t d = pack_pair(patch+4), e = pack_pair(patch+6);
#endif
            for (oc = 0u; oc < ld->out_c; ++oc) {
                const int8_t *w = w_base + (oc * 9u);
#ifdef GFX_SUBJECT_PACKED_BENCH
                const uint32_t *pairs = mp->packed + 4*oc;
                int32_t acc = patch[8]*w[8];
                acc = dot_pair(a, pairs[0], acc);
                acc = dot_pair(b, pairs[1], acc);
                acc = dot_pair(d, pairs[2], acc);
                acc = dot_pair(e, pairs[3], acc);
#else
                int32_t acc = 0;
                uint32_t k;
                for (k = 0u; k < 9u; ++k) {
                    acc += (int32_t)patch[k] * (int32_t)w[k];
                }
#endif
                dst_px[oc] = requant_i32_to_i8(acc, b_base[oc], m_base[oc], s_base[oc], 1u);
            }
        }
    }
}

static void dw_conv3x3_i8(const int8_t    *in,
                          uint32_t         in_h,
                          uint32_t         in_w,
                          uint32_t         ch,
                          uint32_t         stride,
                          uint32_t         layer_id,
                          const ModelPtrs *mp,
                          int8_t          *out) {
    const LayerDesc *ld = &k_layers[layer_id];
    const int8_t  *w_base = mp->weights + ld->w_off;
    const int32_t *b_base = mp->biases + ld->ch_off;
    const int32_t *m_base = mp->mults + ld->ch_off;
    const uint8_t *s_base = mp->shifts + ld->ch_off;
    uint32_t out_h = (stride == 2u) ? (in_h >> 1) : in_h;
    uint32_t out_w = (stride == 2u) ? (in_w >> 1) : in_w;
    uint32_t oy, ox, c;

    for (oy = 0u; oy < out_h; ++oy) {
        int32_t iy0 = (int32_t)(oy * stride) - 1;
        for (ox = 0u; ox < out_w; ++ox) {
            int32_t ix0 = (int32_t)(ox * stride) - 1;
            int8_t *dst_px = out + (((oy * out_w) + ox) * ch);

#ifdef GFX_SUBJECT_PACKED_BENCH
            /* Boundary tests are identical across channels. Resolve them once
             * per pixel. All compact depthwise stages have <= 64 channels. */
            static const int8_t zero[64] = {0};
            const int8_t *tap[9];
            for (unsigned y = 0; y < 3; ++y) {
                uint32_t iy = (uint32_t)iy0 + y;
                for (unsigned x = 0; x < 3; ++x) {
                    uint32_t ix = (uint32_t)ix0 + x;
                    tap[3*y+x] = iy < in_h && ix < in_w ? in+(iy*in_w+ix)*ch : zero;
                }
            }
#endif
            for (c = 0u; c < ch; ++c) {
                const int8_t *w = w_base + (c * 9u);
                int32_t acc = 0;
#ifdef GFX_SUBJECT_PACKED_BENCH
                for (unsigned k = 0; k < 9; ++k)
                    acc += tap[k][c]*w[k];
#else
                uint32_t ky, kx;

                for (ky = 0u; ky < 3u; ++ky) {
                    int32_t iy = iy0 + (int32_t)ky;
                    if ((uint32_t)iy >= in_h) {
                        continue;
                    }
                    for (kx = 0u; kx < 3u; ++kx) {
                        int32_t ix = ix0 + (int32_t)kx;
                        if ((uint32_t)ix >= in_w) {
                            continue;
                        }
                        acc += (int32_t)in[((((uint32_t)iy * in_w) + (uint32_t)ix) * ch) + c] *
                               (int32_t)w[(ky * 3u) + kx];
                    }
                }
#endif
                dst_px[c] = requant_i32_to_i8(acc, b_base[c], m_base[c], s_base[c], 1u);
            }
        }
    }
}

#ifdef GFX_SUBJECT_PACKED_BENCH
/* Sign-extend pairs once, interleave four filters, then reuse each input pair.
 * All five hidden GSCS pointwise layers have input depths divisible by eight,
 * with at most 64 channels. Leave the odd five-output head on the generic path. */
static void packed_pw(const int8_t *in, uint32_t spatial, const LayerDesc *ld,
                      const ModelPtrs *mp, int8_t *out) {
    uint32_t input[32];
    for (unsigned p = 0; p < spatial; ++p) {
        for (unsigned i = 0; i < ld->in_c; i += 2)
            input[i/2] = pack_pair(in + i);
        in += ld->in_c;
        const uint32_t *w = mp->packed + ld->w_off/2;
        for (unsigned c = 0; c < ld->out_c; c += 4) {
            int32_t sums[4] = {0,0,0,0};
#ifdef __clang__
#pragma clang loop unroll_count(4)
#endif
            for (unsigned i = 0; i < ld->in_c/2u; ++i) {
                for (unsigned j = 0; j < 4; ++j)
                    sums[j] = dot_pair(input[i], *w++, sums[j]);
            }
            for (unsigned j = 0; j < 4; ++j) {
                unsigned k = ld->ch_off + c + j;
                *out++ = requant_i32_to_i8(sums[j], mp->biases[k], mp->mults[k], mp->shifts[k], 1u);
            }
        }
    }
}
#endif

static void pw_conv1x1_i8(const int8_t    *in,
                          uint32_t         spatial,
                          uint32_t         layer_id,
                          uint32_t         relu,
                          const ModelPtrs *mp,
                          int8_t          *out) {
    const LayerDesc *ld = &k_layers[layer_id];
#ifdef GFX_SUBJECT_PACKED_BENCH
    if (layer_id != L_HEAD) {
        packed_pw(in, spatial, ld, mp, out);
        return;
    }
#endif
    uint32_t in_c  = ld->in_c;
    uint32_t out_c = ld->out_c;
    const int8_t  *w_base = mp->weights + ld->w_off;
    const int32_t *b_base = mp->biases + ld->ch_off;
    const int32_t *m_base = mp->mults + ld->ch_off;
    const uint8_t *s_base = mp->shifts + ld->ch_off;
    uint32_t p;

    for (p = 0u; p < spatial; ++p) {
        const int8_t *src_px = in + (p * in_c);
        int8_t       *dst_px = out + (p * out_c);
        uint32_t oc = 0u;

        for (; oc + 1u < out_c; oc += 2u) {
            int32_t acc0 = 0;
            int32_t acc1 = 0;
            pw_dot2_i8(src_px,
                       w_base + (oc * in_c),
                       w_base + ((oc + 1u) * in_c),
                       in_c, &acc0, &acc1);
            dst_px[oc]      = requant_i32_to_i8(acc0, b_base[oc],      m_base[oc],      s_base[oc],      relu);
            dst_px[oc + 1u] = requant_i32_to_i8(acc1, b_base[oc + 1u], m_base[oc + 1u], s_base[oc + 1u], relu);
        }
        if (oc < out_c) {
            int32_t acc = gfx_pro_subject_cnn_dot_i8(src_px, w_base + (oc * in_c), in_c);
            dst_px[oc] = requant_i32_to_i8(acc, b_base[oc], m_base[oc], s_base[oc], relu);
        }
    }
}

/* ============================================================================
 * 4. Box Decoding & Integer Greedy IoU NMS (Zero float, Zero div64)
 * ============================================================================ */

static uint32_t box_iou_exceeds_pct(const ProSubjDetection *a,
                                    const ProSubjDetection *b,
                                    uint32_t                pct) {
    uint32_t ax2 = (uint32_t)a->x + (uint32_t)a->w;
    uint32_t ay2 = (uint32_t)a->y + (uint32_t)a->h;
    uint32_t bx2 = (uint32_t)b->x + (uint32_t)b->w;
    uint32_t by2 = (uint32_t)b->y + (uint32_t)b->h;
    uint32_t ix1 = (a->x > b->x) ? (uint32_t)a->x : (uint32_t)b->x;
    uint32_t iy1 = (a->y > b->y) ? (uint32_t)a->y : (uint32_t)b->y;
    uint32_t ix2 = (ax2 < bx2) ? ax2 : bx2;
    uint32_t iy2 = (ay2 < by2) ? ay2 : by2;
    uint64_t inter, area_a, area_b, uni;

    if (ix2 <= ix1 || iy2 <= iy1) {
        return 0u;
    }
    inter  = (uint64_t)(ix2 - ix1) * (uint64_t)(iy2 - iy1);
    area_a = (uint64_t)a->w * (uint64_t)a->h;
    area_b = (uint64_t)b->w * (uint64_t)b->h;
    uni    = area_a + area_b - inter;
    if (uni == 0ull) {
        return 0u;
    }
    /* Multiplication only — zero 64-bit division! */
    return (inter * 100ull >= uni * (uint64_t)pct) ? 1u : 0u;
}

static uint32_t decode_and_nms(const int8_t     *head,
                               uint32_t          src_w,
                               uint32_t          src_h,
                               uint8_t           class_mask,
                               int8_t            obj_thresh_q,
                               uint8_t           nms_iou_pct,
                               ProSubjDetection *cands,
                               ProSubjDetection *out_dets,
                               uint32_t          max_dets) {
#ifdef GFX_SUBJECT_SPECIALIST_BENCH
    (void)class_mask;
#endif
    uint8_t used[PRO_SUBJ_GRID_W * PRO_SUBJ_GRID_H];
    uint32_t n_cand = 0u;
    uint32_t gy, gx;

    for (gy = 0u; gy < PRO_SUBJ_GRID_H; ++gy) {
        for (gx = 0u; gx < PRO_SUBJ_GRID_W; ++gx) {
            const int8_t *cell = head + (((gy * PRO_SUBJ_GRID_W) + gx) * PRO_SUBJ_HEAD_CH);
            int32_t obj = (int32_t)cell[0];
#ifdef GFX_SUBJECT_SPECIALIST_BENCH
            /* A specialist has no class logits. Rank by objectness alone. */
            int32_t best_cls_q = obj;
            uint32_t best_c = 0u;
#else
            int32_t best_cls_q = -129;
            uint32_t best_c = 0u;
            uint32_t c;
#endif
            int32_t cx_q, cy_q, bw_q, bh_q;
            int32_t x1, y1, x2, y2;
            int32_t combined;

            if (obj < (int32_t)obj_thresh_q) {
                continue;
            }
#ifndef GFX_SUBJECT_SPECIALIST_BENCH
            for (c = 0u; c < PRO_SUBJ_NUM_CLASSES; ++c) {
                if ((class_mask & (uint8_t)(1u << c)) == 0u) {
                    continue;
                }
                if ((int32_t)cell[1u + c] > best_cls_q) {
                    best_cls_q = (int32_t)cell[1u + c];
                    best_c = c;
                }
            }
            if (best_cls_q <= 0) {
                continue;
            }
#endif
            /* Decode center & size in [0..1536] normalized grid units. */
            cx_q = (int32_t)((gx * 256u) + 128u) + ((int32_t)cell[PRO_SUBJ_HEAD_CH - 4u] * 2);
            cy_q = (int32_t)((gy * 256u) + 128u) + ((int32_t)cell[PRO_SUBJ_HEAD_CH - 3u] * 2);
            bw_q = 384 + ((int32_t)cell[PRO_SUBJ_HEAD_CH - 2u] * 9);
            bh_q = 384 + ((int32_t)cell[PRO_SUBJ_HEAD_CH - 1u] * 9);
            if (cx_q < 0) cx_q = 0; else if (cx_q > 1536) cx_q = 1536;
            if (cy_q < 0) cy_q = 0; else if (cy_q > 1536) cy_q = 1536;
            if (bw_q < 32) bw_q = 32; else if (bw_q > 1536) bw_q = 1536;
            if (bh_q < 32) bh_q = 32; else if (bh_q > 1536) bh_q = 1536;

            x1 = cx_q - (bw_q >> 1);
            y1 = cy_q - (bh_q >> 1);
            x2 = cx_q + (bw_q >> 1);
            y2 = cy_q + (bh_q >> 1);
            if (x1 < 0) x1 = 0;
            if (y1 < 0) y1 = 0;
            if (x2 > 1536) x2 = 1536;
            if (y2 > 1536) y2 = 1536;
            if (x2 <= x1 || y2 <= y1) {
                continue;
            }

            /* Scale [0..1536] -> pixels via exact 32-bit unsigned division (max 1536*2048 = 3.1M). */
            {
                uint32_t px1 = ((uint32_t)x1 * src_w) / 1536u;
                uint32_t py1 = ((uint32_t)y1 * src_h) / 1536u;
                uint32_t px2 = ((uint32_t)x2 * src_w) / 1536u;
                uint32_t py2 = ((uint32_t)y2 * src_h) / 1536u;
                if (px2 > src_w) px2 = src_w;
                if (py2 > src_h) py2 = src_h;
                if (px2 <= px1 || py2 <= py1) {
                    continue;
                }
                /* Combine obj + class logit cleanly into [0..1000] */
                combined = ((obj + best_cls_q + 256) * 1000) >> 9;
                if (combined < 0) combined = 0;
                else if (combined > 1000) combined = 1000;

                cands[n_cand].x = (uint16_t)px1;
                cands[n_cand].y = (uint16_t)py1;
                cands[n_cand].w = (uint16_t)(px2 - px1);
                cands[n_cand].h = (uint16_t)(py2 - py1);
                cands[n_cand].score = (uint16_t)combined;
                cands[n_cand].cls_id = (uint8_t)best_c;
                cands[n_cand].reserved = 0u;
                used[n_cand] = 0u;
                n_cand++;
            }
        }
    }

    /* Greedy selection + IoU suppression, sorted descending by score. */
    {
        uint32_t out_n = 0u;
        uint32_t k;
        while (out_n < max_dets) {
            int32_t best_i = -1;
            uint32_t best_score = 0u;
            for (k = 0u; k < n_cand; ++k) {
                if (used[k] != 0u) {
                    continue;
                }
                if (best_i < 0 || cands[k].score > best_score) {
                    best_i = (int32_t)k;
                    best_score = cands[k].score;
                }
            }
            if (best_i < 0) {
                break;
            }
            out_dets[out_n].x        = cands[best_i].x;
            out_dets[out_n].y        = cands[best_i].y;
            out_dets[out_n].w        = cands[best_i].w;
            out_dets[out_n].h        = cands[best_i].h;
            out_dets[out_n].score    = cands[best_i].score;
            out_dets[out_n].cls_id   = cands[best_i].cls_id;
            out_dets[out_n].reserved = 0u;
            used[best_i] = 1u;
            for (k = 0u; k < n_cand; ++k) {
                if (used[k] == 0u &&
                    box_iou_exceeds_pct(&out_dets[out_n], &cands[k], nms_iou_pct) != 0u) {
                    used[k] = 1u;
                }
            }
            out_n++;
        }
        return out_n;
    }
}

/* ============================================================================
 * 5. Public Lifecycle & Inference Entry Points
 * ============================================================================ */

void gfx_pro_subject_cnn_init(ProSubjCnnCtx *ctx) {
    if (ctx == NULL) {
        return;
    }
    ctx->model_base     = NULL;
    ctx->model_bytes    = 0u;
    ctx->frames_run     = 0u;
    ctx->last_det_count = 0u;
    ctx->class_mask     = PRO_SUBJ_MASK_ALL;
    ctx->obj_thresh_q   = (int8_t)PRO_SUBJ_DEFAULT_OBJ_Q;
    ctx->nms_iou_pct    = (uint8_t)PRO_SUBJ_DEFAULT_NMS_PCT;
    ctx->reserved       = 0u;
}

int32_t gfx_pro_subject_cnn_load_model(ProSubjCnnCtx *ctx,
                                       const void    *blob,
                                       uint32_t       blob_bytes) {
    const ProSubjModelHeader *hdr;
    const uint8_t *raw;
    uint32_t crc;

    if (ctx == NULL || blob == NULL) {
        return (int32_t)PRO_SUBJ_ERR_BAD_ARG;
    }
    if (((uintptr_t)blob & 3u) != 0u) {
        return (int32_t)PRO_SUBJ_ERR_UNALIGNED;
    }
    if (blob_bytes != PRO_SUBJ_MODEL_EXACT_BYTES || blob_bytes > PRO_SUBJ_MAX_MODEL_BYTES) {
        return (int32_t)PRO_SUBJ_ERR_BAD_SIZE;
    }

    raw = (const uint8_t *)blob;
    hdr = (const ProSubjModelHeader *)blob;
    if (hdr->magic != PRO_SUBJ_MODEL_MAGIC || hdr->version != PRO_SUBJ_MODEL_VERSION) {
        return (int32_t)PRO_SUBJ_ERR_BAD_MAGIC;
    }
    if (hdr->total_bytes != PRO_SUBJ_MODEL_EXACT_BYTES) {
        return (int32_t)PRO_SUBJ_ERR_BAD_SIZE;
    }
#ifdef GFX_SUBJECT_SPECIALIST_BENCH
    if (hdr->flags < 3u || hdr->flags > 5u) {
        return (int32_t)PRO_SUBJ_ERR_BAD_TOPOLOGY;
    }
#endif
    if (hdr->input_w != PRO_SUBJ_IN_W || hdr->input_h != PRO_SUBJ_IN_H ||
        hdr->grid_w != PRO_SUBJ_GRID_W || hdr->grid_h != PRO_SUBJ_GRID_H ||
        hdr->num_classes != PRO_SUBJ_NUM_CLASSES || hdr->head_ch != PRO_SUBJ_HEAD_CH ||
        hdr->ch[0] != k_layers[L_STEM].out_c ||
        hdr->ch[1] != k_layers[L_DS1_PW].out_c ||
        hdr->ch[2] != k_layers[L_DS2_PW].out_c ||
        hdr->ch[3] != k_layers[L_DS3_PW].out_c ||
        hdr->ch[4] != k_layers[L_DS4_PW].out_c ||
        hdr->ch[5] != k_layers[L_DS5_PW].out_c) {
        return (int32_t)PRO_SUBJ_ERR_BAD_TOPOLOGY;
    }

    crc = gfx_pro_subject_cnn_crc32(raw + 16u, blob_bytes - 16u);
    if (crc != hdr->crc32) {
        return (int32_t)PRO_SUBJ_ERR_BAD_CRC;
    }

    ctx->model_base     = raw;
    ctx->model_bytes    = blob_bytes;
#ifdef GFX_SUBJECT_PACKED_BENCH
    pack_filters(ctx);
#endif
    ctx->obj_thresh_q   = hdr->default_obj_q;
    ctx->nms_iou_pct    = (hdr->default_nms_pct >= 1u && hdr->default_nms_pct <= 99u)
                              ? hdr->default_nms_pct
                              : (uint8_t)PRO_SUBJ_DEFAULT_NMS_PCT;
    return (int32_t)PRO_SUBJ_OK;
}

void gfx_pro_subject_cnn_unload_model(ProSubjCnnCtx *ctx) {
    if (ctx == NULL) {
        return;
    }
    ctx->model_base     = NULL;
    ctx->model_bytes    = 0u;
    ctx->last_det_count = 0u;
}

void gfx_pro_subject_cnn_configure(ProSubjCnnCtx *ctx,
                                   uint8_t        class_mask,
                                   int8_t         obj_thresh_q,
                                   uint8_t        nms_iou_pct) {
    if (ctx == NULL) {
        return;
    }
    ctx->class_mask   = (uint8_t)(class_mask & PRO_SUBJ_MASK_ALL);
    ctx->obj_thresh_q = obj_thresh_q;
    ctx->nms_iou_pct  = (nms_iou_pct >= 1u && nms_iou_pct <= 99u)
                            ? nms_iou_pct
                            : (uint8_t)PRO_SUBJ_DEFAULT_NMS_PCT;
}

int32_t gfx_pro_subject_cnn_detect(ProSubjCnnCtx    *ctx,
                                   const uint8_t    *y_plane,
                                   uint32_t          src_w,
                                   uint32_t          src_h,
                                   uint32_t          src_stride,
                                   uint8_t          *arena,
                                   uint32_t          arena_bytes,
                                   ProSubjDetection *out_dets,
                                   uint32_t          max_dets) {
    ModelPtrs mp;
    int8_t *buf_a;
    int8_t *buf_b;
    uint32_t count;

    if (ctx == NULL || y_plane == NULL || arena == NULL || out_dets == NULL) {
        return (int32_t)PRO_SUBJ_ERR_BAD_ARG;
    }
    if (ctx->model_base == NULL || ctx->model_bytes != PRO_SUBJ_MODEL_EXACT_BYTES) {
        return (int32_t)PRO_SUBJ_ERR_NO_MODEL;
    }
    if (src_w == 0u || src_h == 0u || src_w > 2048u || src_h > 2048u ||
        src_stride < src_w || arena_bytes < PRO_SUBJ_ARENA_BYTES) {
        return (int32_t)PRO_SUBJ_ERR_BAD_ARG;
    }
    if (((uintptr_t)arena & 3u) != 0u) {
        return (int32_t)PRO_SUBJ_ERR_UNALIGNED;
    }
    if (max_dets == 0u || ctx->class_mask == 0u) {
        ctx->last_det_count = 0u;
        return 0;
    }

#ifdef GFX_SUBJECT_PACKED_BENCH
    mp.packed = ctx->packed;
#endif
    mp.weights = (const int8_t  *)(ctx->model_base + SUBJ_OFF_WEIGHTS);
    mp.biases  = (const int32_t *)(ctx->model_base + SUBJ_OFF_BIASES);
    mp.mults   = (const int32_t *)(ctx->model_base + SUBJ_OFF_MULTS);
    mp.shifts  = (const uint8_t *)(ctx->model_base + SUBJ_OFF_SHIFTS);

    /* Dimensions in the comments below refer to GSC1. GSCS halves hidden
     * channels and uses the same spatial sizes with a 5-channel head. */
    buf_a = (int8_t *)arena;
    buf_b = (int8_t *)(arena + PRO_SUBJ_BUF_A_BYTES);

    /* Downsample luma into buf_b. Both variants hold at least 9,216 bytes. */
    downsample_y_to_96x96(y_plane, src_w, src_h, src_stride, buf_b);

    /* Stem: buf_b (96x96x1) -> buf_a (48x48x16 = 36,864 B) */
    conv3x3_s2_stem(buf_b, buf_a, &mp);

    /* DS-1: dw buf_a -> buf_b (24x24x16 = 9,216 B); pw buf_b -> buf_a (24x24x32 = 18,432 B) */
    dw_conv3x3_i8(buf_a, 48u, 48u, k_layers[L_STEM].out_c, 2u, L_DS1_DW, &mp, buf_b);
    pw_conv1x1_i8(buf_b, 24u * 24u, L_DS1_PW, 1u, &mp, buf_a);

    /* DS-2: dw buf_a -> buf_b (12x12x32 = 4,608 B); pw buf_b -> buf_a (12x12x64 = 9,216 B) */
    dw_conv3x3_i8(buf_a, 24u, 24u, k_layers[L_DS1_PW].out_c, 2u, L_DS2_DW, &mp, buf_b);
    pw_conv1x1_i8(buf_b, 12u * 12u, L_DS2_PW, 1u, &mp, buf_a);

    /* DS-3: dw buf_a -> buf_b (6x6x64 = 2,304 B); pw buf_b -> buf_a (6x6x96 = 3,456 B) */
    dw_conv3x3_i8(buf_a, 12u, 12u, k_layers[L_DS2_PW].out_c, 2u, L_DS3_DW, &mp, buf_b);
    pw_conv1x1_i8(buf_b, 6u * 6u, L_DS3_PW, 1u, &mp, buf_a);

    /* DS-4: dw buf_a -> buf_b (6x6x96 = 3,456 B); pw buf_b -> buf_a (6x6x128 = 4,608 B) */
    dw_conv3x3_i8(buf_a, 6u, 6u, k_layers[L_DS3_PW].out_c, 1u, L_DS4_DW, &mp, buf_b);
    pw_conv1x1_i8(buf_b, 6u * 6u, L_DS4_PW, 1u, &mp, buf_a);

    /* DS-5: dw buf_a -> buf_b (6x6x128 = 4,608 B); pw buf_b -> buf_a (6x6x128 = 4,608 B) */
    dw_conv3x3_i8(buf_a, 6u, 6u, k_layers[L_DS4_PW].out_c, 1u, L_DS5_DW, &mp, buf_b);
    pw_conv1x1_i8(buf_b, 6u * 6u, L_DS5_PW, 1u, &mp, buf_a);

    /* Head: pw buf_a (6x6x128) -> buf_b (6x6x11 = 396 B), linear output */
    pw_conv1x1_i8(buf_a, 6u * 6u, L_HEAD, 0u, &mp, buf_b);

    /* buf_a is dead after L_HEAD writes buf_b; reuse it for NMS candidates (432 B). */
    count = decode_and_nms(buf_b, src_w, src_h,
                           ctx->class_mask, ctx->obj_thresh_q, ctx->nms_iou_pct,
                           (ProSubjDetection *)buf_a, out_dets, max_dets);

    ctx->frames_run++;
    ctx->last_det_count = count;
    return (int32_t)count;
}

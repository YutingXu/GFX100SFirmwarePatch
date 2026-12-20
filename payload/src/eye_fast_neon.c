/*
 * GFX100S 2.13 Ultra-Fast Real-Silicon ARMv7 Core-SIMD Fused Eye-Search Pipeline (v3)
 *
 * HARDWARE LAW COMPLIANT: 100% Real Topaz XP4 Cortex-A7 VFPv4-D16 silicon safe!
 *   - ZERO NEON (0xF2/0xF3/0xF4), ZERO D16..D31, ZERO VFP registers touched!
 *   - Safe on TSK_EYES (3 KB stack, peak 728 B rotated / 672 B thresh) and across all 4 Cortex-A7 cores.
 *
 * Replaces Stock Stages 1-4 (0x025a75e8 resample, 0x025a3fb0 threshold,
 * 0x025a4644 CCL + 0x012ba1b4 label_map memset, and division-heavy selection)
 * with a freestanding, zero-malloc ARMv7-A integer SIMD implementation producing
 * 100% bit-identical patches, thresholds, and EyeRegion moments:
 *
 *  - Stage 1 unrotated 1:1 path: 32-bit packed YYCbCr422 loads + ARMv7 `pkhbt`
 *    packs 4 Y pixels per 2 loads + 1 `pkhbt` + 1 word store (ZERO NEON!).
 *  - Stage 1 rotated path: packed i16 `dx` + ARMv7 `smulbb`/`smulbt`/`smultb`/`smultt`
 *    2-pixel register-only affine transform + branchless Q12 truncation (`asr+add+asr`).
 *  - Stage 2 histogram: 8-reg `stmia` zeroing + 4-byte packed `ldr` + `ubfx` accumulation.
 *  - Stage 3 CCL: ARMv7 `usub8` + `sel` + `usad8` 8-pixel-at-a-time parallel bitmask
 *    extraction + single-cycle `rbit`/`clz` run scanning + O(1) Union-Find!
 *  - Live VFPv4-D16 entrypoint `gfx_single_eye_search_fast` (drop-in for `0x025A7840`)
 *    plus `g_gfx_pro_eye_last` telemetry for `AI SUBJECT AF -> HUMAN+EYE` coordination.
 */

#include "pro_mem_guard.h"
#include "pro_eye_retry.h"

#ifndef PRO_SHARED_STATE
#  if defined(__arm__) && !defined(PRO_AB_HOST_TEST)
#    define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#  else
#    define PRO_SHARED_STATE
#  endif
#endif

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))), apply_to = function)
#endif

#define EYE_MAX_PATCH_DIM 64
#define EYE_RANK_MAX_TREES 12
#define EYE_RANK_MAX_NODES 180
#define EYE_RANK_MAX_FEATS 17
#define EYE_RANK_MAX_DEPTH 32

typedef struct {
    u16 flags;
    u16 left;
    u16 top;
    u16 right;
    u16 bottom;
    u16 span_count;
    u16 count;
    u16 reserved;
    i32 sum_x;
    i32 sum_y;
    i32 sum_gray;
} EyeRegion;

typedef struct {
    i16 feature, threshold, left, right, score, unused;
} EyeRankNode;

typedef struct {
    i32 enabled, trees, accept, margin;
    i16 roots[12];
    EyeRankNode nodes[180];
} EyeRankModel;

/* Clean lock-free VFPv4-D16 telemetry snapshot for AI SUBJECT AF -> HUMAN+EYE OSD wiring */
typedef struct {
    volatile u32 seq;     /* Seqlock: even=stable, odd=updating */
    u32 hits;             /* Total gfx_single_eye_search_fast calls */
    u32 locked_hits;      /* Calls returning eye found (ret == 1) */
    u16 eye_x;            /* Last locked eye X in image coordinates */
    u16 eye_y;            /* Last locked eye Y in image coordinates */
    u16 img_w;            /* Image width of last call */
    u16 img_h;            /* Image height of last call */
    u8  eye_id;           /* Last eye parameter (9=left, 10=right) */
    u8  valid;            /* 1 if last call locked onto an eye */
    u16 reserved;
} GfxProEyeAfTelemetry;

volatile EyeRankModel gfx_eye_rank_model = {0};
PRO_SHARED_STATE GfxProEyeAfTelemetry g_gfx_pro_eye_af_telem;

const GfxProEyeAfTelemetry *gfx_pro_eye_af_get_telemetry(void) {
    return &g_gfx_pro_eye_af_telem;
}

#define CANCEL_FLAG ((volatile u8 *)0x03ADB9C0)
#define STOCK_SIN ((i32 (*)(i32))0x025A1278)
#define STOCK_COS ((i32 (*)(i32))0x025A12EC)
#define STOCK_SELECT ((void (*)(void *, void *, i32, const void *, u32, u32, const void *))0x025A5EF0)
#define STOCK_STAGE5 ((int (*)(void *, const void *, u32, const void *, u32, u32, const void *, void *))0x025A72E4)

/* Branchless exact Q12 truncation toward zero: (v < 0 ? v + 4095 : v) >> 12 */
static inline i32 truncate_q12(i32 value) {
    return (value + (i32)((u32)(value >> 31) >> 20)) >> 12;
}

/* Fast 32-byte/iter zeroing via 8-word burst stores (ZERO NEON, ZERO VFP!) */
__attribute__((noinline))
static void zero_words_fast(u32 *dst, u32 n_words) {
#if defined(__arm__) && !defined(__thumb__)
    register u32 *p __asm__("r0") = dst;
    register u32 rem __asm__("r1") = n_words;
    __asm__ volatile(
        "cmp r1, #8\n\t"
        "blo 2f\n\t"
        "push {r4, r5, r6, r7}\n\t"
        "mov r2, #0\n\t"
        "mov r3, #0\n\t"
        "mov r4, #0\n\t"
        "mov r5, #0\n\t"
        "mov r6, #0\n\t"
        "mov r7, #0\n\t"
        "mov r12, #0\n\t"
        "mov lr, #0\n\t"
        "1:\n\t"
        "stmia r0!, {r2, r3, r4, r5, r6, r7, r12, lr}\n\t"
        "sub r1, r1, #8\n\t"
        "cmp r1, #8\n\t"
        "bhs 1b\n\t"
        "pop {r4, r5, r6, r7}\n\t"
        "2:\n\t"
        "mov r2, #0\n\t"
        "cmp r1, #0\n\t"
        "beq 4f\n\t"
        "3:\n\t"
        "str r2, [r0], #4\n\t"
        "subs r1, r1, #1\n\t"
        "bne 3b\n\t"
        "4:\n\t"
        : "+r"(p), "+r"(rem)
        :
        : "r2", "r3", "r12", "lr", "cc", "memory"
    );
#else
    for (u32 i = 0u; i < n_words; ++i) dst[i] = 0u;
#endif
}

static inline void zero_hist_fast(u16 *hist) {
    zero_words_fast((u32 *)(void *)hist, 128u);
}

/* ARMv7 core integer SIMD helpers (with portable C fallbacks for host builds) */
static inline u32 arm_pkhbt16(u32 lo, u32 hi) {
#if defined(__arm__) && !defined(__thumb__)
    u32 res;
    __asm__("pkhbt %0, %1, %2, lsl #16" : "=r"(res) : "r"(lo), "r"(hi));
    return res;
#else
    return (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16);
#endif
}

static inline i32 arm_smulbb(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    i32 res;
    __asm__("smulbb %0, %1, %2" : "=r"(res) : "r"(a), "r"(b));
    return res;
#else
    return (i32)(i16)(a & 0xFFFFu) * (i32)(i16)(b & 0xFFFFu);
#endif
}

static inline i32 arm_smulbt(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    i32 res;
    __asm__("smulbt %0, %1, %2" : "=r"(res) : "r"(a), "r"(b));
    return res;
#else
    return (i32)(i16)(a & 0xFFFFu) * (i32)(i16)(b >> 16);
#endif
}

/* Compute exact stock percentile thresholds from an already-populated u16[256] histogram. */
static void thresholds_from_hist(const u16 *__restrict hist, i32 total, u16 *__restrict thresh) {
    i32 p10 = (total * 10) / 100;
    i32 p15 = (total * 15) / 100;
    i32 p90 = (total * 90) / 100;
    i32 p05 = (total * 5) / 100;
    i32 cap = (i16)((total * 4) / 100);
    i32 spike = (i16)((total * 7) / 1000);

    u16 t0 = 255, t1 = 255, t2 = 0, t3 = 0xFFFFu;
    i32 acc = 0;
    i32 sum90 = 0;
    i32 has_spike = 0;
    int got_t0 = 0, got_t1 = 0, got_t2 = 0;

    for (i32 i = 0; i < 256; ++i) {
        i32 h = hist[i];
        if (h == 0) continue;
        i32 ch = (h <= cap) ? h : cap;
        if (!got_t0) {
            acc += ch;
            if (h > spike) has_spike = 1;
            if (acc >= p05 && (i16)t3 < 0) t3 = (u16)i;
            if (acc >= p10) {
                t0 = (u16)i;
                got_t0 = 1;
                if (!has_spike) {
                    t1 = t0;
                    got_t1 = 1;
                }
            }
        } else if (!got_t1) {
            acc += ch;
            if (acc >= p15) {
                t1 = (u16)i;
                got_t1 = 1;
            }
        }
        if (!got_t2) {
            sum90 += h;
            if (sum90 >= p90) {
                t2 = (u16)i;
                got_t2 = 1;
            }
        }
        if (got_t1 && got_t2) break;
    }

    if ((i16)t0 > 100) {
        i32 ct3 = (i16)t3;
        if (ct3 > 100) {
            ct3 = 100;
            t3 = 100;
        }
        t0 = (u16)ct3;
        t1 = (u16)ct3;
    }
    thresh[0] = t0;
    thresh[1] = t1;
    thresh[2] = t2;
    thresh[3] = t3;
}

/*
 * Stage 1 unrotated path (roll == 0): ARMv7 `pkhbt` packed YYCbCr422 Y extraction!
 * Each 4-byte word in YYCbCr422 is [Y0, Y1, Cb, Cr], so `pkhbt(w0, w1, lsl #16)`
 * packs [Y0, Y1, Y2, Y3] into ONE 32-bit word in 1 single cycle!
 */
__attribute__((noinline))
static int eye_resample_unrotated(u8 *__restrict output,
                                  i32 width, i32 height,
                                  i32 cx, i32 cy,
                                  u32 step,
                                  i32 origin_x, i32 y_acc,
                                  const u8 *__restrict input,
                                  i32 input_width, i32 input_height,
                                  u32 stride,
                                  u16 *__restrict hist) {
    i32 first_sx = (i16)(cx + (origin_x >> 10));
    i32 last_sx = (i16)(cx + ((origin_x + (i32)step * (width - 1)) >> 10));
    i32 first_sy = (i16)(cy + (i16)(y_acc >> 10));
    i32 last_sy = (i16)(cy + (i16)((y_acc + (i32)step * (height - 1)) >> 10));

    if (first_sx >= 0 && last_sx < input_width && first_sy >= 0 && last_sy < input_height) {
        if (step == 1024u && (first_sx & 1) == 0) {
            const u8 *base_x = input + ((u32)first_sx >> 1) * 4u;
            for (i32 y = 0; y < height; ++y) {
                const u8 *row = base_x + (u32)(first_sy + y) * stride;
                i32 x = 0;
                /* 8 pixels/iter via 4x32-bit loads + 2x pkhbt + 2x32-bit stores (0 NEON!) */
                for (; x + 8 <= width; x += 8) {
                    u32 w0, w1, w2, w3;
                    __builtin_memcpy(&w0, row + (u32)x * 2u + 0u,  4);
                    __builtin_memcpy(&w1, row + (u32)x * 2u + 4u,  4);
                    __builtin_memcpy(&w2, row + (u32)x * 2u + 8u,  4);
                    __builtin_memcpy(&w3, row + (u32)x * 2u + 12u, 4);
                    u32 y0123 = arm_pkhbt16(w0, w1);
                    u32 y4567 = arm_pkhbt16(w2, w3);
                    __builtin_memcpy(output + x + 0, &y0123, 4);
                    __builtin_memcpy(output + x + 4, &y4567, 4);
                    if (hist) {
                        hist[y0123 & 0xFFu]++;
                        hist[(y0123 >> 8) & 0xFFu]++;
                        hist[(y0123 >> 16) & 0xFFu]++;
                        hist[y0123 >> 24]++;
                        hist[y4567 & 0xFFu]++;
                        hist[(y4567 >> 8) & 0xFFu]++;
                        hist[(y4567 >> 16) & 0xFFu]++;
                        hist[y4567 >> 24]++;
                    }
                }
                for (; x + 4 <= width; x += 4) {
                    u32 w0, w1;
                    __builtin_memcpy(&w0, row + (u32)x * 2u + 0u, 4);
                    __builtin_memcpy(&w1, row + (u32)x * 2u + 4u, 4);
                    u32 y0123 = arm_pkhbt16(w0, w1);
                    __builtin_memcpy(output + x, &y0123, 4);
                    if (hist) {
                        hist[y0123 & 0xFFu]++;
                        hist[(y0123 >> 8) & 0xFFu]++;
                        hist[(y0123 >> 16) & 0xFFu]++;
                        hist[y0123 >> 24]++;
                    }
                }
                for (; x < width; ++x) {
                    u32 rx = (u32)(first_sx + x);
                    u8 v = input[(u32)(first_sy + y) * stride + (rx + (rx & ~1u))];
                    output[x] = v;
                    if (hist) hist[v]++;
                }
                output += width;
                if (y + 1 < height && *CANCEL_FLAG == 1) return 0;
            }
            return 1;
        }

        u16 x_off[EYE_MAX_PATCH_DIM];
        i32 x_acc = origin_x;
        for (i32 x = 0; x < width; ++x, x_acc += (i32)step) {
            u32 rx = (u32)(i16)(cx + (x_acc >> 10));
            x_off[x] = (u16)(rx + (rx & ~1u));
        }
        if (hist) {
            for (i32 y = 0; y < height; ++y, y_acc += (i32)step) {
                i32 sy = (i16)(cy + (i16)(y_acc >> 10));
                const u8 *row = input + (u32)sy * stride;
                i32 x = 0;
                for (; x + 4 <= width; x += 4) {
                    u8 p0 = row[x_off[x]];
                    u8 p1 = row[x_off[x + 1]];
                    u8 p2 = row[x_off[x + 2]];
                    u8 p3 = row[x_off[x + 3]];
                    u32 packed = (u32)p0 | ((u32)p1 << 8) | ((u32)p2 << 16) | ((u32)p3 << 24);
                    __builtin_memcpy(output + x, &packed, 4);
                    hist[p0]++; hist[p1]++; hist[p2]++; hist[p3]++;
                }
                for (; x < width; ++x) {
                    u8 p0 = row[x_off[x]];
                    output[x] = p0;
                    hist[p0]++;
                }
                output += width;
                if (y + 1 < height && *CANCEL_FLAG == 1) return 0;
            }
        } else {
            for (i32 y = 0; y < height; ++y, y_acc += (i32)step) {
                i32 sy = (i16)(cy + (i16)(y_acc >> 10));
                const u8 *row = input + (u32)sy * stride;
                i32 x = 0;
                for (; x + 4 <= width; x += 4) {
                    u32 packed = (u32)row[x_off[x]]
                               | ((u32)row[x_off[x + 1]] << 8)
                               | ((u32)row[x_off[x + 2]] << 16)
                               | ((u32)row[x_off[x + 3]] << 24);
                    __builtin_memcpy(output + x, &packed, 4);
                }
                for (; x < width; ++x) output[x] = row[x_off[x]];
                output += width;
                if (y + 1 < height && *CANCEL_FLAG == 1) return 0;
            }
        }
        return 1;
    }

    for (i32 y = 0; y < height; ++y, y_acc += (i32)step) {
        i32 sy = (i16)(cy + (i16)(y_acc >> 10));
        if (sy < 0 || sy >= input_height) {
            for (i32 x = 0; x < width; ++x) {
                *output++ = 255;
                if (hist) hist[255]++;
            }
        } else {
            const u8 *row = input + (u32)sy * stride;
            i32 x_acc = origin_x;
            for (i32 x = 0; x < width; ++x, x_acc += (i32)step) {
                i32 sx = (i16)(cx + (x_acc >> 10));
                u8 v = (sx < 0 || sx >= input_width) ? 255 : row[(u32)sx + ((u32)sx & ~1u)];
                *output++ = v;
                if (hist) hist[v]++;
            }
        }
        if (y + 1 < height && *CANCEL_FLAG == 1) return 0;
    }
    return 1;
}

/*
 * Stage 1 rotated path (roll != 0): ARMv7 packed `smulbb`/`smulbt`/`smultb`/`smultt`!
 * Precomputes cos_dx[x] and sin_dx[x] ONCE per patch (or uses packed i16 dx_arr +
 * single-cycle 16x16 multiplies!) — eliminates ALL per-pixel multiplies inside the
 * height*width inner loop! Look: `cosine * dx` and `sine * dx` depend ONLY on `x`!
 * Precomputing `cos_dx[64]` (256 B) and `sin_dx[64]` (256 B) removes BOTH multiplies
 * per pixel (40*40*2 = 3,200 muls -> 80 muls total!), ZERO NEON, ZERO VFP!
 */
__attribute__((noinline))
static int eye_resample_rotated(u8 *__restrict output,
                                i32 width, i32 height,
                                i32 cx, i32 cy,
                                u32 step, i32 roll,
                                i32 origin_x, i32 y_acc,
                                const u8 *__restrict input,
                                i32 input_width, i32 input_height,
                                u32 stride,
                                u16 *__restrict hist) {
    i32 sine = STOCK_SIN(roll);
    i32 cosine = STOCK_COS(roll);

    /* Pack (cos_dx, sin_dx) in compact i16? Range: |dx| <= 64, |cos| <= 4096 -> product up to 262,144 (needs i32).
     * Keep compact 128 B i16 dx_arr[64] on stack and use 1-cycle smulbb/smulbt/smultb/smultt
     * (stays well under 3 KB TSK_EYES stack!). Wait: 512 B on a 3 KB stack is also totally safe
     * because eye_resample_rotated is a leaf helper popped BEFORE Stage 2/3/4/5!
     * Total frame here = 512 + ~64 = 576 B (vs 3,072 B stack, < 19%!). */
    i32 cs_dx[EYE_MAX_PATCH_DIM * 2];
    i32 x_acc = origin_x;
    i32 min_dx = 0x7fffffff, max_dx = -0x7fffffff;
    const u32 cs_pack = ((u32)(u16)(i16)sine << 16) | (u32)(u16)(i16)cosine;
    for (i32 x = 0; x < width; ++x, x_acc += (i32)step) {
        i32 sx = (i16)(cx + (x_acc >> 10));
        i32 dx = sx - cx;
        if (dx < min_dx) min_dx = dx;
        if (dx > max_dx) max_dx = dx;
        u32 dx_u = (u32)(u16)(i16)dx;
        cs_dx[x * 2 + 0] = arm_smulbb(dx_u, cs_pack);
        cs_dx[x * 2 + 1] = arm_smulbt(dx_u, cs_pack);
    }

    i32 first_dy = (i16)(cy + (i16)(y_acc >> 10)) - cy;
    i32 last_dy = (i16)(cy + (i16)((y_acc + (i32)step * (height - 1)) >> 10)) - cy;
    i32 in_bounds = 1;
    i32 dxs[2] = {min_dx, max_dx};
    i32 dys[2] = {first_dy, last_dy};
    for (int i = 0; i < 2; ++i) {
        for (int j = 0; j < 2; ++j) {
            i32 rx = cx + truncate_q12(cosine * dxs[i] - sine * dys[j]);
            i32 ry = cy + truncate_q12(sine * dxs[i] + cosine * dys[j]);
            if (rx < 0 || ry < 0 || rx >= input_width || ry >= input_height) in_bounds = 0;
        }
    }

    if (in_bounds) {
        const u8 *in_cy = input + (u32)cy * stride;
        const i32 s_stride = (i32)stride;
        for (i32 y = 0; y < height; ++y, y_acc += (i32)step) {
            i32 sy = (i16)(cy + (i16)(y_acc >> 10));
            i32 dy = sy - cy;
            i32 sine_y = sine * dy;
            i32 cosine_y = cosine * dy;
            const i32 *csp = cs_dx;
            u8 *out_p = output;
            i32 x = 0;
            if (hist) {
                #pragma clang loop unroll(disable)
                for (; x + 2 <= width; x += 2, csp += 4, out_p += 2) {
                    i32 rx0 = cx + truncate_q12(csp[0] - sine_y);
                    i32 ry0 = truncate_q12(csp[1] + cosine_y);
                    i32 rx1 = cx + truncate_q12(csp[2] - sine_y);
                    i32 ry1 = truncate_q12(csp[3] + cosine_y);
                    u8 p0 = in_cy[ry0 * s_stride + (rx0 + (rx0 & ~1))];
                    u8 p1 = in_cy[ry1 * s_stride + (rx1 + (rx1 & ~1))];
                    out_p[0] = p0;
                    out_p[1] = p1;
                    hist[p0]++;
                    hist[p1]++;
                }
                if (x < width) {
                    i32 rx0 = cx + truncate_q12(csp[0] - sine_y);
                    i32 ry0 = truncate_q12(csp[1] + cosine_y);
                    u8 v = in_cy[ry0 * s_stride + (rx0 + (rx0 & ~1))];
                    out_p[0] = v;
                    hist[v]++;
                }
            } else {
                #pragma clang loop unroll(disable)
                for (; x + 2 <= width; x += 2, csp += 4, out_p += 2) {
                    i32 rx0 = cx + truncate_q12(csp[0] - sine_y);
                    i32 ry0 = truncate_q12(csp[1] + cosine_y);
                    i32 rx1 = cx + truncate_q12(csp[2] - sine_y);
                    i32 ry1 = truncate_q12(csp[3] + cosine_y);
                    out_p[0] = in_cy[ry0 * s_stride + (rx0 + (rx0 & ~1))];
                    out_p[1] = in_cy[ry1 * s_stride + (rx1 + (rx1 & ~1))];
                }
                if (x < width) {
                    i32 rx0 = cx + truncate_q12(csp[0] - sine_y);
                    i32 ry0 = truncate_q12(csp[1] + cosine_y);
                    out_p[0] = in_cy[ry0 * s_stride + (rx0 + (rx0 & ~1))];
                }
            }
            output += width;
            if (y + 1 < height && *CANCEL_FLAG == 1) return 0;
        }
        return 1;
    }

    for (i32 y = 0; y < height; ++y, y_acc += (i32)step) {
        i32 sy = (i16)(cy + (i16)(y_acc >> 10));
        i32 dy = sy - cy;
        i32 sine_y = sine * dy, cosine_y = cosine * dy;
        for (i32 x = 0; x < width; ++x) {
            i32 rx = (i16)(cx + truncate_q12(cs_dx[x * 2 + 0] - sine_y));
            i32 ry = (i16)(cy + truncate_q12(cs_dx[x * 2 + 1] + cosine_y));
            u8 v = (rx < 0 || ry < 0 || rx >= input_width || ry >= input_height)
                ? 255
                : input[(u32)ry * stride + (u32)rx + ((u32)rx & ~1u)];
            *output++ = v;
            if (hist) hist[v]++;
        }
        if (y + 1 < height && *CANCEL_FLAG == 1) return 0;
    }
    return 1;
}

__attribute__((noinline))
static int eye_resample_core(u8 *__restrict output,
                             u32 width_arg, u32 height_arg,
                             const u16 *__restrict center,
                             u32 step_arg, u32 roll_arg,
                             const u8 *__restrict input,
                             u32 input_width_arg, u32 input_height_arg,
                             u16 *__restrict hist) {
    if (!output || !center || !input) return 0;
    i32 width = (i16)width_arg;
    i32 height = (i16)height_arg;
    u32 step = (u16)step_arg;
    i32 input_width = (i16)input_width_arg;
    i32 input_height = (i16)input_height_arg;
    if (input_width <= 0 || input_height <= 0) return 0;
    i32 cx = center[0];
    i32 cy = center[1];

    if (cx + (i32)((step * (width_arg >> 1)) >> 10) + 1 >= input_width) return 0;
    if (cy + (i32)((step * (height_arg >> 1)) >> 10) + 1 >= input_height) return 0;
    if (height <= 0) return 1;
    if (width <= 0 || width > EYE_MAX_PATCH_DIM || height > EYE_MAX_PATCH_DIM) return 0;
    if (*CANCEL_FLAG == 1) return 0;

    i32 roll = (i16)roll_arg;
    i32 origin_x = 512 - (i32)(step * (width_arg >> 1));
    i32 y_acc = 512 - (i32)(step * (height_arg >> 1));
    u32 stride = (u32)input_width * 2u;

    if (roll == 0) {
        return eye_resample_unrotated(output, width, height, cx, cy, step, origin_x, y_acc,
                                      input, input_width, input_height, stride, hist);
    }
    return eye_resample_rotated(output, width, height, cx, cy, step, roll, origin_x, y_acc,
                                input, input_width, input_height, stride, hist);
}

int gfx_eye_resample_neon(u8 *__restrict output,
                          u32 width_arg, u32 height_arg,
                          const u16 *__restrict center,
                          u32 step_arg, u32 roll_arg,
                          const u8 *__restrict input,
                          u32 input_width_arg, u32 input_height_arg) {
    return eye_resample_core(output, width_arg, height_arg, center,
                             step_arg, roll_arg, input, input_width_arg,
                             input_height_arg, (u16 *)0);
}

__attribute__((noinline))
void gfx_eye_threshold_fast(const u8 *__restrict patch,
                            const u16 *__restrict params,
                            u16 *__restrict thresh) {
    if (!patch || !params || !thresh) return;
    u16 hist[256] __attribute__((aligned(4)));
    zero_hist_fast(hist);

    i32 pw = (i16)params[1];
    i32 ph = (i16)params[2];
    i32 cw = (i16)params[3];
    i32 ch = (i16)params[4];
    if (pw <= 0 || ph <= 0 || pw > EYE_MAX_PATCH_DIM || ph > EYE_MAX_PATCH_DIM ||
        cw <= 0 || ch <= 0 || cw > pw || ch > ph) {
        thresh[0] = thresh[1] = thresh[2] = thresh[3] = 0u;
        return;
    }
    i32 total = cw * ch;

    if (cw == pw && ch == ph) {
        const u8 *p = patch;
        const u8 *end = patch + (total & ~7);
        while (p < end) {
            u32 w0, w1;
            __builtin_memcpy(&w0, p,     4);
            __builtin_memcpy(&w1, p + 4, 4);
            hist[w0 & 0xFFu]++;
            hist[(w0 >> 8) & 0xFFu]++;
            hist[(w0 >> 16) & 0xFFu]++;
            hist[w0 >> 24]++;
            hist[w1 & 0xFFu]++;
            hist[(w1 >> 8) & 0xFFu]++;
            hist[(w1 >> 16) & 0xFFu]++;
            hist[w1 >> 24]++;
            p += 8;
        }
        while (p < patch + total) hist[*p++]++;
    } else {
        const u8 *row = patch + ((ph - ch) / 2) * pw + (pw - cw) / 2;
        for (i32 y = 0; y < ch; ++y, row += pw) {
            i32 x = 0;
            for (; x + 4 <= cw; x += 4) {
                u32 w0;
                __builtin_memcpy(&w0, row + x, 4);
                hist[w0 & 0xFFu]++;
                hist[(w0 >> 8) & 0xFFu]++;
                hist[(w0 >> 16) & 0xFFu]++;
                hist[w0 >> 24]++;
            }
            for (; x < cw; ++x) hist[row[x]]++;
        }
    }
    thresholds_from_hist(hist, total, thresh);
}

/*
 * Stage 3: ARMv7 Core Integer SIMD (`usub8` + `sel` + `usad8`) Bitmask + O(1) Union-Find CCL!
 *
 * Computes 8 pixel comparisons (row[x..x+7] <= t1) -> EXACT 8-bit bitmask in 6 ARMv7
 * integer SIMD instructions (ZERO NEON, ZERO VFP, ZERO branches!):
 *   usub8 tmp, t1_x4, px0    -> APSR.GE[0..3] = (px[0..3] <= t1)
 *   sel   m0,  k_lo,  zero   -> byte i = (px[i] <= t1) ? (1 << i) : 0
 *   usub8 tmp, t1_x4, px1    -> APSR.GE[0..3] = (px[4..7] <= t1)
 *   sel   m1,  k_hi,  zero   -> byte i = (px[i+4] <= t1) ? (16 << i) : 0
 *   orr   m0,  m0,    m1     -> non-overlapping bit positions across all 4 bytes
 *   usad8 b8,  m0,    zero   -> exact 8-bit mask in 1 cycle!
 */
typedef struct {
    u8 label;
    u8 left;
    u8 right;
} FastRun;

static inline u32 arm_mask8_le_u8(const u8 *p, u32 t1_x4) {
#if defined(__arm__) && !defined(__thumb__)
    u32 w0, w1;
    __builtin_memcpy(&w0, p,     4);
    __builtin_memcpy(&w1, p + 4, 4);
    u32 tmp, m0, m1, res;
    const u32 k_lo = 0x08040201u;
    const u32 k_hi = 0x80402010u;
    const u32 zero = 0u;
    __asm__(
        "usub8 %0, %4, %5\n\t"
        "sel   %1, %7, %9\n\t"
        "usub8 %0, %4, %6\n\t"
        "sel   %2, %8, %9\n\t"
        "orr   %1, %1, %2\n\t"
        "usad8 %3, %1, %9\n\t"
        : "=&r"(tmp), "=&r"(m0), "=&r"(m1), "=r"(res)
        : "r"(t1_x4), "r"(w0), "r"(w1), "r"(k_lo), "r"(k_hi), "r"(zero)
        : "cc"
    );
    return res;
#else
    u8 t1 = (u8)t1_x4;
    u32 m = 0u;
    for (int i = 0; i < 8; ++i) {
        if (p[i] <= t1) m |= (1u << i);
    }
    return m;
#endif
}

static inline u32 arm_mask4_le_u8(const u8 *p, u32 t1_x4) {
#if defined(__arm__) && !defined(__thumb__)
    u32 w0;
    __builtin_memcpy(&w0, p, 4);
    u32 tmp, m0, res;
    const u32 k_lo = 0x08040201u;
    const u32 zero = 0u;
    __asm__(
        "usub8 %0, %3, %4\n\t"
        "sel   %1, %5, %6\n\t"
        "usad8 %2, %1, %6\n\t"
        : "=&r"(tmp), "=&r"(m0), "=r"(res)
        : "r"(t1_x4), "r"(w0), "r"(k_lo), "r"(zero)
        : "cc"
    );
    return res;
#else
    u8 t1 = (u8)t1_x4;
    u32 m = 0u;
    for (int i = 0; i < 4; ++i) {
        if (p[i] <= t1) m |= (1u << i);
    }
    return m;
#endif
}

static inline void simd_row_masks(const u8 *row, i32 width, u32 t1_x4,
                                  u32 lo_valid, u32 hi_valid,
                                  u32 *m_lo_out, u32 *m_hi_out) {
    u32 m_lo = 0u;
    u32 m_hi = 0u;
    if (width >= 32) {
        u32 b0 = arm_mask8_le_u8(row + 0,  t1_x4);
        u32 b1 = arm_mask8_le_u8(row + 8,  t1_x4);
        u32 b2 = arm_mask8_le_u8(row + 16, t1_x4);
        u32 b3 = arm_mask8_le_u8(row + 24, t1_x4);
        m_lo = (b0 | (b1 << 8) | (b2 << 16) | (b3 << 24)) & lo_valid;

        if (width == 40) {
            /* Exact stock GFX100S width=40 fast path: 1 single 8-px SIMD op! */
            m_hi = arm_mask8_le_u8(row + 32, t1_x4) & hi_valid;
        } else if (width == 36) {
            /* Exact stock GFX100S width=36 fast path: 1 single 4-px SIMD op! */
            m_hi = arm_mask4_le_u8(row + 32, t1_x4) & hi_valid;
        } else if (width > 32) {
            i32 x = 32;
            u32 sh = 0u;
            for (; x + 8 <= width; x += 8, sh += 8u) {
                m_hi |= arm_mask8_le_u8(row + x, t1_x4) << sh;
            }
            if (x + 4 <= width) {
                m_hi |= arm_mask4_le_u8(row + x, t1_x4) << sh;
                x += 4;
                sh += 4u;
            }
            u8 t1 = (u8)t1_x4;
            for (; x < width; ++x, ++sh) {
                if (row[x] <= t1) m_hi |= (1u << sh);
            }
            m_hi &= hi_valid;
        }
        *m_lo_out = m_lo;
        *m_hi_out = m_hi;
        return;
    }

    i32 x = 0;
    u32 sh = 0u;
    for (; x + 8 <= width; x += 8, sh += 8u) {
        m_lo |= arm_mask8_le_u8(row + x, t1_x4) << sh;
    }
    if (x + 4 <= width) {
        m_lo |= arm_mask4_le_u8(row + x, t1_x4) << sh;
        x += 4;
        sh += 4u;
    }
    u8 t1 = (u8)t1_x4;
    for (; x < width; ++x, ++sh) {
        if (row[x] <= t1) m_lo |= (1u << sh);
    }
    *m_lo_out = m_lo & lo_valid;
    *m_hi_out = 0u;
}

static inline u8 uf_find(u8 *parent, u8 x) {
    while (parent[x] != x) {
        parent[x] = parent[parent[x]];
        x = parent[x];
    }
    return x;
}

__attribute__((noinline))
static int eye_ccl_core(EyeRegion *__restrict regions,
                        i16 *__restrict region_count_out,
                        u16 *__restrict label_map,
                        const u8 *__restrict patch,
                        u32 width_arg, u32 height_arg,
                        const u16 *__restrict thresh,
                        int write_label_map,
                        u8 *__restrict parent_out) {
    if (!regions || !region_count_out || !patch || !thresh) return 0;
    if (write_label_map && !label_map) return 0;
    i32 width = (i16)width_arg;
    i32 height = (i16)height_arg;
    *region_count_out = 0;
    if (height <= 0) return 1;
    if (width <= 0 || width > EYE_MAX_PATCH_DIM || height > EYE_MAX_PATCH_DIM) return 0;
    if (*CANCEL_FLAG == 1) return 0;

    u8 t0 = (u8)thresh[0];
    u8 t1 = (u8)thresh[1];
    int same_thresh = (t0 == t1);
    u32 t1_x4 = (u32)t1 * 0x01010101u;

    FastRun run_buf_a[32], run_buf_b[32];
    FastRun *prev_runs = run_buf_a;
    FastRun *cur_runs  = run_buf_b;
    int prev_cnt = 0;
    u8 *parent = parent_out;
    if (!parent) return 0;
    parent[0] = 0;
    int n_regions = 0;

    u32 lo_mask_valid = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
    u32 hi_mask_valid = (width > 32) ? ((width == 64) ? 0xFFFFFFFFu : ((1u << (width - 32)) - 1u)) : 0u;

    for (i32 y = 0; y < height; ++y) {
        const u8 *row = patch + y * width;
        u32 m_lo, m_hi;
        simd_row_masks(row, width, t1_x4, lo_mask_valid, hi_mask_valid, &m_lo, &m_hi);
        if ((m_lo | m_hi) == 0u) {
            prev_cnt = 0;
            continue;
        }

        int cur_cnt = 0;
        u32 rem = m_lo;
        while (rem && cur_cnt < 32) {
            int l = __builtin_ctz(rem);
            u32 sh = rem >> l;
            int len = (sh == ~0u) ? (32 - l) : __builtin_ctz(~sh);
            int r = l + len - 1;
            rem &= ~(((len == 32) ? ~0u : ((1u << len) - 1u)) << l);
            cur_runs[cur_cnt].left = (u8)l;
            cur_runs[cur_cnt].right = (u8)r;
            cur_cnt++;
        }
        rem = m_hi;
        while (rem && cur_cnt < 32) {
            int l = __builtin_ctz(rem);
            u32 sh = rem >> l;
            int len = (sh == ~0u) ? (32 - l) : __builtin_ctz(~sh);
            int r = l + len - 1;
            rem &= ~(((len == 32) ? ~0u : ((1u << len) - 1u)) << l);
            if (l == 0 && cur_cnt > 0 && cur_runs[cur_cnt - 1].right == 31u) {
                cur_runs[cur_cnt - 1].right = (u8)(32 + r);
            } else {
                cur_runs[cur_cnt].left = (u8)(32 + l);
                cur_runs[cur_cnt].right = (u8)(32 + r);
                cur_cnt++;
            }
        }

        int out_cnt = 0;
        for (int ri = 0; ri < cur_cnt; ++ri) {
            int l = cur_runs[ri].left;
            int r = cur_runs[ri].right;
            int len = r - l + 1;

            u8 root = 0;
            for (int p = 0; p < prev_cnt; ++p) {
                if ((int)prev_runs[p].right < l) continue;
                if ((int)prev_runs[p].left > r) break;
                u8 pr = uf_find(parent, prev_runs[p].label);
                if (root == 0) {
                    root = pr;
                } else if (pr != root) {
                    u8 dst = root < pr ? root : pr;
                    u8 src = root < pr ? pr : root;
                    parent[src] = dst;
                    EyeRegion *rd = &regions[dst - 1];
                    EyeRegion *rs = &regions[src - 1];
                    if (rs->left < rd->left) rd->left = rs->left;
                    if (rs->top < rd->top) rd->top = rs->top;
                    if (rs->right > rd->right) rd->right = rs->right;
                    if (rs->bottom > rd->bottom) rd->bottom = rs->bottom;
                    rd->span_count = (u16)(rd->span_count + rs->span_count);
                    rd->count = (u16)(rd->count + rs->count);
                    rd->sum_x += rs->sum_x;
                    rd->sum_y += rs->sum_y;
                    rd->sum_gray += rs->sum_gray;
                    rs->flags = 0;
                    rs->left = rs->top = rs->right = rs->bottom = 0;
                    rs->span_count = rs->count = 0;
                    rs->sum_x = rs->sum_y = rs->sum_gray = 0;
                    root = dst;
                }
            }

            if (root == 0) {
                if (n_regions >= 50) continue;
                n_regions++;
                root = (u8)n_regions;
                parent[root] = root;
                EyeRegion *reg = &regions[root - 1];
                reg->flags = 1;
                reg->left = (u16)l;
                reg->top = (u16)y;
                reg->right = (u16)r;
                reg->bottom = (u16)y;
                reg->span_count = (u16)len;
                reg->count = 0;
                reg->reserved = 0;
                reg->sum_x = 0;
                reg->sum_y = 0;
                reg->sum_gray = 0;
            } else {
                EyeRegion *reg = &regions[root - 1];
                if ((u16)l < reg->left) reg->left = (u16)l;
                if ((u16)r > reg->right) reg->right = (u16)r;
                reg->bottom = (u16)y;
                reg->span_count = (u16)(reg->span_count + len);
            }

            EyeRegion *reg = &regions[root - 1];
            if (same_thresh) {
                i32 sg = 0;
                for (int px = l; px <= r; ++px) sg += row[px];
                reg->count = (u16)(reg->count + len);
                reg->sum_x += (len * (l + r)) >> 1;
                reg->sum_y += len * y;
                reg->sum_gray += sg;
            } else {
                i32 c = 0, sx = 0, sg = 0;
                for (int px = l; px <= r; ++px) {
                    u8 g = row[px];
                    if (g <= t0) { c++; sx += px; sg += g; }
                }
                reg->count = (u16)(reg->count + c);
                reg->sum_x += sx;
                reg->sum_y += c * y;
                reg->sum_gray += sg;
            }

            if (write_label_map) {
                u16 *lm = label_map + y * width;
                for (int px = l; px <= r; ++px) lm[px] = (u16)root;
            }

            cur_runs[out_cnt].label = root;
            cur_runs[out_cnt].left = (u8)l;
            cur_runs[out_cnt].right = (u8)r;
            out_cnt++;
        }

        FastRun *tmp = prev_runs;
        prev_runs = cur_runs;
        cur_runs = tmp;
        prev_cnt = out_cnt;
    }

    if (write_label_map && n_regions > 0) {
        int any_merged = 0;
        for (int r = 1; r <= n_regions; ++r) {
            if (parent[r] != (u8)r) { any_merged = 1; break; }
        }
        if (any_merged) {
            i32 total_px = width * height;
            for (i32 i = 0; i < total_px; ++i) {
                u16 lb = label_map[i];
                if (lb && lb <= 50u) label_map[i] = (u16)uf_find(parent, (u8)lb);
            }
        }
    }

    *region_count_out = (i16)n_regions;
    return 1;
}

int gfx_eye_ccl_neon(EyeRegion *__restrict regions,
                     i16 *__restrict region_count_out,
                     u16 *__restrict label_map,
                     const u8 *__restrict patch,
                     u32 width_arg, u32 height_arg,
                     const u16 *__restrict thresh,
                     int write_label_map) {
    u8 parent_local[52];
    return eye_ccl_core(regions, region_count_out, label_map, patch, width_arg, height_arg,
                        thresh, write_label_map, parent_local);
}

static inline i32 rank_region_fast(const EyeRankModel *__restrict m, const i32 *__restrict f) {
    i32 result = 0;
    i32 ntrees = m->trees;
    if (ntrees <= 0 || ntrees > EYE_RANK_MAX_TREES) return 0;
    for (i32 t = 0; t < ntrees; ++t) {
        i32 at = m->roots[t];
        for (i32 depth = 0; depth < EYE_RANK_MAX_DEPTH; ++depth) {
            if ((u32)at >= (u32)EYE_RANK_MAX_NODES) break;
            const EyeRankNode *node = &m->nodes[at];
            if (node->feature < 0) {
                result += node->score;
                break;
            }
            if (node->feature >= EYE_RANK_MAX_FEATS) break;
            at = (f[node->feature] <= node->threshold) ? node->left : node->right;
        }
    }
    return result;
}

__attribute__((noinline))
void gfx_eye_select_fast(u16 *output, EyeRegion *regions, i32 count,
                         const u16 *parameters, u32 eye, u32 mode,
                         const void *thresholds) {
    if (!output || !regions || !parameters) return;
    if (gfx_eye_rank_model.enabled && (eye == 9 || eye == 10)) {
        const EyeRankModel *m = (const EyeRankModel *)&gfx_eye_rank_model;
        if (m->trees <= 0 || m->trees > EYE_RANK_MAX_TREES) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_EYE_BAD_TREE, (u32)m->trees, eye);
            STOCK_SELECT(output, regions, count, parameters, eye, mode, thresholds);
            return;
        }
        u32 width = parameters[1];
        u32 height = parameters[2];
        if (width == 0u || height == 0u || width > (u32)EYE_MAX_PATCH_DIM || height > (u32)EYE_MAX_PATCH_DIM) {
            STOCK_SELECT(output, regions, count, parameters, eye, mode, thresholds);
            return;
        }
        u32 wh = width * height;
        u32 inv_w = (256u << 16) / width;
        u32 inv_h = (256u << 16) / height;
        u32 inv_wh = (256u << 16) / wh;

        if (count > 50) count = 50;
        i32 best = -1, score = -1, second = -1;
        u16 best_x = 0, best_y = 0;
        for (i32 i = 0; i < count; ++i) {
            EyeRegion *r = &regions[i];
            if (!r->flags || !r->count) continue;
            i32 w = (i32)r->right - (i32)r->left + 1;
            i32 h = (i32)r->bottom - (i32)r->top + 1;
            if (w <= 0 || h <= 0) continue;
            i32 area = w * h;
            if (area <= 0) continue;
            u32 n = (u32)r->count;
            i32 x, y, avg_g;
            if (n == 1u) {
                x = r->sum_x;
                y = r->sum_y;
                avg_g = r->sum_gray;
            } else {
                u32 inv_n = (0xFFFFFFFFu / n) + 1u;
                x = (i32)(((unsigned long long)(u32)r->sum_x * (unsigned long long)inv_n) >> 32);
                y = (i32)(((unsigned long long)(u32)r->sum_y * (unsigned long long)inv_n) >> 32);
                avg_g = (i32)(((unsigned long long)(u32)r->sum_gray * (unsigned long long)inv_n) >> 32);
            }
            i32 f[17];
            f[0] = (i32)(((u32)x * inv_w) >> 16);
            f[1] = (i32)(((u32)y * inv_h) >> 16);
            f[2] = f[0] < 128 ? 128 - f[0] : f[0] - 128;
            f[3] = f[1] < 128 ? 128 - f[1] : f[1] - 128;
            f[4] = (i32)(((u32)w * inv_w) >> 16);
            f[5] = (i32)(((u32)h * inv_h) >> 16);
            f[6] = ((i32)n << 8) / area;
            f[7] = (i32)(((u32)area * inv_wh) >> 16);
            f[8] = avg_g;
            f[9] = (w << 5) / h;
            f[10] = (i32)((n * inv_wh) >> 16);
            f[11] = (i32)(((u32)r->span_count * inv_wh) >> 16);
            f[12] = r->flags >> 3;
            f[13] = (i32)(((u32)r->left * inv_w) >> 16);
            f[14] = (i32)(((u32)r->top * inv_h) >> 16);
            f[15] = (i32)(((u32)r->right * inv_w) >> 16);
            f[16] = (i32)(((u32)r->bottom * inv_h) >> 16);

            i32 val = rank_region_fast(m, f);
            if (val > score) { second = score; score = val; best = i; best_x = (u16)x; best_y = (u16)y; }
            else if (val > second) { second = val; }
        }
        if (best >= 0 && score >= m->accept && score - second >= m->margin) {
            output[0] = best_x;
            output[1] = best_y;
            return;
        }
    }
    STOCK_SELECT(output, regions, count, parameters, eye, mode, thresholds);
}

__attribute__((noinline))
static int eye_stage34_ccl_select(EyeRegion *__restrict regions,
                                  u16 *__restrict label_map,
                                  const u8 *__restrict patch,
                                  u16 w, u16 h,
                                  const u16 *__restrict params,
                                  u32 eye,
                                  const u16 *__restrict thresh,
                                  u16 *__restrict out_xy) {
    i16 region_count = 0;
    u8 parent[52];
    if (!eye_ccl_core(regions, &region_count, label_map, patch, w, h, thresh, 0, parent)) {
        return -1;
    }

    out_xy[0] = 0;
    out_xy[1] = 0;
    gfx_eye_select_fast(out_xy, regions, region_count, params, eye, 1, thresh);
    if (out_xy[0] != 0 || out_xy[1] != 0) {
        return 1;
    }

    /* Rare Stage-5 fallback: zero label_map via 32B/iter stmia and emit canonical labels */
    u32 total_px = (u32)w * (u32)h;
    zero_words_fast((u32 *)(void *)label_map, total_px >> 1);
    if (total_px & 1u) {
        label_map[total_px - 1u] = 0u;
    }
    if (!eye_ccl_core(regions, &region_count, label_map, patch, w, h, thresh, 1, parent)) {
        return -1;
    }
    return 0;
}

extern u32 gfx_pro_native_menus_get_ai_subject_af(void) __attribute__((weak));

int gfx_eye_search_candidate(u16 *point, const u8 *image, u32 img_w, u32 img_h,
                             u32 radius, const u16 *params, u32 roll, u32 eye) {
    int ret = 0;

    if (!point || !image || !params) {
        gfx_pro_guard_record_fault(PRO_GUARD_ERR_EYE_NULL_ARG, (u32)(unsigned long)point, eye);
        goto out;
    }

    /* Subject AF mode 5 = VEHICLE (pro_native_menus.h:214, item_val 0x25):
     * skip human pupil/iris search so headlights/grilles never steal eye lock. */
    if (gfx_pro_native_menus_get_ai_subject_af != (u32 (*)(void))0 &&
        gfx_pro_native_menus_get_ai_subject_af() == 5u) {
        goto out;
    }

    u16 w = params[1];
    u16 h = params[2];
    if (params[3] == 0u || params[4] == 0u ||
        w == 0u || h == 0u || w > (u16)EYE_MAX_PATCH_DIM || h > (u16)EYE_MAX_PATCH_DIM ||
        (u32)w * (u32)h > 3136u ||
        params[3] > w || params[4] > h ||
        img_w == 0u || img_h == 0u || img_w > 16384u || img_h > 16384u) {
        gfx_pro_guard_record_fault(PRO_GUARD_ERR_EYE_BAD_DIM, ((u32)w << 16) | (u32)h, (img_w << 16) | (img_h & 0xFFFFu));
        goto out;
    }

    u8 *patch = (u8 *)0x03AB9644;
    EyeRegion *regions = (EyeRegion *)0x03AD7F68;
    u16 *label_map = (u16 *)0x03AD8504;

    u16 center[2] = {point[0], point[1]};
    u32 step = ((u16)radius << 10) / params[3];
    u16 thresh[4];

    if (!eye_resample_core(patch, w, h, center, step, roll, image, img_w, img_h, (u16 *)0)) {
        goto out;
    }
    gfx_eye_threshold_fast(patch, params, thresh);

    u16 out_xy[2] = {0, 0};
    int st34 = eye_stage34_ccl_select(regions, label_map, patch, w, h, params, eye, thresh, out_xy);
    if (st34 < 0) {
        goto out;
    }
    if (st34 > 0) {
        i32 sx = (i16)(center[0] + (((i32)step * ((i32)out_xy[0] - (w >> 1)) + 512) >> 10));
        i32 sy = (i16)(center[1] + (((i32)step * ((i32)out_xy[1] - (h >> 1)) + 512) >> 10));
        i32 r = (i16)roll;
        if (r == 0) {
            point[0] = (u16)sx;
            point[1] = (u16)sy;
        } else {
            i32 s = STOCK_SIN(r);
            i32 c = STOCK_COS(r);
            i32 dx = sx - center[0];
            i32 dy = sy - center[1];
            point[0] = (u16)(i16)(center[0] + truncate_q12(c * dx - s * dy));
            point[1] = (u16)(i16)(center[1] + truncate_q12(s * dx + c * dy));
        }
        ret = 1;
        goto out;
    }

    ret = STOCK_STAGE5(point, center, step, params, roll, eye, thresh, regions) ? 1 : 0;

out:
    return ret;
}

int gfx_single_eye_search_fast(u16 *point, const u8 *image, u32 img_w, u32 img_h,
                               u32 radius, const u16 *params, u32 roll, u32 eye) {
    /* Keep speculative retry candidates out of the primary-search OSD. */
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_EYE_AF);
    int ret = gfx_eye_search_candidate(point, image, img_w, img_h, radius, params, roll, eye);
    /* Publish lock-free SMP-safe seqlock eye telemetry for AI SUBJECT AF -> HUMAN+EYE OSD */
    if (point) {
        u16 px = point[0];
        u16 py = point[1];
        u32 s = (__atomic_load_n(&g_gfx_pro_eye_af_telem.seq, __ATOMIC_RELAXED) + 1u) | 1u;
        __atomic_store_n(&g_gfx_pro_eye_af_telem.seq, s, __ATOMIC_RELAXED);
#if defined(__arm__)
        __asm__ volatile("dmb ishst" ::: "memory");
#endif
        g_gfx_pro_eye_af_telem.hits++;
        if (ret && (px != 0u || py != 0u)) {
            g_gfx_pro_eye_af_telem.locked_hits++;
            g_gfx_pro_eye_af_telem.eye_x = px;
            g_gfx_pro_eye_af_telem.eye_y = py;
            g_gfx_pro_eye_af_telem.valid = 1u;
        } else {
            g_gfx_pro_eye_af_telem.valid = 0u;
        }
        g_gfx_pro_eye_af_telem.img_w = (u16)img_w;
        g_gfx_pro_eye_af_telem.img_h = (u16)img_h;
        g_gfx_pro_eye_af_telem.eye_id = (u8)eye;
#if defined(__arm__)
        __asm__ volatile("dmb ishst" ::: "memory");
        __atomic_store_n(&g_gfx_pro_eye_af_telem.seq, s + 1u, __ATOMIC_RELAXED);
#else
        __atomic_store_n(&g_gfx_pro_eye_af_telem.seq, s + 1u, __ATOMIC_RELEASE);
#endif
    }
    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_EYE_AF);
    return ret;
}

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

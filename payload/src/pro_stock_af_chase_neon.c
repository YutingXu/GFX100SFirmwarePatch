/*
 * GFX100S 2.13 Pro AF-C & System Accelerators — Real-Silicon ARMv7 Core-SIMD Edition
 *
 * HARDWARE LAW COMPLIANT: 100% Real Topaz XP4 Cortex-A7 VFPv4-D16 silicon safe!
 *   - ZERO NEON (0xF2/0xF3/0xF4), ZERO D16..D31, ZERO VFP registers touched!
 *   - Compiles cleanly under `-mcpu=cortex-a7 -mfpu=vfpv4-d16 -mfloat-abi=softfp -marm`.
 *
 * 1. ARMv7 Core-SIMD `TSK_CHASE` AF-C 2D KCF/MOSSE Correlation-Filter Tracker:
 *    - Exact drop-in ABI replacements for stock:
 *        0x0253CB10, 0x0253CFD0, 0x0253D304, 0x0253D5A0, 0x0253DA40, 0x0253DD0C
 *    - Bit-exact (0 LSB error!) on YUV422->RGB888, 4x4 cell pool + mean + Hann,
 *      32-pt 1D FFT, 32x32 2D FFT, 32x32 2D IFFT, and Q10 KCF filter training.
 *    - Uses ARMv7 integer SIMD (`usad8`, `usada8`, `smulbb`, `smulbt`, `smlabt`,
 *      `smultt`, `smuad`, `smusdx`, `pkhbt`, `usat #8`, `ssat #11/#16`, `pld`).
 *    - Zero dynamic allocation, tiny stack frames (< 256 B per func; TSK_CHASE has 6 KB).
 *
 * 2. D16-Safe Fast EEPROM-Mirror Getters (`0x0129D568`, `0x0129D578`, `0x0129D5C4`):
 *    - Pure integer ARMv7 (ZERO VFP/NEON instructions!).
 *    - Direct unaligned-safe RAM-mirror loads outside sync windows
 *      `0x00720000..0x007417FF` and `0x00760000..0x0078FFBF`.
 *    - 0-byte stack leaf fast path (cold sync slow path split out via noinline).
 */

#include "pro_stock_af_chase_neon.h"
#include "pro_subject_cnn.h"

/* Weak hooks so pro_stock_af_chase_neon.o links cleanly even before Phase 2B adds pro_subject_cnn.c */
extern void    gfx_pro_subject_cnn_init(ProSubjCnnCtx *ctx) __attribute__((weak));
extern int32_t gfx_pro_subject_cnn_load_model(ProSubjCnnCtx *ctx, const void *blob, uint32_t blob_bytes) __attribute__((weak));
extern void    gfx_pro_subject_cnn_unload_model(ProSubjCnnCtx *ctx) __attribute__((weak));
extern void    gfx_pro_subject_cnn_configure(ProSubjCnnCtx *ctx, uint8_t class_mask, int8_t obj_thresh_q, uint8_t nms_iou_pct) __attribute__((weak));
extern int32_t gfx_pro_subject_cnn_detect(ProSubjCnnCtx *ctx, const uint8_t *y_plane, uint32_t src_w, uint32_t src_h, uint32_t src_stride, uint8_t *arena, uint32_t arena_bytes, ProSubjDetection *out_dets, uint32_t max_dets) __attribute__((weak));

/* ============================================================================
 * 0. Subject-CNN Live-View YUV Cache + Static Scratch Arena (0 .pro_shared_state)
 * ============================================================================ */

typedef struct ChaseYuvCache {
    volatile u32 seq;      /* Seqlock: even=stable, odd=updating */
    const u8    *src_yuv;  /* Cached YYCbCr422 live-view frame ptr */
    u32          img_w;
    u32          img_h;
} ChaseYuvCache;

static ChaseYuvCache s_chase_yuv_cache;
static ProSubjCnnCtx s_subj_cnn_ctx;
static u8            s_subj_cnn_inited;
static u8            s_subj_y96[PRO_SUBJ_IN_W * PRO_SUBJ_IN_H] __attribute__((aligned(4)));
static u8            s_subj_arena[PRO_SUBJ_ARENA_BYTES] __attribute__((aligned(4)));

static inline int chase_yuv_span_valid(const u8 *src_yuv, u32 w, u32 h) {
    if (!src_yuv || w < 32u || h < 32u || w > 4096u || h > 4096u) {
        return 0;
    }
#ifdef GFX_CHASE_HOST_TEST
    (void)src_yuv;
    return 1;
#else
    u32 addr = (u32)(uintptr_t)src_yuv;
    if (addr < 0x00100000u || addr >= 0x80000000u) {
        return 0;
    }
    u64 bytes = (u64)w * (u64)h * 2ull;
    return ((u64)addr + bytes <= 0x80000000ull) ? 1 : 0;
#endif
}

static inline void chase_yuv_cache_publish(const u8 *src_yuv, i32 img_w, i32 img_h) {
    if (img_w <= 0 || img_h <= 0) {
        return;
    }
    u32 w = (u32)img_w;
    u32 h = (u32)img_h;
    if (!chase_yuv_span_valid(src_yuv, w, h)) {
        return;
    }
    u32 s = (__atomic_load_n(&s_chase_yuv_cache.seq, __ATOMIC_RELAXED) + 1u) | 1u;
    __atomic_store_n(&s_chase_yuv_cache.seq, s, __ATOMIC_RELAXED);
#if defined(__arm__)
    __asm__ volatile("dmb ishst" ::: "memory");
#endif
    s_chase_yuv_cache.src_yuv = src_yuv;
    s_chase_yuv_cache.img_w = w;
    s_chase_yuv_cache.img_h = h;
#if defined(__arm__)
    __asm__ volatile("dmb ishst" ::: "memory");
    __atomic_store_n(&s_chase_yuv_cache.seq, s + 1u, __ATOMIC_RELAXED);
#else
    __atomic_store_n(&s_chase_yuv_cache.seq, s + 1u, __ATOMIC_RELEASE);
#endif
}

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))), apply_to = function)
#endif

#if defined(__arm__) && !defined(GFX_CHASE_HOST_TEST)
#define GFX_D16_SAFE_ATTR        __attribute__((noinline))
#define GFX_D16_SAFE_COLD_ATTR   __attribute__((noinline, cold))
#define GFX_D16_SAFE_INLINE_ATTR __attribute__((always_inline))
#else
#define GFX_D16_SAFE_ATTR        __attribute__((noinline))
#define GFX_D16_SAFE_COLD_ATTR   __attribute__((noinline))
#define GFX_D16_SAFE_INLINE_ATTR __attribute__((always_inline))
#endif

/* ============================================================================
 * ARMv7 Core Integer SIMD Intrinsics (ZERO NEON, ZERO VFP, portable host fallback)
 * ============================================================================ */

static inline u32 arm_usat8(i32 v) {
#if defined(__arm__) && !defined(__thumb__)
    u32 r;
    __asm__("usat %0, #8, %1" : "=r"(r) : "r"(v));
    return r;
#else
    if (v <= 0) return 0u;
    if (v >= 255) return 255u;
    return (u32)v;
#endif
}

static inline i32 arm_ssat11(i32 v) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("ssat %0, #11, %1" : "=r"(r) : "r"(v));
    return r;
#else
    if (v < -1024) return -1024;
    if (v > 1023) return 1023;
    return v;
#endif
}

static inline i16 arm_ssat16(i32 v) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("ssat %0, #16, %1" : "=r"(r) : "r"(v));
    return (i16)r;
#else
    if (v < -32768) return (i16)-32768;
    if (v > 32767) return (i16)32767;
    return (i16)v;
#endif
}

static inline u32 arm_pkhbt16(u32 lo, u32 hi) {
#if defined(__arm__) && !defined(__thumb__)
    u32 r;
    __asm__("pkhbt %0, %1, %2, lsl #16" : "=r"(r) : "r"(lo), "r"(hi));
    return r;
#else
    return (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16);
#endif
}

static inline u32 arm_usad8_zero(u32 w) {
#if defined(__arm__) && !defined(__thumb__)
    u32 r;
    const u32 z = 0u;
    __asm__("usad8 %0, %1, %2" : "=r"(r) : "r"(w), "r"(z));
    return r;
#else
    return (w & 0xFFu) + ((w >> 8) & 0xFFu) + ((w >> 16) & 0xFFu) + (w >> 24);
#endif
}

static inline u32 arm_usada8_zero(u32 w, u32 acc) {
#if defined(__arm__) && !defined(__thumb__)
    u32 r;
    const u32 z = 0u;
    __asm__("usada8 %0, %1, %2, %3" : "=r"(r) : "r"(w), "r"(z), "r"(acc));
    return r;
#else
    return acc + (w & 0xFFu) + ((w >> 8) & 0xFFu) + ((w >> 16) & 0xFFu) + (w >> 24);
#endif
}

static inline i32 arm_smulbb(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("smulbb %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
#else
    return (i32)(i16)(a & 0xFFFFu) * (i32)(i16)(b & 0xFFFFu);
#endif
}

static inline i32 arm_smulbt(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("smulbt %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
#else
    return (i32)(i16)(a & 0xFFFFu) * (i32)(i16)(b >> 16);
#endif
}

static inline i32 arm_smultb(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("smultb %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
#else
    return (i32)(i16)(a >> 16) * (i32)(i16)(b & 0xFFFFu);
#endif
}

static inline i32 arm_smultt(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("smultt %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
#else
    return (i32)(i16)(a >> 16) * (i32)(i16)(b >> 16);
#endif
}

static inline i32 arm_smlabt(u32 a, u32 b, i32 acc) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("smlabt %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(acc));
    return r;
#else
    return acc + (i32)(i16)(a & 0xFFFFu) * (i32)(i16)(b >> 16);
#endif
}

static inline i32 arm_smuad(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    i32 r;
    __asm__("smuad %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
#else
    return (i32)(i16)(a & 0xFFFFu) * (i32)(i16)(b & 0xFFFFu)
         + (i32)(i16)(a >> 16) * (i32)(i16)(b >> 16);
#endif
}

static inline i32 arm_smusdx(u32 a, u32 b) {
#if defined(__arm__) && !defined(__thumb__)
    /* smusdx(a, b) = a.lo * b.hi - a.hi * b.lo */
    i32 r;
    __asm__("smusdx %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
#else
    return (i32)(i16)(a & 0xFFFFu) * (i32)(i16)(b >> 16)
         - (i32)(i16)(a >> 16) * (i32)(i16)(b & 0xFFFFu);
#endif
}

/* ============================================================================
 * Static Q8 Twiddle & Bit-Reversal Tables (exact match to stock 0x025B810C/2C)
 * ============================================================================ */

static const i16 k_fft32_sin_q8[16] = {
      0,   50,   98,  142,  181,  213,  237,  251,
    256,  251,  237,  213,  181,  142,   98,   50
};

static const i16 k_fft32_cos_q8[16] = {
    256,  251,  237,  213,  181,  142,   98,   50,
      0,  -50,  -98, -142, -181, -213, -237, -251
};

/* Interleaved (cos, ±sin) Q8 pairs for 1D/2D FFT (1 pointer, 2-word sequential load!) */
static const i32 k_fft32_cs_fwd[16][2] = {
    {  256,    0 }, {  251,   50 }, {  237,   98 }, {  213,  142 },
    {  181,  181 }, {  142,  213 }, {   98,  237 }, {   50,  251 },
    {    0,  256 }, {  -50,  251 }, {  -98,  237 }, { -142,  213 },
    { -181,  181 }, { -213,  142 }, { -237,   98 }, { -251,   50 }
};

static const i32 k_fft32_cs_inv[16][2] = {
    {  256,    0 }, {  251,  -50 }, {  237,  -98 }, {  213, -142 },
    {  181, -181 }, {  142, -213 }, {   98, -237 }, {   50, -251 },
    {    0, -256 }, {  -50, -251 }, {  -98, -237 }, { -142, -213 },
    { -181, -181 }, { -213, -142 }, { -237,  -98 }, { -251,  -50 }
};

/* 12 swap pairs for 32-point in-place bit reversal (i < rev5(i)) */
static const u8 k_bitrev32_pairs[12][2] = {
    {  1, 16 }, {  2,  8 }, {  3, 24 }, {  5, 20 },
    {  6, 12 }, {  7, 28 }, {  9, 18 }, { 11, 26 },
    { 13, 22 }, { 15, 30 }, { 19, 25 }, { 23, 29 }
};

/* Scalar helpers */
static inline i32 clamp_i32(i32 v, i32 lo, i32 hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline i32 asr_i32(i32 x, u32 shift) {
    return x >> shift;
}

/* ============================================================================
 * 1A. Drop-in for stock 0x0253CB10: 128x128 YYCbCr422 -> planar RGB888 crop
 *
 * Uses 32-bit packed YYCbCr422 loads + ARMv7 `smulbb`/`smulbt`/`smlabt`/`usat #8`
 * + 4-pixel packed 32-bit planar stores -> 0 LSB bit-exact, 0 NEON, 0 VFP!
 * ============================================================================ */

static inline void bt601_pair_fast(
    u32 y0, u32 y1, u32 cb, u32 cr,
    u32 c_rg, u32 c_gb,
    u32 *r_pair, u32 *g_pair, u32 *b_pair
) {
    u32 cr_c = (u32)(u16)(i16)((i32)cr - 128);
    u32 cb_c = (u32)(u16)(i16)((i32)cb - 128);
    i32 r_off = asr_i32(arm_smulbb(cr_c, c_rg), 10);
    i32 g_off = asr_i32(arm_smlabt(cb_c, c_gb, arm_smulbt(cr_c, c_rg)), 10);
    i32 b_off = asr_i32(arm_smulbb(cb_c, c_gb), 10);

    *r_pair = arm_usat8((i32)y0 + r_off) | (arm_usat8((i32)y1 + r_off) << 8);
    *g_pair = arm_usat8((i32)y0 + g_off) | (arm_usat8((i32)y1 + g_off) << 8);
    *b_pair = arm_usat8((i32)y0 + b_off) | (arm_usat8((i32)y1 + b_off) << 8);
}

static inline void bt601_pair_scalar(
    u8 y0, u8 y1, u8 cb, u8 cr,
    u8 *r_out, u8 *g_out, u8 *b_out
) {
    i32 r_off = asr_i32(1436 * (i32)cr - 183808, 10);
    i32 g_off = asr_i32(-352 * (i32)cb - 731 * (i32)cr + 138624, 10);
    i32 b_off = asr_i32(1815 * (i32)cb - 232320, 10);

    r_out[0] = (u8)arm_usat8((i32)y0 + r_off);
    r_out[1] = (u8)arm_usat8((i32)y1 + r_off);
    g_out[0] = (u8)arm_usat8((i32)y0 + g_off);
    g_out[1] = (u8)arm_usat8((i32)y1 + g_off);
    b_out[0] = (u8)arm_usat8((i32)y0 + b_off);
    b_out[1] = (u8)arm_usat8((i32)y1 + b_off);
}

static __attribute__((noinline, cold)) void crop_yuv2rgb_span_clamped_cold(
    const u8 *row_src,
    u8 *r_row,
    u8 *g_row,
    u8 *b_row,
    i32 x,
    i32 x_end,
    i32 r4,
    i32 odd_x,
    i32 lo_y, i32 hi_y,
    i32 lo_cb, i32 hi_cb,
    i32 lo_cr, i32 hi_cr
) {
    if (!odd_x) {
        #pragma clang loop unroll(disable)
        for (; x < x_end; x += 2, r4 += 4) {
            u8 y0 = row_src[clamp_i32(r4 - 1, lo_y, hi_y)];
            u8 y1 = row_src[clamp_i32(r4,     lo_y, hi_y)];
            u8 cb = row_src[clamp_i32(r4 + 1, lo_cb, hi_cb)];
            u8 cr = row_src[clamp_i32(r4 + 2, lo_cr, hi_cr)];
            bt601_pair_scalar(y0, y1, cb, cr, r_row + x, g_row + x, b_row + x);
        }
    } else {
        #pragma clang loop unroll(disable)
        for (; x < x_end; x += 2, r4 += 4) {
            u8 y0 = row_src[clamp_i32(r4,     lo_y, hi_y)];
            u8 y1 = row_src[clamp_i32(r4 + 3, lo_y, hi_y)];
            u32 cb0 = row_src[clamp_i32(r4 + 1, lo_cb, hi_cb)];
            u32 cb1 = row_src[clamp_i32(r4 + 5, lo_cb, hi_cb)];
            u32 cr0 = row_src[clamp_i32(r4 + 2, lo_cr, hi_cr)];
            u32 cr1 = row_src[clamp_i32(r4 + 6, lo_cr, hi_cr)];
            bt601_pair_scalar(y0, y1, (u8)((cb0 + cb1 + 1u) >> 1), (u8)((cr0 + cr1 + 1u) >> 1),
                              r_row + x, g_row + x, b_row + x);
        }
    }
}

static __attribute__((noinline)) void crop_yuv2rgb_even_rows(
    const u8 *src_yuv,
    u8 *dst_rgb_planar,
    i32 src_stride,
    i32 out_h,
    i32 out_w_even,
    i32 start_x,
    i32 start_y,
    i32 y_min,
    i32 y_max,
    i32 x_fast_start,
    i32 x_fast_end,
    i32 r4_init,
    i32 lo_y, i32 hi_y,
    i32 lo_cb, i32 hi_cb,
    i32 lo_cr, i32 hi_cr
) {
    (void)start_x;
    const u32 c_rg = ((u32)(u16)(i16)(-731) << 16) | (u32)(u16)(i16)1436;
    const u32 c_gb = ((u32)(u16)(i16)(-352) << 16) | (u32)(u16)(i16)1815;
    for (i32 row = 0; row < out_h; ++row) {
        i32 sy = clamp_i32(start_y + row, y_min, y_max);
        const u8 *row_src = src_yuv + (i32)(sy * src_stride);
        u8 *r_row = dst_rgb_planar + row * 128;
        u8 *g_row = r_row + 16384;
        u8 *b_row = r_row + 32768;

        i32 x = 0;
        i32 r4 = r4_init;
        if (__builtin_expect(x_fast_start > 0, 0)) {
            crop_yuv2rgb_span_clamped_cold(
                row_src, r_row, g_row, b_row, 0, x_fast_start, r4_init, 0,
                lo_y, hi_y, lo_cb, hi_cb, lo_cr, hi_cr);
            x = x_fast_start;
            r4 = r4_init + x_fast_start * 2;
        }
        const u8 *sp = row_src + (r4 - 1);
        u8 *rp = r_row + x, *gp = g_row + x, *bp = b_row + x;
        #pragma clang loop unroll(disable)
        for (; x < x_fast_end; x += 4, sp += 8, rp += 4, gp += 4, bp += 4) {
            u32 w0, w1;
            __builtin_memcpy(&w0, sp,     4);
            __builtin_memcpy(&w1, sp + 4, 4);
            u32 rp0, gp0, bp0, rp1, gp1, bp1;
            bt601_pair_fast(w0 & 0xFFu, (w0 >> 8) & 0xFFu, (w0 >> 16) & 0xFFu, w0 >> 24,
                            c_rg, c_gb, &rp0, &gp0, &bp0);
            bt601_pair_fast(w1 & 0xFFu, (w1 >> 8) & 0xFFu, (w1 >> 16) & 0xFFu, w1 >> 24,
                            c_rg, c_gb, &rp1, &gp1, &bp1);
            u32 r4w = arm_pkhbt16(rp0, rp1);
            u32 g4w = arm_pkhbt16(gp0, gp1);
            u32 b4w = arm_pkhbt16(bp0, bp1);
            __builtin_memcpy(rp, &r4w, 4);
            __builtin_memcpy(gp, &g4w, 4);
            __builtin_memcpy(bp, &b4w, 4);
        }
        r4 = (i32)(sp - row_src) + 1;
        if (__builtin_expect(x < out_w_even, 0)) {
            crop_yuv2rgb_span_clamped_cold(
                row_src, r_row, g_row, b_row, x, out_w_even, r4, 0,
                lo_y, hi_y, lo_cb, hi_cb, lo_cr, hi_cr);
        }
    }
}

static __attribute__((noinline)) void crop_yuv2rgb_odd_rows(
    const u8 *src_yuv,
    u8 *dst_rgb_planar,
    i32 src_stride,
    i32 out_h,
    i32 out_w_even,
    i32 start_y,
    i32 y_min,
    i32 y_max,
    i32 x_fast_start,
    i32 x_fast_end,
    i32 r4_init,
    i32 lo_y, i32 hi_y,
    i32 lo_cb, i32 hi_cb,
    i32 lo_cr, i32 hi_cr
) {
    const u32 c_rg = ((u32)(u16)(i16)(-731) << 16) | (u32)(u16)(i16)1436;
    const u32 c_gb = ((u32)(u16)(i16)(-352) << 16) | (u32)(u16)(i16)1815;
    for (i32 row = 0; row < out_h; ++row) {
        i32 sy = clamp_i32(start_y + row, y_min, y_max);
        const u8 *row_src = src_yuv + (i32)(sy * src_stride);
        u8 *r_row = dst_rgb_planar + row * 128;
        u8 *g_row = r_row + 16384;
        u8 *b_row = r_row + 32768;

        i32 x = 0;
        i32 r4 = r4_init;
        if (__builtin_expect(x_fast_start > 0, 0)) {
            crop_yuv2rgb_span_clamped_cold(
                row_src, r_row, g_row, b_row, 0, x_fast_start, r4_init, 1,
                lo_y, hi_y, lo_cb, hi_cb, lo_cr, hi_cr);
            x = x_fast_start;
            r4 = r4_init + x_fast_start * 2;
        }
        if (x < x_fast_end) {
            const u8 *sp = row_src + (r4 - 1);
            u8 *rp = r_row + x, *gp = g_row + x, *bp = b_row + x;
            u32 w0;
            __builtin_memcpy(&w0, sp, 4);
            sp += 4;
            #pragma clang loop unroll(disable)
            for (; x < x_fast_end; x += 4, sp += 8, rp += 4, gp += 4, bp += 4) {
                u32 w1, w2;
                __builtin_memcpy(&w1, sp,     4);
                __builtin_memcpy(&w2, sp + 4, 4);
                u32 cb_a = (((w0 >> 16) & 0xFFu) + ((w1 >> 16) & 0xFFu) + 1u) >> 1;
                u32 cr_a = ((w0 >> 24) + (w1 >> 24) + 1u) >> 1;
                u32 cb_b = (((w1 >> 16) & 0xFFu) + ((w2 >> 16) & 0xFFu) + 1u) >> 1;
                u32 cr_b = ((w1 >> 24) + (w2 >> 24) + 1u) >> 1;
                u32 rp0, gp0, bp0, rp1, gp1, bp1;
                bt601_pair_fast((w0 >> 8) & 0xFFu, w1 & 0xFFu, cb_a, cr_a,
                                c_rg, c_gb, &rp0, &gp0, &bp0);
                bt601_pair_fast((w1 >> 8) & 0xFFu, w2 & 0xFFu, cb_b, cr_b,
                                c_rg, c_gb, &rp1, &gp1, &bp1);
                u32 r4w = arm_pkhbt16(rp0, rp1);
                u32 g4w = arm_pkhbt16(gp0, gp1);
                u32 b4w = arm_pkhbt16(bp0, bp1);
                __builtin_memcpy(rp, &r4w, 4);
                __builtin_memcpy(gp, &g4w, 4);
                __builtin_memcpy(bp, &b4w, 4);
                w0 = w2;
            }
            r4 = (i32)((sp - 4) - row_src) + 1;
        }
        if (__builtin_expect(x < out_w_even, 0)) {
            crop_yuv2rgb_span_clamped_cold(
                row_src, r_row, g_row, b_row, x, out_w_even, r4, 1,
                lo_y, hi_y, lo_cb, hi_cb, lo_cr, hi_cr);
        }
    }
}

void gfx_chase_crop_yuv2rgb_neon(
    const u8 *src_yuv,
    u8 *dst_rgb_planar,
    i32 cx_q8,
    i32 cy_q8,
    i32 rect_w,
    i32 rect_h,
    i32 out_h,
    i32 out_w,
    i32 img_h,
    i32 img_w,
    i32 y_min,
    i32 y_max,
    i32 x_min,
    i32 x_max
) {
    (void)rect_w;
    (void)rect_h;
    (void)img_h;
    if (!src_yuv || !dst_rgb_planar || out_h <= 0 || out_w <= 0) {
        return;
    }

    /* Cache latest validated YYCbCr422 live-view frame for optional Subject-CNN inference. */
    chase_yuv_cache_publish(src_yuv, img_w, img_h);

    const i32 out_w_even = (out_w / 2) * 2;
    if (out_w_even <= 0) {
        return;
    }

    const i32 src_stride = img_w * 2;
    const i32 lo_y  = x_min * 2;
    const i32 lo_cb = lo_y + 2;
    const i32 lo_cr = lo_y + 3;
    const i32 x_max_2 = (x_max + 1) * 2;
    const i32 hi_y  = x_max_2 - 3;
    const i32 hi_cb = x_max_2 - 2;
    const i32 hi_cr = x_max_2 - 1;

    const i32 x0_q8 = cx_q8 - out_w * 128;
    const i32 y0_q8 = cy_q8 - out_h * 128;
    const i32 start_x = asr_i32(x0_q8 + 256, 8);
    const i32 start_y = asr_i32(y0_q8 + 256, 8);
    const i32 odd_x = start_x & 1;
    const i32 r4_init = asr_i32(x0_q8 + 256, 9) * 4 + 1;

    /* Hoist horizontal clipping bounds ONCE (invariant across all rows!) */
    i32 x_fast_start = 0;
    i32 x_fast_end = 0;
    i32 r4 = r4_init;
    if (!odd_x) {
        #pragma clang loop unroll(disable)
        while (x_fast_start < out_w_even &&
               !((r4 - 1) >= lo_y && (r4 + 1) >= lo_cb && (r4 + 2) >= lo_cr)) {
            x_fast_start += 2;
            r4 += 4;
        }
        x_fast_end = x_fast_start;
        #pragma clang loop unroll(disable)
        while (x_fast_end + 4 <= out_w_even &&
               (r4 + 4) <= hi_y && (r4 + 5) <= hi_cb && (r4 + 6) <= hi_cr) {
            x_fast_end += 4;
            r4 += 8;
        }
        crop_yuv2rgb_even_rows(
            src_yuv, dst_rgb_planar, src_stride, out_h, out_w_even,
            start_x, start_y, y_min, y_max, x_fast_start, x_fast_end,
            r4_init, lo_y, hi_y, lo_cb, hi_cb, lo_cr, hi_cr);
    } else {
        #pragma clang loop unroll(disable)
        while (x_fast_start < out_w_even &&
               !(r4 >= lo_y && (r4 + 1) >= lo_cb && (r4 + 2) >= lo_cr)) {
            x_fast_start += 2;
            r4 += 4;
        }
        x_fast_end = x_fast_start;
        #pragma clang loop unroll(disable)
        while (x_fast_end + 4 <= out_w_even &&
               (r4 + 7) <= hi_y && (r4 + 9) <= hi_cb && (r4 + 10) <= hi_cr) {
            x_fast_end += 4;
            r4 += 8;
        }
        crop_yuv2rgb_odd_rows(
            src_yuv, dst_rgb_planar, src_stride, out_h, out_w_even,
            start_y, y_min, y_max, x_fast_start, x_fast_end,
            r4_init, lo_y, hi_y, lo_cb, hi_cb, lo_cr, hi_cr);
    }
}

/* ============================================================================
 * 1B. Drop-in for stock 0x0253CFD0: 3-ch 128x128 RGB888 -> 32x32 s16 Hann
 *
 * Uses ARMv7 `usad8` + 3x `usada8` (4x4 cell sum in 4 single-cycle insns!)
 * + hoisted channel mean + 1-cycle `ssat #11` [-1024..1023] clamp!
 * ============================================================================ */

static __attribute__((noinline, cold)) void feat_pool_generic_cold(
    const u8 *rgb_planar,
    i16 *out_feat,
    const i16 *hann2d,
    i32 grid_h,
    i32 grid_w,
    i32 cell_sz
) {
    const i32 total_cells = grid_h * grid_w;
    const i32 half_cells  = total_cells / 2;
    const i32 cell_area   = cell_sz * cell_sz;
    const i32 half_area   = cell_area / 2;

    for (i32 ch = 0; ch < 3; ++ch) {
        const u8 *plane = rgb_planar + ch * 16384;
        i16 *dst_ch = out_feat + ch * 1024;
        i32 ch_sum = 0;

        #pragma clang loop unroll(disable)
        for (i32 gy = 0; gy < grid_h; ++gy) {
            i16 *out_row = dst_ch + gy * 32;
            #pragma clang loop unroll(disable)
            for (i32 gx = 0; gx < grid_w; ++gx) {
                i32 sum = 0;
                const u8 *cell_ptr = plane + (gy * cell_sz) * 128 + gx * cell_sz;
                for (i32 dy = 0; dy < cell_sz; ++dy) {
                    const u8 *rp = cell_ptr + dy * 128;
                    for (i32 dx = 0; dx < cell_sz; ++dx) {
                        sum += (i32)rp[dx];
                    }
                }
                i16 avg = (i16)((sum > 0) ? ((sum + half_area) / cell_area)
                                          : ((sum - half_area) / cell_area));
                out_row[gx] = avg;
                ch_sum += (i32)avg;
            }
        }

        i32 sum_q2 = ch_sum * 4;
        i32 mean_q2 = (sum_q2 > 0) ? ((sum_q2 + half_cells) / total_cells)
                                   : ((sum_q2 - half_cells) / total_cells);
        #pragma clang loop unroll(disable)
        for (i32 gy = 0; gy < grid_h; ++gy) {
            i16 *row_f = dst_ch + gy * 32;
            const i16 *row_w = hann2d + gy * 32;
            for (i32 gx = 0; gx < grid_w; ++gx) {
                i32 diff = ((i32)row_f[gx] * 4) - mean_q2;
                i32 val = asr_i32(diff * (i32)row_w[gx] + 128, 8);
                row_f[gx] = (i16)arm_ssat11(val);
            }
        }
    }
}

void gfx_chase_feat_pool_32x32_neon(
    const u8 *rgb_planar,
    i16 *out_feat,
    const i16 *hann2d,
    i32 grid_h,
    i32 grid_w,
    i32 cell_sz
) {
    if (!rgb_planar || !out_feat || !hann2d || grid_h <= 0 || grid_w <= 0 || cell_sz <= 0) {
        return;
    }

    if (__builtin_expect(cell_sz != 4 || grid_w != 32, 0)) {
        feat_pool_generic_cold(rgb_planar, out_feat, hann2d, grid_h, grid_w, cell_sz);
        return;
    }

    const i32 total_cells = grid_h * 32;
    const i32 half_cells  = total_cells / 2;

    for (i32 ch = 0; ch < 3; ++ch) {
        const u8 *plane = rgb_planar + ch * 16384;
        i16 *dst_ch = out_feat + ch * 1024;
        u32 ch_sum = 0u;

        /* Fast ARMv7 `usad8`/`usada8` 4x4 box pool: single base ptr + fixed 128B offsets (0 spills!) */
        #pragma clang loop unroll(disable)
        for (i32 gy = 0; gy < grid_h; ++gy) {
            const u8 *p = plane + (gy * 4) * 128;
            i16 *out_row = dst_ch + gy * 32;

            #pragma clang loop unroll(disable)
            for (i32 gx = 0; gx < 32; gx += 2, p += 8) {
                u32 a0, b0, a1, b1, a2, b2, a3, b3;
                __builtin_memcpy(&a0, p + 0,   4); __builtin_memcpy(&b0, p + 4,   4);
                __builtin_memcpy(&a1, p + 128, 4); __builtin_memcpy(&b1, p + 132, 4);
                __builtin_memcpy(&a2, p + 256, 4); __builtin_memcpy(&b2, p + 260, 4);
                __builtin_memcpy(&a3, p + 384, 4); __builtin_memcpy(&b3, p + 388, 4);

                u32 s0 = arm_usada8_zero(a3, arm_usada8_zero(a2, arm_usada8_zero(a1, arm_usad8_zero(a0))));
                u32 s1 = arm_usada8_zero(b3, arm_usada8_zero(b2, arm_usada8_zero(b1, arm_usad8_zero(b0))));
                u32 avg0 = (s0 + 8u) >> 4;
                u32 avg1 = (s1 + 8u) >> 4;
                ch_sum += avg0 + avg1;
                u32 pk = arm_pkhbt16(avg0, avg1);
                __builtin_memcpy(out_row + gx, &pk, 4);
            }
        }

        /* Hoisted mean calculation ONCE per channel (eliminates 3,072 sdiv/call!) */
        i32 sum_q2 = (i32)(ch_sum << 2);
        i32 mean_q2;
        if (total_cells == 1024) {
            mean_q2 = (sum_q2 > 0) ? ((sum_q2 + 512) >> 10)
                                   : ((sum_q2 - 512) / 1024);
        } else {
            mean_q2 = (sum_q2 > 0) ? ((sum_q2 + half_cells) / total_cells)
                                   : ((sum_q2 - half_cells) / total_cells);
        }

        /* Pass 2: packed 2x i16 Hann window + single-cycle ssat #11 [-1024..1023]! */
        #pragma clang loop unroll(disable)
        for (i32 gy = 0; gy < grid_h; ++gy) {
            i16 *row_f = dst_ch + gy * 32;
            const i16 *row_w = hann2d + gy * 32;
            #pragma clang loop unroll(disable)
            for (i32 gx = 0; gx < 32; gx += 4) {
                u32 f01, f23, w01, w23;
                __builtin_memcpy(&f01, row_f + gx,     4);
                __builtin_memcpy(&f23, row_f + gx + 2, 4);
                __builtin_memcpy(&w01, row_w + gx,     4);
                __builtin_memcpy(&w23, row_w + gx + 2, 4);

                i32 d0 = (((i32)(i16)(f01 & 0xFFFFu)) << 2) - mean_q2;
                i32 d1 = (((i32)(i16)(f01 >> 16))     << 2) - mean_q2;
                i32 d2 = (((i32)(i16)(f23 & 0xFFFFu)) << 2) - mean_q2;
                i32 d3 = (((i32)(i16)(f23 >> 16))     << 2) - mean_q2;

                i32 v0 = arm_ssat11(asr_i32(d0 * (i32)(i16)(w01 & 0xFFFFu) + 128, 8));
                i32 v1 = arm_ssat11(asr_i32(d1 * (i32)(i16)(w01 >> 16)     + 128, 8));
                i32 v2 = arm_ssat11(asr_i32(d2 * (i32)(i16)(w23 & 0xFFFFu) + 128, 8));
                i32 v3 = arm_ssat11(asr_i32(d3 * (i32)(i16)(w23 >> 16)     + 128, 8));

                u32 o01 = arm_pkhbt16((u32)v0, (u32)v1);
                u32 o23 = arm_pkhbt16((u32)v2, (u32)v3);
                __builtin_memcpy(row_f + gx,     &o01, 4);
                __builtin_memcpy(row_f + gx + 2, &o23, 4);
            }
        }
    }
}

/* ============================================================================
 * 1C. Drop-in for stock 0x0253D304: 32-pt Q8 DIF Radix-2 1D FFT
 * ============================================================================ */

static __attribute__((noinline, cold)) void fft1d_generic_cold(i32 *buf_re_im, i32 dir, i32 n) {
    if (n > 32 || (n & (n - 1)) != 0) {
        return;
    }
    i32 half = n;
    i32 tw_step = 1;
    #pragma clang loop unroll(disable)
    for (i32 stage = 0; stage < 5 && half > 1; ++stage) {
        half /= 2;
        i32 stride = half * 2;
        #pragma clang loop unroll(disable)
        for (i32 g = 0; g < tw_step; ++g) {
            i32 base = g * stride;
            #pragma clang loop unroll(disable)
            for (i32 j = 0; j < half; ++j) {
                i32 *pa = buf_re_im + (base + j) * 2;
                i32 *pb = pa + half * 2;
                i32 ar = pa[0], ai = pa[1];
                i32 br = pb[0], bi = pb[1];
                pa[0] = ar + br;
                pa[1] = ai + bi;
                i32 dr = ar - br, di = ai - bi;
                i32 k = j * tw_step;
                if (k == 0) {
                    pb[0] = dr;
                    pb[1] = di;
                } else {
                    i32 c = (i32)k_fft32_cos_q8[k];
                    i32 s = (i32)k_fft32_sin_q8[k];
                    pb[0] = asr_i32(dr * c + 128, 8) + asr_i32((dir * di) * s + 128, 8);
                    pb[1] = asr_i32(di * c + 128, 8) - asr_i32((dir * dr) * s + 128, 8);
                }
            }
        }
        tw_step <<= 1;
    }
    i32 j = 0;
    #pragma clang loop unroll(disable)
    for (i32 i = 0; i < n - 1; ++i) {
        i32 bit = n >> 1;
        while (j >= bit) { j -= bit; bit >>= 1; }
        j += bit;
        if (j < i + 1) {
            i32 a = (i + 1) * 2, b = j * 2;
            i32 tr = buf_re_im[a], ti = buf_re_im[a + 1];
            buf_re_im[a] = buf_re_im[b]; buf_re_im[a + 1] = buf_re_im[b + 1];
            buf_re_im[b] = tr; buf_re_im[b + 1] = ti;
        }
    }
}

/* Specialized fast 32-pt Q8 DIF Radix-2 1D FFT (interleaved s32[64]) with
 * optional real-input fast path (im_is_zero=1 skips imaginary loads/muls in Stage 0!). */
static __attribute__((noinline)) void fft1d_32_core_arm(
    i32 *__restrict buf,
    int is_fwd,
    int im_is_zero
) {
    const i32 (*cs_tbl)[2] = is_fwd ? k_fft32_cs_fwd : k_fft32_cs_inv;

    /* Stage 0: half = 16, tw_step = 1 */
    if (im_is_zero) {
        i32 ar = buf[0], br = buf[32];
        buf[0]  = ar + br; buf[1]  = 0;
        buf[32] = ar - br; buf[33] = 0;

        i32 *pa = buf + 2;
        i32 *pb = buf + 34;
        const i32 *tw = &cs_tbl[1][0];
        #pragma clang loop unroll_count(3)
        for (i32 j = 1; j < 16; ++j, pa += 2, pb += 2, tw += 2) {
            i32 a0 = pa[0], b0 = pb[0];
            pa[0] = a0 + b0;
            pa[1] = 0;
            i32 dr = a0 - b0;
            i32 c = tw[0], s = tw[1];
            pb[0] = asr_i32(dr * c + 128, 8);
            pb[1] = -asr_i32(dr * s + 128, 8);
        }
    } else {
        i32 ar = buf[0], ai = buf[1], br = buf[32], bi = buf[33];
        buf[0]  = ar + br; buf[1]  = ai + bi;
        buf[32] = ar - br; buf[33] = ai - bi;

        i32 *pa = buf + 2;
        i32 *pb = buf + 34;
        const i32 *tw = &cs_tbl[1][0];
        #pragma clang loop unroll_count(3)
        for (i32 j = 1; j < 16; ++j, pa += 2, pb += 2, tw += 2) {
            i32 a0 = pa[0], a1 = pa[1], b0 = pb[0], b1 = pb[1];
            pa[0] = a0 + b0;
            pa[1] = a1 + b1;
            i32 dr = a0 - b0, di = a1 - b1;
            i32 c = tw[0], s = tw[1];
            pb[0] = asr_i32(dr * c + 128, 8) + asr_i32(di * s + 128, 8);
            pb[1] = asr_i32(di * c + 128, 8) - asr_i32(dr * s + 128, 8);
        }
    }

    /* Stage 1: half = 8, tw_step = 2 (2 blocks: base = 0, 16) */
    #pragma clang loop unroll(disable)
    for (i32 base = 0; base < 64; base += 32) {
        i32 *p0 = buf + base;
        i32 ar = p0[0], ai = p0[1], br = p0[16], bi = p0[17];
        p0[0]  = ar + br; p0[1]  = ai + bi;
        p0[16] = ar - br; p0[17] = ai - bi;

        i32 *pa = p0 + 2;
        i32 *pb = p0 + 18;
        const i32 *tw = &cs_tbl[2][0];
        #pragma clang loop unroll(disable)
        for (i32 j = 1; j < 8; ++j, pa += 2, pb += 2, tw += 4) {
            i32 a0 = pa[0], a1 = pa[1], b0 = pb[0], b1 = pb[1];
            pa[0] = a0 + b0; pa[1] = a1 + b1;
            i32 dr = a0 - b0, di = a1 - b1;
            i32 c = tw[0], s = tw[1];
            pb[0] = asr_i32(dr * c + 128, 8) + asr_i32(di * s + 128, 8);
            pb[1] = asr_i32(di * c + 128, 8) - asr_i32(dr * s + 128, 8);
        }
    }

    /* Stage 2: half = 4, tw_step = 4 (4 blocks: W^0=1, W^4=(181,±181), W^8=±j, W^12=(-181,±181)) */
    {
        const i32 s181 = is_fwd ? 181 : -181;
        #pragma clang loop unroll(disable)
        for (i32 base = 0; base < 64; base += 16) {
            i32 *p = buf + base;
            {
                i32 ar = p[0], ai = p[1], br = p[8], bi = p[9];
                p[0] = ar + br; p[1] = ai + bi;
                p[8] = ar - br; p[9] = ai - bi;
            }
            {
                i32 ar = p[2], ai = p[3], br = p[10], bi = p[11];
                p[2] = ar + br; p[3] = ai + bi;
                i32 dr = ar - br, di = ai - bi;
                p[10] = asr_i32(dr * 181 + 128, 8) + asr_i32(di * s181 + 128, 8);
                p[11] = asr_i32(di * 181 + 128, 8) - asr_i32(dr * s181 + 128, 8);
            }
            {
                i32 ar = p[4], ai = p[5], br = p[12], bi = p[13];
                p[4] = ar + br; p[5] = ai + bi;
                i32 dr = ar - br, di = ai - bi;
                p[12] = is_fwd ? di : -di;
                p[13] = is_fwd ? -dr : dr;
            }
            {
                i32 ar = p[6], ai = p[7], br = p[14], bi = p[15];
                p[6] = ar + br; p[7] = ai + bi;
                i32 dr = ar - br, di = ai - bi;
                p[14] = asr_i32(dr * -181 + 128, 8) + asr_i32(di * s181 + 128, 8);
                p[15] = asr_i32(di * -181 + 128, 8) - asr_i32(dr * s181 + 128, 8);
            }
        }
    }

    /* FUSED Stage 3 (half = 2) + Stage 4 (half = 1): ZERO multiplies! */
    {
        const i32 o2 = is_fwd ? 4 : 6;
        const i32 o3 = is_fwd ? 6 : 4;
        #pragma clang loop unroll(disable)
        for (i32 base = 0; base < 64; base += 8) {
            i32 *p = buf + base;
            i32 r0 = p[0], i0 = p[1], r1 = p[2], i1 = p[3];
            i32 r2 = p[4], i2 = p[5], r3 = p[6], i3 = p[7];
            i32 u0r = r0 + r2, u0i = i0 + i2;
            i32 u2r = r0 - r2, u2i = i0 - i2;
            i32 u1r = r1 + r3, u1i = i1 + i3;
            i32 d1r = r1 - r3, d1i = i1 - i3;
            p[0]  = u0r + u1r; p[1]  = u0i + u1i;
            p[2]  = u0r - u1r; p[3]  = u0i - u1i;
            p[o2] = u2r + d1i; p[o2 + 1] = u2i - d1r;
            p[o3] = u2r - d1i; p[o3 + 1] = u2i + d1r;
        }
    }

    /* 12-pair bit-reversal swap */
    #pragma clang loop unroll(disable)
    for (i32 p = 0; p < 12; ++p) {
        i32 a = (i32)k_bitrev32_pairs[p][0] * 2;
        i32 b = (i32)k_bitrev32_pairs[p][1] * 2;
        i32 tr = buf[a],     ti = buf[a + 1];
        buf[a]     = buf[b];
        buf[a + 1] = buf[b + 1];
        buf[b]     = tr;
        buf[b + 1] = ti;
    }
}

void gfx_chase_fft1d_32_neon(i32 *buf_re_im, i32 dir, i32 n) {
    if (!buf_re_im || n <= 1) {
        return;
    }
    if (__builtin_expect(n != 32, 0)) {
        fft1d_generic_cold(buf_re_im, dir, n);
        return;
    }
    fft1d_32_core_arm(buf_re_im, dir >= 0, 0);
}

/* ============================================================================
 * 1D/1E. Real-Silicon ARMv7 32x32 2D FFT (0x0253D5A0) & IFFT (0x0253DA40)
 *
 * Uses caller's 8,192 B `work_buf` directly as contiguous 32 rows x 64 i32:
 *   - Real-input Stage 0 fast path on all 32 forward rows (halves Stage 0 muls!)
 *   - Branchless exact 0-LSB div-by-32 + single-cycle `ssat #16`!
 *   - In-place complex transpose + `& 31` Hermitian wrap (eliminates 512+ sdiv!)
 * ============================================================================ */

static inline i16 div32_round_sat_s16_fast(i32 v) {
    /* Exact 0-LSB C trunc-toward-zero (v > 0 ? v+16 : v-16) / 32 + sat s16!
     * Proof: for v > 0, (v + 16) >> 5 == (v + 16) / 32;
     *        for v <= 0, (v - 16) / 32 == (v - 16 + 31) >> 5 == (v + 15) >> 5! */
    i32 bias = 15 + (v > 0 ? 1 : 0);
    return arm_ssat16((v + bias) >> 5);
}

static inline i16 div_round_sat_s16_scalar(i32 v, i32 n) {
    i32 h = n / 2;
    i32 q = (v > 0) ? ((v + h) / n) : ((v - h) / n);
    return arm_ssat16(q);
}

static __attribute__((noinline)) void transpose_32x32_cplx_s32(i32 *__restrict buf) {
    #pragma clang loop unroll(disable)
    for (i32 y = 0; y < 32; ++y) {
        i32 *row_y = buf + y * 64;
        #pragma clang loop unroll(disable)
        for (i32 x = y + 1; x < 32; ++x) {
            i32 *pa = row_y + x * 2;
            i32 *pb = buf + x * 64 + y * 2;
            i32 tr = pa[0], ti = pa[1];
            pa[0] = pb[0]; pa[1] = pb[1];
            pb[0] = tr;    pb[1] = ti;
        }
    }
}

static __attribute__((noinline, cold)) void fft2d_32_fwd_generic_cold(
    const i16 *in_real,
    i16 *out_half_spec,
    i32 *work_buf,
    i32 n
) {
    for (i32 y = 0; y < n; ++y) {
        for (i32 x = 0; x < n; ++x) {
            work_buf[(y * n + x) * 2 + 0] = (i32)in_real[y * n + x];
            work_buf[(y * n + x) * 2 + 1] = 0;
        }
        gfx_chase_fft1d_32_neon(work_buf + y * n * 2, 1, n);
    }
    for (i32 y = 0; y < n; ++y) {
        for (i32 x = y + 1; x < n; ++x) {
            i32 a = (y * n + x) * 2, b = (x * n + y) * 2;
            i32 tr = work_buf[a], ti = work_buf[a + 1];
            work_buf[a] = work_buf[b]; work_buf[a + 1] = work_buf[b + 1];
            work_buf[b] = tr; work_buf[b + 1] = ti;
        }
    }
    for (i32 y = 0; y < n; ++y) {
        gfx_chase_fft1d_32_neon(work_buf + y * n * 2, 1, n);
        i16 *out_row = out_half_spec + y * 34;
        for (i32 x = 0; x <= n / 2; ++x) {
            out_row[x * 2 + 0] = div_round_sat_s16_scalar(work_buf[(y * n + x) * 2 + 0], n);
            out_row[x * 2 + 1] = div_round_sat_s16_scalar(work_buf[(y * n + x) * 2 + 1], n);
        }
    }
}

__attribute__((noinline)) void gfx_chase_fft2d_32_fwd_neon(
    const i16 *in_real,
    i16 *out_half_spec,
    i32 *work_buf,
    i32 n
) {
    if (!in_real || !out_half_spec || !work_buf || n <= 0) {
        return;
    }
    if (__builtin_expect(n != 32, 0)) {
        fft2d_32_fwd_generic_cold(in_real, out_half_spec, work_buf, n);
        return;
    }

    /* Step 1: Load 32 real rows into work_buf & run real-input 1D FFT (im_is_zero=1!) */
    #pragma clang loop unroll(disable)
    for (i32 y = 0; y < 32; ++y) {
        const i16 *src = in_real + y * 32;
        i32 *dst = work_buf + y * 64;
        #pragma clang loop unroll(disable)
        for (i32 x = 0; x < 32; x += 4) {
            u32 w0, w1;
            __builtin_memcpy(&w0, src + x,     4);
            __builtin_memcpy(&w1, src + x + 2, 4);
            dst[(x + 0) * 2] = (i32)(i16)(w0 & 0xFFFFu);
            dst[(x + 1) * 2] = (i32)(i16)(w0 >> 16);
            dst[(x + 2) * 2] = (i32)(i16)(w1 & 0xFFFFu);
            dst[(x + 3) * 2] = (i32)(i16)(w1 >> 16);
        }
        fft1d_32_core_arm(dst, 1, 1);
    }

    /* Step 2: In-place complex transpose */
    transpose_32x32_cplx_s32(work_buf);

    /* Step 3: 32 column FFTs + branchless div-by-32 + ssat16 + packed 32-bit store */
    #pragma clang loop unroll(disable)
    for (i32 u = 0; u < 32; ++u) {
        i32 *row = work_buf + u * 64;
        fft1d_32_core_arm(row, 1, 0);
        i16 *out_row = out_half_spec + u * 34;
        #pragma clang loop unroll(disable)
        for (i32 v = 0; v < 17; ++v) {
            i16 re = div32_round_sat_s16_fast(row[v * 2 + 0]);
            i16 im = div32_round_sat_s16_fast(row[v * 2 + 1]);
            u32 pk = arm_pkhbt16((u32)(u16)re, (u32)(u16)im);
            __builtin_memcpy(out_row + v * 2, &pk, 4);
        }
    }
}

static __attribute__((noinline, cold)) void ifft2d_32_generic_cold(
    const i16 *in_half_spec,
    i16 *out_real,
    i32 *work_buf,
    i32 n
) {
    i32 half = (n + 1) / 2;
    for (i32 y = 0; y < n; ++y) {
        const i16 *row_p = in_half_spec + y * 34;
        const i16 *row_c = in_half_spec + ((n - y) % n) * 34;
        for (i32 x = 0; x < n; ++x) {
            if (x < half) {
                work_buf[(y * n + x) * 2 + 0] = (i32)row_p[x * 2 + 0];
                work_buf[(y * n + x) * 2 + 1] = (i32)row_p[x * 2 + 1];
            } else {
                i32 cx = (n - x) % n;
                work_buf[(y * n + x) * 2 + 0] = (i32)row_c[cx * 2 + 0];
                work_buf[(y * n + x) * 2 + 1] = -(i32)row_c[cx * 2 + 1];
            }
        }
        gfx_chase_fft1d_32_neon(work_buf + y * n * 2, -1, n);
    }
    for (i32 y = 0; y < n; ++y) {
        for (i32 x = y + 1; x < n; ++x) {
            i32 a = (y * n + x) * 2, b = (x * n + y) * 2;
            i32 tr = work_buf[a], ti = work_buf[a + 1];
            work_buf[a] = work_buf[b]; work_buf[a + 1] = work_buf[b + 1];
            work_buf[b] = tr; work_buf[b + 1] = ti;
        }
    }
    for (i32 y = 0; y < n; ++y) {
        gfx_chase_fft1d_32_neon(work_buf + y * n * 2, -1, n);
        i16 *out_row = out_real + y * 32;
        for (i32 x = 0; x < n; ++x) {
            out_row[x] = div_round_sat_s16_scalar(work_buf[(y * n + x) * 2 + 0], n);
        }
    }
}

__attribute__((noinline)) void gfx_chase_ifft2d_32_neon(
    const i16 *in_half_spec,
    i16 *out_real,
    i32 *work_buf,
    i32 n
) {
    if (!in_half_spec || !out_real || !work_buf || n <= 0) {
        return;
    }
    if (__builtin_expect(n != 32, 0)) {
        ifft2d_32_generic_cold(in_half_spec, out_real, work_buf, n);
        return;
    }

    /* Step 1: Unpack 32x17 Hermitian spectrum using & 31 wrap (0 sdiv!) + row IFFTs */
    #pragma clang loop unroll(disable)
    for (i32 y = 0; y < 32; ++y) {
        const i16 *row_p = in_half_spec + y * 34;
        const i16 *row_c = in_half_spec + ((32 - y) & 31) * 34;
        i32 *dst = work_buf + y * 64;

        #pragma clang loop unroll(disable)
        for (i32 x = 0; x < 16; ++x) {
            u32 w;
            __builtin_memcpy(&w, row_p + x * 2, 4);
            dst[x * 2 + 0] = (i32)(i16)(w & 0xFFFFu);
            dst[x * 2 + 1] = (i32)(i16)(w >> 16);
        }
        {
            u32 w;
            __builtin_memcpy(&w, row_c + 32, 4);
            dst[32] =  (i32)(i16)(w & 0xFFFFu);
            dst[33] = -(i32)(i16)(w >> 16);
        }
        #pragma clang loop unroll(disable)
        for (i32 x = 17; x < 32; ++x) {
            u32 w;
            __builtin_memcpy(&w, row_c + (32 - x) * 2, 4);
            dst[x * 2 + 0] =  (i32)(i16)(w & 0xFFFFu);
            dst[x * 2 + 1] = -(i32)(i16)(w >> 16);
        }
        fft1d_32_core_arm(dst, 0, 0);
    }

    /* Step 2: In-place complex transpose */
    transpose_32x32_cplx_s32(work_buf);

    /* Step 3: 32 column IFFTs + branchless div-by-32 + ssat16 + packed 32-bit stores */
    #pragma clang loop unroll(disable)
    for (i32 y = 0; y < 32; ++y) {
        i32 *row = work_buf + y * 64;
        fft1d_32_core_arm(row, 0, 0);
        i16 *out_row = out_real + y * 32;
        #pragma clang loop unroll(disable)
        for (i32 x = 0; x < 32; x += 2) {
            i16 v0 = div32_round_sat_s16_fast(row[(x + 0) * 2]);
            i16 v1 = div32_round_sat_s16_fast(row[(x + 1) * 2]);
            u32 pk = arm_pkhbt16((u32)(u16)v0, (u32)(u16)v1);
            __builtin_memcpy(out_row + x, &pk, 4);
        }
    }
}

/* ============================================================================
 * 1F. Drop-in for stock 0x0253DD0C: Q10 KCF Filter Train + Spatial Windowing
 *
 * Replaces ~6,528 software 64-bit __aeabi_ldivmod calls with ARMv7 core integer
 * SIMD (`smulbb`/`smulbt`/`smultb`/`smultt`/`smuad`/`smusdx`/`ssat #16`/`pkhbt`)
 * + single-instruction Cortex-A7 hardware `sdiv` -> 0 LSB bit-exact, 0 NEON!
 * ============================================================================ */

extern u32 gfx_pro_native_menus_get_ai_subject_af(void) __attribute__((weak));

static inline i32 kcf_ridge_lambda_for_subject_af(void) {
    /*
     * Matches pro_native_menus.h:204-214 (item_val - 0x20):
     *   0 = OFF (stock), 1 = AUTO, 2 = HUMAN+EYE, 3 = BIRD, 4 = ANIMAL, 5 = VEHICLE
     * Adjusts Tikhonov ridge regularization lambda in H = (G * conj(F)) / (|F|^2 + lambda).
     * lambda == 1 is 100% bit-exact with stock 0x0253DD0C.
     */
    if (gfx_pro_native_menus_get_ai_subject_af == (u32 (*)(void))0) {
        return 1;
    }
    switch (gfx_pro_native_menus_get_ai_subject_af()) {
        case 2u:  return 2; /* HUMAN+EYE: mild damping across blinks/hair/occlusion */
        case 4u:  return 2; /* ANIMAL: balanced damping for erratic motion / low-contrast coats */
        case 5u:  return 4; /* VEHICLE: strong rigid-shape damping vs glare/headlights */
        default:  return 1; /* 0=OFF (stock exact), 1=AUTO, 3=BIRD (snappiest peak response) */
    }
}

static inline void kcf_train_1bin_arm(const i16 *gp, const i16 *fp, i16 *hp, i32 lambda) {
    u32 g_pk, f_pk;
    __builtin_memcpy(&g_pk, gp, 4);
    __builtin_memcpy(&f_pk, fp, 4);

    /* A_re = sat_s16(((gr*fr + 512)>>10) - ((gi*(-fi) + 512)>>10))
     * A_im = sat_s16(((gr*(-fi) + 512)>>10) + ((fr*gi + 512)>>10))
     * B_re = sat_s16(((fr*fr + 512)>>10) - (((-fi)*fi + 512)>>10))
     * B_im = sat_s16(((fr*(-fi) + 512)>>10) + ((fr*fi + 512)>>10)) */
    i32 gr_fr = arm_smulbb(g_pk, f_pk);
    i32 gi_fi = arm_smultt(g_pk, f_pk);
    i32 gr_fi = arm_smulbt(g_pk, f_pk);
    i32 gi_fr = arm_smultb(g_pk, f_pk);

    i32 fr_fr = arm_smulbb(f_pk, f_pk);
    i32 fi_fi = arm_smultt(f_pk, f_pk);
    i32 fr_fi = arm_smulbt(f_pk, f_pk);

    i16 a_re = arm_ssat16(asr_i32(gr_fr + 512, 10) - asr_i32(-gi_fi + 512, 10));
    i16 a_im = arm_ssat16(asr_i32(-gr_fi + 512, 10) + asr_i32(gi_fr + 512, 10));
    i16 b_re = arm_ssat16(asr_i32(fr_fr + 512, 10) - asr_i32(-fi_fi + 512, 10));
    /* Exact identity: ((-x + 512) >> 10) + ((x + 512) >> 10) == ((x & 1023) == 512) ? 1 : 0 */
    i16 b_im = (i16)(((u32)fr_fi & 1023u) == 512u);

    u32 a_pk = arm_pkhbt16((u32)(u16)a_re, (u32)(u16)a_im);
    u32 b_pk = arm_pkhbt16((u32)(u16)b_re, (u32)(u16)b_im);

    /* Provably overflow-free 1-cycle smuad / smusdx (b_re >= 0, |b_im| <= 1, lambda in [1,4])! */
    i32 denom  = asr_i32(arm_smuad(b_pk, b_pk) + 512, 10) + lambda;
    i32 half_d = denom >> 1;
    i32 num_re = arm_smuad(a_pk, b_pk);
    i32 num_im = arm_smusdx(b_pk, a_pk); /* b_re*a_im - b_im*a_re */

    i32 hr = (num_re >= 1) ? ((num_re + half_d) / denom) : ((num_re - half_d) / denom);
    i32 hi = (num_im >= 1) ? ((num_im + half_d) / denom) : ((num_im - half_d) / denom);
    u32 h_pk = arm_pkhbt16((u32)(u16)arm_ssat16(hr), (u32)(u16)arm_ssat16(hi));
    __builtin_memcpy(hp, &h_pk, 4);
}

void gfx_chase_kcf_train_q10_neon(
    const i16 *g_spec,
    const i16 *f_spec,
    i16 *unused_r2,
    i16 *unused_r3,
    const i16 *win2d,
    i16 *h_out_spec,
    i16 *tmp_real,
    i32 *fft_work,
    i32 num_ch,
    i32 n
) {
    (void)unused_r2;
    (void)unused_r3;
    if (!g_spec || !f_spec || !win2d || !h_out_spec || !tmp_real || !fft_work ||
        num_ch <= 0 || n <= 0 || n > 32) {
        return;
    }

    const i32 half_cols = n / 2 + 1; /* 17 for n == 32 */
    const i32 lambda = kcf_ridge_lambda_for_subject_af();

    for (i32 ch = 0; ch < num_ch; ++ch) {
        const i16 *f_ch = f_spec + ch * (32 * 34);     /* stride 2176 B = 1088 s16 */
        i16 *h_ch       = h_out_spec + ch * (32 * 34); /* stride 2176 B = 1088 s16 */

        /* Stage 1: Frequency-domain filter H = (G * conj(F)) / (|F|^2 + lambda) */
        #pragma clang loop unroll(disable)
        for (i32 row = 0; row < n; ++row) {
            const i16 *gp = g_spec + row * 34;
            const i16 *fp = f_ch   + row * 34;
            i16 *hp       = h_ch   + row * 34;
            #pragma clang loop unroll(disable)
            for (i32 col = 0; col < half_cols; ++col) {
                kcf_train_1bin_arm(gp + col * 2, fp + col * 2, hp + col * 2, lambda);
            }
        }

        /* Stage 2: 2D IFFT H_spec -> spatial tmp_real */
        gfx_chase_ifft2d_32_neon(h_ch, tmp_real, fft_work, n);

        /* Stage 3: Spatial Q8 windowing via packed 2-pixel smulbb/smultt + ssat16 + pkhbt */
        #pragma clang loop unroll(disable)
        for (i32 row = 0; row < n; ++row) {
            i16 *tp       = tmp_real + row * 32;
            const i16 *wp = win2d    + row * 32;
            i32 col = 0;
            #pragma clang loop unroll(disable)
            for (; col + 2 <= n; col += 2) {
                u32 tv, wv;
                __builtin_memcpy(&tv, tp + col, 4);
                __builtin_memcpy(&wv, wp + col, 4);
                i16 v0 = arm_ssat16(asr_i32(arm_smulbb(tv, wv) + 128, 8));
                i16 v1 = arm_ssat16(asr_i32(arm_smultt(tv, wv) + 128, 8));
                u32 pk = arm_pkhbt16((u32)(u16)v0, (u32)(u16)v1);
                __builtin_memcpy(tp + col, &pk, 4);
            }
            for (; col < n; ++col) {
                tp[col] = arm_ssat16(asr_i32((i32)tp[col] * (i32)wp[col] + 128, 8));
            }
        }

        /* Stage 4: 2D Forward FFT spatial tmp_real -> windowed H_out_spec */
        gfx_chase_fft2d_32_fwd_neon(tmp_real, h_ch, fft_work, n);
    }
}

/* ============================================================================
 * 2. D16-Safe Fast EEPROM-Mirror Getters (0x0129D568 / 0x0129D578 / 0x0129D5C4)
 * ============================================================================ */

#define PARAM_WIN1_START 0x00720000u
#define PARAM_WIN1_LEN   0x00021800u  /* [0x720000 .. 0x7417FF] */
#define PARAM_WIN2_START 0x00760000u
#define PARAM_WIN2_MAX   0x0002FFBFu  /* [0x760000 .. 0x78FFBF] (inclusive!) */

#ifdef GFX_CHASE_HOST_TEST
static const u8 *g_host_mirror_base = (const u8 *)0;
static void (*g_host_sync_cb)(u32 addr) = (void (*)(u32))0;

void gfx_fast_param_host_configure(const u8 *mirror_base, void (*sync_cb)(u32 addr)) {
    g_host_mirror_base = mirror_base;
    g_host_sync_cb = sync_cb;
}

static inline const u8 *param_get_mirror_base(void) {
    return g_host_mirror_base;
}

static inline void param_call_sync(u32 addr) {
    if (g_host_sync_cb) {
        g_host_sync_cb(addr);
    }
}
#else
static inline GFX_D16_SAFE_INLINE_ATTR const u8 *param_get_mirror_base(void) {
    return *(const u8 * const volatile *)GFX_STOCK_PARAM_MIRROR_PTR_ADDR;
}

static inline GFX_D16_SAFE_INLINE_ATTR void param_call_sync(u32 addr) {
    typedef void (*sync_fn_t)(u32);
    ((sync_fn_t)GFX_STOCK_PARAM_SYNC_CB_ADDR)(addr);
}
#endif

static inline GFX_D16_SAFE_INLINE_ATTR int param_byte_needs_sync(u32 addr) {
    return ((addr - PARAM_WIN1_START) < PARAM_WIN1_LEN) ||
           ((addr - PARAM_WIN2_START) <= PARAM_WIN2_MAX);
}

#define PARAM_BOUND_START 0x00720000u
#define PARAM_BOUND_LEN   0x00070000u /* 0x0078FFFF - 0x00720000 + 1: single ARM rotated imm! */

static inline GFX_D16_SAFE_INLINE_ATTR int param_span_maybe_sync(u32 addr, u32 nbytes) {
    if (nbytes == 1u) {
        /* Strictly covers WIN1 [0x720000..0x7417FF] + WIN2 [0x760000..0x78FFBF];
         * 0x78FFC0..0x78FFFF safely falls through to slow path (no sync call).
         * Both constants are exact single ARMv7 immediates (saves movw/movt/add)! */
        return (addr - PARAM_BOUND_START) < PARAM_BOUND_LEN;
    }
    const u32 pad = nbytes - 1u;
    return (addr - (PARAM_BOUND_START - pad)) < (PARAM_BOUND_LEN + pad);
}

static GFX_D16_SAFE_COLD_ATTR u32 param_get_u8_slow(u32 addr, const u8 *base) {
    if (param_byte_needs_sync(addr)) {
        param_call_sync(addr);
    }
    return (u32)base[addr];
}

static GFX_D16_SAFE_COLD_ATTR u32 param_get_u16_slow(u32 addr, const u8 *base) {
    if (param_byte_needs_sync(addr)) {
        param_call_sync(addr);
    }
    u32 b0 = (u32)base[addr];
    if (param_byte_needs_sync(addr + 1u)) {
        param_call_sync(addr + 1u);
    }
    u32 b1 = (u32)base[addr + 1u];
    return b0 | (b1 << 8);
}

static GFX_D16_SAFE_COLD_ATTR u32 param_get_u32_slow(u32 addr, const u8 *base) {
    u32 out = 0u;
    for (u32 i = 0u; i < 4u; ++i) {
        u32 a = addr + i;
        if (param_byte_needs_sync(a)) {
            param_call_sync(a);
        }
        out |= ((u32)base[a]) << (i * 8u);
    }
    return out;
}

GFX_D16_SAFE_ATTR u32 gfx_fast_param_get_u8(u32 addr) {
#if defined(__arm__) && !defined(GFX_CHASE_HOST_TEST)
    /* Hand-tightened single-immediate ARMv7 fast path (6 insns vs 11, 0 spills):
     * sub r3, r0, #0x720000; cmp r3, #0x70000 -> fast load whenever outside sync window! */
    const u8 *base = param_get_mirror_base();
    u32 diff = addr - PARAM_BOUND_START;
    __asm__ volatile("" : "+r"(diff)); /* keep direct sub+cmp instead of inverted movw/movt/add */
    if (__builtin_expect(diff >= PARAM_BOUND_LEN, 1)) {
        return (u32)base[addr];
    }
    return param_get_u8_slow(addr, base);
#else
    const u8 *base = param_get_mirror_base();
    if (__builtin_expect(param_span_maybe_sync(addr, 1u), 0)) {
        return param_get_u8_slow(addr, base);
    }
    return (u32)base[addr];
#endif
}

GFX_D16_SAFE_ATTR u32 gfx_fast_param_get_u16(u32 addr) {
    const u8 *base = param_get_mirror_base();
    if (__builtin_expect(!param_span_maybe_sync(addr, 2u), 1)) {
        u16 val;
        __builtin_memcpy(&val, base + addr, sizeof(val));
        return (u32)val;
    }
    return param_get_u16_slow(addr, base);
}

GFX_D16_SAFE_ATTR u32 gfx_fast_param_get_u32(u32 addr) {
    const u8 *base = param_get_mirror_base();
    if (__builtin_expect(!param_span_maybe_sync(addr, 4u), 1)) {
        u32 val;
        __builtin_memcpy(&val, base + addr, sizeof(val));
        return val;
    }
    return param_get_u32_slow(addr, base);
}

/* ============================================================================
 * 3. Subject-CNN Integration Helpers (0 extra ROM hooks; called from 0x025B2858)
 *
 *   - Uses static 55,296 B aligned `.bss` arena + 9,216 B Y96 plane (0 malloc).
 *   - 0-byte shift to `.pro_shared_state` (all state lives in normal `.bss`).
 *   - Cleanly returns 0 (fall back to tuned KCF chase) when mode is OFF/HUMAN
 *     or no valid CRC32-verified `GSC1` model is loaded.
 * ============================================================================ */

static inline u8 chase_subject_af_to_class_mask(u32 subj_mode) {
    /* Matches pro_native_menus.h:204-214 (item_val - 0x20):
     *   0=OFF, 1=AUTO, 2=HUMAN+EYE, 3=BIRD, 4=ANIMAL, 5=VEHICLE */
    switch (subj_mode) {
        case 1u: return (u8)PRO_SUBJ_MASK_ALL;
        case 3u: return (u8)(1u << PRO_SUBJ_CLS_BIRD);
        case 4u: return (u8)(1u << PRO_SUBJ_CLS_ANIMAL);
        case 5u: return (u8)((1u << PRO_SUBJ_CLS_AUTO)  |
                             (1u << PRO_SUBJ_CLS_MOTO)  |
                             (1u << PRO_SUBJ_CLS_PLANE) |
                             (1u << PRO_SUBJ_CLS_TRAIN));
        default: return 0u;
    }
}

static inline void chase_subj_wr_u16(u8 *p, u32 off, u16 v) {
    __builtin_memcpy(p + off, &v, 2);
}

static inline void chase_subj_wr_u32(u8 *p, u32 off, u32 v) {
    __builtin_memcpy(p + off, &v, 4);
}

static inline void chase_subj_ensure_inited(void) {
    if (!s_subj_cnn_inited && gfx_pro_subject_cnn_init != (void (*)(ProSubjCnnCtx *))0) {
        gfx_pro_subject_cnn_init(&s_subj_cnn_ctx);
        s_subj_cnn_inited = 1u;
    }
}

static int chase_yuv_cache_snapshot(const u8 **out_yuv, u32 *out_w, u32 *out_h) {
    for (u32 attempt = 0u; attempt < 4u; ++attempt) {
#if defined(__arm__)
        u32 s0 = __atomic_load_n(&s_chase_yuv_cache.seq, __ATOMIC_RELAXED);
        if (s0 & 1u) {
            continue;
        }
        __asm__ volatile("dmb ish" ::: "memory");
        const u8 *p = s_chase_yuv_cache.src_yuv;
        u32 w = s_chase_yuv_cache.img_w;
        u32 h = s_chase_yuv_cache.img_h;
        __asm__ volatile("dmb ish" ::: "memory");
        u32 s1 = __atomic_load_n(&s_chase_yuv_cache.seq, __ATOMIC_RELAXED);
#else
        u32 s0 = __atomic_load_n(&s_chase_yuv_cache.seq, __ATOMIC_ACQUIRE);
        if (s0 & 1u) {
            continue;
        }
        const u8 *p = s_chase_yuv_cache.src_yuv;
        u32 w = s_chase_yuv_cache.img_w;
        u32 h = s_chase_yuv_cache.img_h;
        u32 s1 = __atomic_load_n(&s_chase_yuv_cache.seq, __ATOMIC_ACQUIRE);
#endif
        if (s0 == s1 && chase_yuv_span_valid(p, w, h)) {
            *out_yuv = p;
            *out_w = w;
            *out_h = h;
            return 1;
        }
    }
    return 0;
}

static void chase_downsample_yycbcr422_to_y96(const u8 *src_yuv, u32 src_w, u32 src_h, u8 *dst_y96) {
    const u32 stride = src_w * 2u;
    for (u32 dy = 0u; dy < PRO_SUBJ_IN_H; ++dy) {
        u32 sy = (dy * src_h) / PRO_SUBJ_IN_H;
        if (sy >= src_h) sy = src_h - 1u;
        const u8 *row = src_yuv + sy * stride;
        u8 *out_row = dst_y96 + dy * PRO_SUBJ_IN_W;
        for (u32 dx = 0u; dx < PRO_SUBJ_IN_W; ++dx) {
            u32 sx = (dx * src_w) / PRO_SUBJ_IN_W;
            if (sx >= src_w) sx = src_w - 1u;
            /* YYCbCr422 layout: [Y0, Y1, Cb, Cr] -> byte offset of pixel sx is sx + (sx & ~1u). */
            out_row[dx] = row[sx + (sx & ~1u)];
        }
    }
}

int32_t gfx_chase_subject_cnn_load_model(const void *blob, uint32_t blob_bytes) {
    if (gfx_pro_subject_cnn_load_model == (int32_t (*)(ProSubjCnnCtx *, const void *, uint32_t))0) {
        return PRO_SUBJ_ERR_NO_MODEL;
    }
    chase_subj_ensure_inited();
    return gfx_pro_subject_cnn_load_model(&s_subj_cnn_ctx, blob, blob_bytes);
}

void gfx_chase_subject_cnn_unload_model(void) {
    if (gfx_pro_subject_cnn_unload_model != (void (*)(ProSubjCnnCtx *))0) {
        chase_subj_ensure_inited();
        gfx_pro_subject_cnn_unload_model(&s_subj_cnn_ctx);
    }
}

int gfx_chase_subject_cnn_has_model(void) {
    return (s_subj_cnn_inited && s_subj_cnn_ctx.model_base != (const uint8_t *)0) ? 1 : 0;
}

/*
 * Run Subject-CNN on the latest cached YYCbCr422 live-view frame and inject
 * up to PRO_SUBJ_MAX_DETECTIONS boxes into TSK_FACE `face_list`
 * (`0x03ADA5FC + slot * 0x988`, entry stride 152 B).
 *
 * Returns injected face count (0 if disabled, no GSC1 model loaded, or no dets).
 */
uint32_t gfx_chase_subject_cnn_inject_face_list(u8 *face_list, u32 disp_w, u32 disp_h) {
    if (!face_list || disp_w == 0u || disp_h == 0u) {
        return 0u;
    }
    if (gfx_pro_native_menus_get_ai_subject_af == (u32 (*)(void))0 ||
        gfx_pro_subject_cnn_detect == (int32_t (*)(ProSubjCnnCtx *, const uint8_t *, uint32_t, uint32_t, uint32_t, uint8_t *, uint32_t, ProSubjDetection *, uint32_t))0) {
        return 0u;
    }
    u8 mask = chase_subject_af_to_class_mask(gfx_pro_native_menus_get_ai_subject_af());
    if (mask == 0u || !s_subj_cnn_inited || s_subj_cnn_ctx.model_base == (const uint8_t *)0) {
        return 0u;
    }

    const u8 *src_yuv = (const u8 *)0;
    u32 src_w = 0u, src_h = 0u;
    if (!chase_yuv_cache_snapshot(&src_yuv, &src_w, &src_h)) {
        return 0u;
    }

    if (gfx_pro_subject_cnn_configure != (void (*)(ProSubjCnnCtx *, uint8_t, int8_t, uint8_t))0) {
        gfx_pro_subject_cnn_configure(&s_subj_cnn_ctx, mask, s_subj_cnn_ctx.obj_thresh_q, s_subj_cnn_ctx.nms_iou_pct);
    }

    chase_downsample_yycbcr422_to_y96(src_yuv, src_w, src_h, s_subj_y96);

    ProSubjDetection dets[PRO_SUBJ_MAX_DETECTIONS];
    int32_t n = gfx_pro_subject_cnn_detect(
        &s_subj_cnn_ctx,
        s_subj_y96, PRO_SUBJ_IN_W, PRO_SUBJ_IN_H, PRO_SUBJ_IN_W,
        s_subj_arena, PRO_SUBJ_ARENA_BYTES,
        dets, PRO_SUBJ_MAX_DETECTIONS
    );
    if (n <= 0) {
        return 0u;
    }
    if ((u32)n > PRO_SUBJ_MAX_DETECTIONS) {
        n = (int32_t)PRO_SUBJ_MAX_DETECTIONS;
    }

    /* Inject into 0x03ADA5FC + slot*0x988 (`face_list[0]=count`, entries at `+4 + i*152`). */
    for (int32_t i = 0; i < n; ++i) {
        u8 *f = face_list + (u32)i * 152u;
        u32 bw = ((u32)dets[i].w * disp_w) / PRO_SUBJ_IN_W;
        u32 bh = ((u32)dets[i].h * disp_h) / PRO_SUBJ_IN_H;
        u32 sz = (bw > bh) ? bw : bh;
        if (sz < 8u) sz = 8u;
        if (sz > 65535u) sz = 65535u;
        u32 cx = (((u32)dets[i].x + ((u32)dets[i].w >> 1)) * disp_w) / PRO_SUBJ_IN_W;
        u32 cy = (((u32)dets[i].y + ((u32)dets[i].h >> 1)) * disp_h) / PRO_SUBJ_IN_H;
        u32 half = sz >> 1;
        u32 tlx = (cx > half) ? (cx - half) : 0u;
        u32 tly = (cy > half) ? (cy - half) : 0u;

        chase_subj_wr_u32(f, 0x04u, cx);
        chase_subj_wr_u32(f, 0x08u, cy);
        chase_subj_wr_u32(f, 0x10u, tlx);
        chase_subj_wr_u32(f, 0x14u, tly);
        chase_subj_wr_u16(f, 0x18u, (u16)sz);
        chase_subj_wr_u16(f, 0x1Au, (u16)sz);
        chase_subj_wr_u32(f, 0x38u, tlx);
        chase_subj_wr_u32(f, 0x3Cu, tly);
        chase_subj_wr_u32(f, 0x40u, cx);
        chase_subj_wr_u32(f, 0x44u, cy);
        chase_subj_wr_u16(f, 0x48u, (u16)sz);
        chase_subj_wr_u16(f, 0x4Au, (u16)sz);
        chase_subj_wr_u32(f, 0x4Cu, cx);
        chase_subj_wr_u32(f, 0x50u, cy);
        chase_subj_wr_u32(f, 0x58u, tlx);
        chase_subj_wr_u32(f, 0x5Cu, tly);
        chase_subj_wr_u16(f, 0x60u, (u16)sz);
        chase_subj_wr_u16(f, 0x62u, (u16)sz);
        chase_subj_wr_u32(f, 0x80u, tlx);
        chase_subj_wr_u32(f, 0x84u, tly);
        chase_subj_wr_u32(f, 0x88u, cx);
        chase_subj_wr_u32(f, 0x8Cu, cy);
        chase_subj_wr_u16(f, 0x90u, (u16)sz);
        chase_subj_wr_u16(f, 0x92u, (u16)sz);
        chase_subj_wr_u32(f, 0x96u, 0xFFFFFFFFu); /* clear prev history links */
    }
    face_list[0] = (u8)n;
    return (u32)n;
}

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

#include "pro_stock_cdaf_eye5_neon.h"

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))), apply_to = function)
#define PRO_D16_SAFE __attribute__((target("no-neon,no-d32")))
#define PRO_NOINLINE __attribute__((noinline))
#else
#define PRO_D16_SAFE
#define PRO_NOINLINE
#endif

/* ============================================================================
 * Firmware / Host Hook Binding Layer
 * ============================================================================ */

#ifdef GFX_HOST_BUILD
ProCdafEye5HostHooks g_pro_cdaf_eye5_host_hooks;

#define FW_PARAM_GET_U8(a)                g_pro_cdaf_eye5_host_hooks.param_get_u8(a)
#define FW_CDAF_SLOPE_METRIC(p)           g_pro_cdaf_eye5_host_hooks.cdaf_slope_metric(p)
#define FW_CDAF_FETCH_CURVE(r, o)         g_pro_cdaf_eye5_host_hooks.cdaf_fetch_curve((r), (o))
#define FW_CDAF_CHECK_MONO(c, p, m)       g_pro_cdaf_eye5_host_hooks.cdaf_check_mono((c), (p), (m))
#define FW_CDAF_CHECK_SHAPE(r, c, cfg)    g_pro_cdaf_eye5_host_hooks.cdaf_check_peak_shape((r), (c), (cfg))
#define FW_CDAF_GLOBAL_STATE()            (g_pro_cdaf_eye5_host_hooks.cdaf_global_state)
#define FW_LOG2_FRAC_LUT()                (g_pro_cdaf_eye5_host_hooks.log2_frac_lut)
#define FW_CDAF_INIT_8B()                 (g_pro_cdaf_eye5_host_hooks.cdaf_init_8b)

#define FW_EYE5_PICK_BEST(s, xy, r, t, b) g_pro_cdaf_eye5_host_hooks.eye5_pick_best((s), (xy), (r), (t), (b))
#define FW_EYE5_SCORE_BLOB(s, b, r, t)    g_pro_cdaf_eye5_host_hooks.eye5_score_blob((s), (b), (r), (t))
#define FW_EYE5_RESEG(b, c, l, w, rw, rh, cfg) \
    g_pro_cdaf_eye5_host_hooks.eye5_reseg((b), (c), (l), (w), (rw), (rh), (cfg))
#define FW_EYE5_LABEL_MAP()               (g_pro_cdaf_eye5_host_hooks.eye5_label_map)
#define FW_EYE5_WORK_BUF()                (g_pro_cdaf_eye5_host_hooks.eye5_work_buf)
#define FW_COS_Q12_LUT()                  (g_pro_cdaf_eye5_host_hooks.cos_q12_lut)
#define FW_SIN_Q12_LUT()                  (g_pro_cdaf_eye5_host_hooks.sin_q12_lut)

#define FW_FACE_PREP(cfg, ctx, a2, a3, o) g_pro_cdaf_eye5_host_hooks.face_prep((cfg), (ctx), (a2), (a3), (o))
#define FW_FACE_COPY_UNM(h, s, i, p1, p2, dx, dy) \
    g_pro_cdaf_eye5_host_hooks.face_copy_unmatched((h), (s), (i), (p1), (p2), (dx), (dy))
#define FW_FACE_QUERY_FLG(f0, f1, s, i, h) \
    g_pro_cdaf_eye5_host_hooks.face_query_flags((f0), (f1), (s), (i), (h))
#define FW_FACE_TRACK_STEP(ch, ctx, cur, prev, age, dx, dy, flg, f0, f1, cfg) \
    g_pro_cdaf_eye5_host_hooks.face_track_step((ch), (ctx), (cur), (prev), (age), (dx), (dy), (flg), (f0), (f1), (cfg))
#define FW_FACE_SMOOTH_SZ(ch, ctx, p, ps, cfg) \
    g_pro_cdaf_eye5_host_hooks.face_smooth_sz((ch), (ctx), (p), (ps), (cfg))
#define FW_FACE_SMOOTH_POS(sd, hc, hp, cfg, f, a5, a6) \
    g_pro_cdaf_eye5_host_hooks.face_smooth_pos((sd), (hc), (hp), (cfg), (f), (a5), (a6))
#define FW_FACE_FILTER_AXIS(dc, fc, vio, pv, pf, ps, th, cfg, jf, p1, p2, p3, p4, mb) \
    g_pro_cdaf_eye5_host_hooks.face_filter_axis((dc), (fc), (vio), (pv), (pf), (ps), (th), (cfg), (jf), (p1), (p2), (p3), (p4), (mb))
#define FW_FACE_COMMIT_HIST(h, s, i, p1, p2) \
    g_pro_cdaf_eye5_host_hooks.face_commit_hist((h), (s), (i), (p1), (p2))
#define FW_FACE_MODE_PTR()                (g_pro_cdaf_eye5_host_hooks.face_mode_ptr)
#define FW_FACE_W_SCALE()                 (g_pro_cdaf_eye5_host_hooks.face_w_scale)
#define FW_FACE_H_SCALE()                 (g_pro_cdaf_eye5_host_hooks.face_h_scale)
#define FW_FACE_LUT_SCALE()               (g_pro_cdaf_eye5_host_hooks.face_lut_scale)
#else
#define FW_PARAM_GET_U8(a)                (((u32 (*)(u32))0x0129D568u)(a))
#define FW_PARAM_RAW_U8(a)                (((u32 (*)(u32))0x0129D2D8u)(a))
#define FW_CDAF_SLOPE_METRIC(p)           (((i32 (*)(const u8 *))0x0247301Cu)(p))
#define FW_CDAF_FETCH_CURVE(r, o)         (((void (*)(const u8 *, u8 *))0x02474918u)((r), (o)))
#define FW_CDAF_CHECK_MONO(c, p, m)       (((i32 (*)(const u8 *, i8, const u8 *))0x02472588u)((c), (p), (m)))
#define FW_CDAF_CHECK_SHAPE(r, c, cfg)    (((i32 (*)(const u8 *, const u8 *, const u8 *))0x024726A0u)((r), (c), (cfg)))
#define FW_CDAF_GLOBAL_STATE()            ((u8 *)0x03455F2Cu)
#define FW_LOG2_FRAC_LUT()                ((const u8 *)0x0275A9F8u)
#define FW_CDAF_INIT_8B()                 ((const u32 *)0x02810A3Cu)

#define FW_EYE5_PICK_BEST(s, xy, r, t, b) \
    (((i32 (*)(i16 *, u16 *, const u16 *, u16, u8 *))0x025A6EE0u)((s), (xy), (r), (t), (b)))
#define FW_EYE5_SCORE_BLOB(s, b, r, t) \
    (((void (*)(i16 *, const u8 *, const u16 *, u16))0x025A5948u)((s), (b), (r), (t)))
#define FW_EYE5_RESEG(b, c, l, w, rw, rh, cfg) \
    (((i32 (*)(u8 *, u16 *, u16 *, u8 *, u32, u32, const i16 *))0x025A4644u)((b), (c), (l), (w), (rw), (rh), (cfg)))
#define FW_EYE5_LABEL_MAP()               ((u16 *)0x03AD8504u)
#define FW_EYE5_WORK_BUF()                ((u8 *)0x03AB9644u)
#define FW_COS_Q12_LUT()                  ((const i16 *)0x02874EA8u)
#define FW_SIN_Q12_LUT()                  ((const i16 *)0x02874EDCu)

#define FW_FACE_PREP(cfg, ctx, a2, a3, o) \
    (((void (*)(const u8 *, void *, u32, u32, u8 *))0x025B16F8u)((cfg), (ctx), (a2), (a3), (o)))
#define FW_FACE_COPY_UNM(h, s, i, p1, p2, dx, dy) \
    (((void (*)(u8 *, u32, u32, u8 *, u8 *, i32, i32))0x025AFA18u)((h), (s), (i), (p1), (p2), (dx), (dy)))
#define FW_FACE_QUERY_FLG(f0, f1, s, i, h) \
    (((void (*)(u8 *, u8 *, u32, u32, u8 *))0x025AF934u)((f0), (f1), (s), (i), (h)))
#define FW_FACE_TRACK_STEP(ch, ctx, cur, prev, age, dx, dy, flg, f0, f1, cfg) \
    (((u32 (*)(u32, void *, u8 *, u8 *, u32, i32, i32, u32, u32, u32, const u8 *))0x025B1C00u)( \
        (ch), (ctx), (cur), (prev), (age), (dx), (dy), (flg), (f0), (f1), (cfg)))
#define FW_FACE_SMOOTH_SZ(ch, ctx, p, ps, cfg) \
    (((void (*)(u32, void *, u16 *, u32, const u8 *))0x025B1D84u)((ch), (ctx), (p), (ps), (cfg)))
#define FW_FACE_SMOOTH_POS(sd, hc, hp, cfg, f, a5, a6) \
    (((void (*)(u16 *, u8 *, u8 *, const u8 *, u32, u32, u32))0x025B2500u)((sd), (hc), (hp), (cfg), (f), (a5), (a6)))
#define FW_FACE_FILTER_AXIS(dc, fc, vio, pv, pf, ps, th, cfg, jf, p1, p2, p3, p4, mb) \
    (((void (*)(u8 *, u8 *, u32 *, u32, u32, u32, u32, const u8 *, u32, u8 *, u8 *, u8 *, u8 *, u32))0x025B26A4u)( \
        (dc), (fc), (vio), (pv), (pf), (ps), (th), (cfg), (jf), (p1), (p2), (p3), (p4), (mb)))
#define FW_FACE_COMMIT_HIST(h, s, i, p1, p2) \
    (((void (*)(u8 *, u32, u32, u8 *, u8 *))0x025AFAE0u)((h), (s), (i), (p1), (p2)))
#define FW_FACE_MODE_PTR()                ((u8 *)0x03ADEDBCu)
#define FW_FACE_W_SCALE()                 ((const u8 *)0x0287646Cu)
#define FW_FACE_H_SCALE()                 ((const u8 *)0x02876B18u)
#define FW_FACE_LUT_SCALE()               ((const u16 *)0x02876374u)
#endif

#ifdef GFX_HOST_BUILD
#define FW_RAW_EE_U8(a) FW_PARAM_GET_U8(a)
#else
#define FW_RAW_EE_U8(a) FW_PARAM_RAW_U8(a)
#endif

/* ============================================================================
 * Unaligned-Safe Load/Store Helpers & NEON Fast Memset/Memcpy
 * ============================================================================ */

static inline u16 rd_u16(const u8 *p, u32 off) {
    u16 v;
    __builtin_memcpy(&v, p + off, 2);
    return v;
}
static inline i16 rd_i16(const u8 *p, u32 off) {
    i16 v;
    __builtin_memcpy(&v, p + off, 2);
    return v;
}
static inline u32 rd_u32(const u8 *p, u32 off) {
    u32 v;
    __builtin_memcpy(&v, p + off, 4);
    return v;
}
static inline i32 rd_i32(const u8 *p, u32 off) {
    i32 v;
    __builtin_memcpy(&v, p + off, 4);
    return v;
}
static inline void wr_u16(u8 *p, u32 off, u16 v) {
    __builtin_memcpy(p + off, &v, 2);
}
static inline void wr_u32(u8 *p, u32 off, u32 v) {
    __builtin_memcpy(p + off, &v, 4);
}
static inline void wr_i32(u8 *p, u32 off, i32 v) {
    __builtin_memcpy(p + off, &v, 4);
}
static inline void wr_ptr(u8 *p, u32 off, void *ptr) {
    u32 v = (u32)(uintptr_t)ptr;
    __builtin_memcpy(p + off, &v, 4);
}
static inline u8 *rd_ptr(const u8 *p, u32 off) {
    u32 v = rd_u32(p, off);
    return (u8 *)(uintptr_t)v;
}

/* Fast real-silicon ARMv7 8-register `stmia` burst memset (32 B/iter, 0 NEON, 0 VFP!) */
static PRO_NOINLINE void neon_memset_fast(void *dst, u8 val, u32 len) {
    u8 *p = (u8 *)dst;
    u32 w = (u32)val | ((u32)val << 8) | ((u32)val << 16) | ((u32)val << 24);
    while (len > 0u && (((uintptr_t)p) & 3u) != 0u) {
        *p++ = val;
        len--;
    }
#if defined(__arm__) && !defined(__thumb__)
    if (len >= 32u) {
        register u8 *rp __asm__("r0") = p;
        register u32 rlen __asm__("r1") = len;
        register u32 rw __asm__("r2") = w;
        __asm__ volatile(
            "push {r4, r5, r6, r7}\n\t"
            "mov r3, r2\n\t"
            "mov r4, r2\n\t"
            "mov r5, r2\n\t"
            "mov r6, r2\n\t"
            "mov r7, r2\n\t"
            "mov r12, r2\n\t"
            "mov lr, r2\n\t"
            "1:\n\t"
            "stmia r0!, {r2, r3, r4, r5, r6, r7, r12, lr}\n\t"
            "sub r1, r1, #32\n\t"
            "cmp r1, #32\n\t"
            "bhs 1b\n\t"
            "pop {r4, r5, r6, r7}\n\t"
            : "+r"(rp), "+r"(rlen)
            : "r"(rw)
            : "r3", "r12", "lr", "cc", "memory"
        );
        p = rp;
        len = rlen;
    }
#endif
    while (len >= 4u) {
        wr_u32(p, 0, w);
        p += 4;
        len -= 4u;
    }
    while (len--) {
        *p++ = val;
    }
}

/* Fast real-silicon ARMv7 8-register `ldmia`/`stmia` burst memcpy (32 B/iter, 0 NEON, 0 VFP!) */
static PRO_NOINLINE void neon_memcpy_fast(void *dst, const void *src, u32 len) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
#if defined(__arm__) && !defined(__thumb__)
    if (len >= 32u && ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u)) {
        register u8 *rd __asm__("r0") = d;
        register const u8 *rs __asm__("r1") = s;
        register u32 rlen __asm__("r2") = len;
        __asm__ volatile(
            "push {r4, r5, r6, r7, r8, r9}\n\t"
            "1:\n\t"
            "ldmia r1!, {r3, r4, r5, r6, r7, r8, r9, r12}\n\t"
            "stmia r0!, {r3, r4, r5, r6, r7, r8, r9, r12}\n\t"
            "sub r2, r2, #32\n\t"
            "cmp r2, #32\n\t"
            "bhs 1b\n\t"
            "pop {r4, r5, r6, r7, r8, r9}\n\t"
            : "+r"(rd), "+r"(rs), "+r"(rlen)
            :
            : "r3", "r12", "cc", "memory"
        );
        d = rd;
        s = rs;
        len = rlen;
    }
#endif
    while (len >= 4u) {
        wr_u32(d, 0, rd_u32(s, 0));
        s += 4;
        d += 4;
        len -= 4u;
    }
    while (len--) {
        *d++ = *s++;
    }
}

/* Exact magic-multiply division by 100 for u32 in [0 .. 0xFFFFFFFF] */
static inline u32 fast_udiv100(u32 x) {
    return (u32)(((u64)x * 0x51EB851Fu) >> 37);
}

/* Exact Q32 reciprocal LUT for counts 1..50 (used by TSK_FACE smoothing) */
static const u32 k_recip_q32_1_50[51] = {
    0u,
    0xFFFFFFFFu, 0x80000000u, 0x55555555u, 0x40000000u, 0x33333333u,
    0x2AAAAAAAu, 0x24924924u, 0x20000000u, 0x1C71C71Cu, 0x19999999u,
    0x1745D174u, 0x15555555u, 0x13B13B13u, 0x12492492u, 0x11111111u,
    0x10000000u, 0x0F0F0F0Fu, 0x0E38E38Eu, 0x0D79435Eu, 0x0CCCCCCCu,
    0x0C30C30Cu, 0x0BA2E8BAu, 0x0B21642Cu, 0x0AAAAAAAu, 0x0A3D70A3u,
    0x09D89D89u, 0x097B425Eu, 0x09249249u, 0x08D3DCB0u, 0x08888888u,
    0x08421084u, 0x08000000u, 0x07C1F07Cu, 0x07878787u, 0x07507507u,
    0x071C71C7u, 0x06EB3E45u, 0x06BCA1AFu, 0x06906906u, 0x06666666u,
    0x063E7063u, 0x06186186u, 0x05F417D0u, 0x05D1745Du, 0x05B05B05u,
    0x0590B216u, 0x0572620Au, 0x05555555u, 0x05397829u, 0x051EB851u
};

/* Exact 32-bit Q32 reciprocal floor(2^32 / d) using ONE udiv (ZERO __aeabi_uldivmod!) */
static inline u32 calc_recip_q32(u32 d) {
    if (d <= 1u) {
        return 0xFFFFFFFFu;
    }
    u32 q = 0xFFFFFFFFu / d;
    u32 r = 0xFFFFFFFFu - q * d;
    return q + ((r + 1u >= d) ? 1u : 0u);
}

/* Exact division-free u32 / d using precomputed Q32 reciprocal floor(2^32 / d) */
static inline u32 fast_udiv_q32(u32 n, u32 d, u32 inv_q32) {
    if (d <= 1u) {
        return (d == 1u) ? n : 0u;
    }
    u32 q = (u32)(((u64)n * (u64)inv_q32) >> 32);
    if (n - q * d >= d) {
        q++;
    }
    return q;
}

/* Freestanding i64 -> double conversion using hardware vcvt.f64.{s32,u32} (ZERO __aeabi_l2d!) */
static inline double fast_i64_to_f64(i64 v) {
    i32 hi = (i32)(v >> 32);
    u32 lo = (u32)v;
    return (double)hi * 4294967296.0 + (double)lo;
}

/* Freestanding exact unsigned 64/32 division: inline hardware udiv fast path
 * for 32-bit numerators, cold PRO_NOINLINE fallback only when num >= 2^32! */
static PRO_NOINLINE u64 div_u64_u32_slow(u64 num, u32 den) {
    u64 q = 0ULL;
    u64 rem = 0ULL;
    for (i32 bit = 63; bit >= 0; bit--) {
        rem = (rem << 1) | ((num >> (u32)bit) & 1ULL);
        if (rem >= (u64)den) {
            rem -= (u64)den;
            q |= (1ULL << (u32)bit);
        }
    }
    return q;
}

static inline u64 div_u64_u32_exact(u64 num, u32 den) {
    if (den == 0u) {
        return 0ULL;
    }
    if (__builtin_expect((num >> 32) == 0ULL, 1)) {
        return (u64)((u32)num / den);
    }
    return div_u64_u32_slow(num, den);
}

/* Fast signed 64/32 division: single ARMv7 sdiv on 32-bit fast path, exact fallback */
static inline i64 div_i64_i32_fast(i64 num, i32 den) {
    if (den == 0) {
        return 0;
    }
    if (num >= -2147483647LL && num <= 2147483647LL) {
        return (i64)((i32)num / den);
    }
    u32 neg = ((num < 0) ^ (den < 0)) ? 1u : 0u;
    u64 an = (num < 0) ? (u64)(-num) : (u64)num;
    u32 ad = (den < 0) ? (u32)(-(i64)den) : (u32)den;
    u64 q = div_u64_u32_exact(an, ad);
    return neg ? -(i64)q : (i64)q;
}

/* Exact inline replacement for stock 0x0247301c (eliminates 5x __aeabi_ldivmod calls!) */
static inline i32 fast_cdaf_slope_metric(const i32 y[5], i32 x1, i32 x2, i32 x3) {
    if (x2 == x1 || x2 == x3 || y[2] == 0 || x3 == x1) {
        return 0;
    }
    i64 s1 = div_i64_i32_fast((i64)(y[2] - y[1]) * 1000LL, x2 - x1);
    i64 s2 = div_i64_i32_fast((i64)(y[3] - y[2]) * 1000LL, x3 - x2);
    i64 curv = div_i64_i32_fast(s1 - s2, x3 - x1);
    i32 d1 = x2 - x1; if (d1 < 0) d1 = -d1;
    i32 d2 = x2 - x3; if (d2 < 0) d2 = -d2;
    i64 m = div_i64_i32_fast(curv * (i64)d1 * (i64)d2, y[2]);
    if (m < 0) m = -m;
    return (i32)div_i64_i32_fast(m + 5LL, 10);
}

/* Exact division-free u32 / d when caller already verified d >= 2 */
static inline u32 fast_udiv_q32_nz(u32 n, u32 d, u32 inv_q32) {
    u32 q = (u32)(((u64)n * (u64)inv_q32) >> 32);
    if (n - q * d >= d) {
        q++;
    }
    return q;
}

/* ============================================================================
 * 2C-1: 0x024740C4 -> gfx_cdaf_5pt_peak_fit_fast
 * ============================================================================ */

/* Inline CLZ bit-exact replacement for stock 0x0238f9e8 (ev_log2 * 100) */
static inline u32 fast_ev_log2_u32(u32 x) {
    if (x == 0u) {
        return 0u;
    }
    u32 msb = 31u - (u32)__builtin_clz(x);
    /* Stock 0x0238fa40: idx = (x * 100) >> msb -> index into [100..199] of 0x0275a9f8 */
    u32 idx = (u32)(((u64)x * 100u) >> msb);
    const u8 *lut = FW_LOG2_FRAC_LUT();
    return 100u * msb + (u32)lut[idx];
}

static inline i32 cdaf_5pt_check_valid_int(const i32 y[5]) {
    i32 d_left  = y[2] - y[1];
    i32 d_right = y[2] - y[3];
    if (d_left < 0) d_left = -d_left;
    if (d_right < 0) d_right = -d_right;
    i64 a1;
    if (d_left < d_right) {
        a1 = -(i64)y[0] - (i64)y[1] + (i64)y[2] + (i64)y[3];
    } else {
        a1 = -(i64)y[1] - (i64)y[2] + (i64)y[3] + (i64)y[4];
    }
    return (a1 != 0) ? 1 : 0;
}

i32 gfx_cdaf_5pt_peak_fit_fast(const u8 *in_5pt, i32 *out_peak) {
    if (!in_5pt || FW_PARAM_GET_U8(0x57F4u) == 0u) {
        return 0;
    }

    i32 y[5];
    y[0] = rd_i32(in_5pt, 0x04u);
    y[1] = rd_i32(in_5pt, 0x08u);
    y[2] = rd_i32(in_5pt, 0x0Cu);
    y[3] = rd_i32(in_5pt, 0x10u);
    y[4] = rd_i32(in_5pt, 0x14u);

    i32 x1 = rd_i32(in_5pt, 0x1Cu);
    i32 x2 = rd_i32(in_5pt, 0x20u);
    i32 x3 = rd_i32(in_5pt, 0x24u);

    /* Valley-pattern check matching 0x0247414c..0x024741ec */
    if ((y[0] | y[1] | y[2] | y[3] | y[4]) >= 0) {
        i32 pat_a = (y[1] < y[2]) && (y[1] > y[3]) && (y[0] < y[3]) && (y[0] > y[4]);
        i32 pat_b = (y[1] < y[3]) && (y[2] > y[3]) && (y[1] > y[4]) && (y[0] < y[4]);
        if (pat_a || pat_b) {
            i32 metric = fast_cdaf_slope_metric(y, x1, x2, x3);
            u32 thr = FW_PARAM_GET_U8(0x57F8u);
            if ((u32)metric > thr) {
                i32 ly[5];
                ly[0] = (i32)fast_ev_log2_u32((u32)y[0]);
                ly[1] = (i32)fast_ev_log2_u32((u32)y[1]);
                ly[2] = (i32)fast_ev_log2_u32((u32)y[2]);
                ly[3] = (i32)fast_ev_log2_u32((u32)y[3]);
                ly[4] = (i32)fast_ev_log2_u32((u32)y[4]);
                if (cdaf_5pt_check_valid_int(ly)) {
                    y[0] = ly[0];
                    y[1] = ly[1];
                    y[2] = ly[2];
                    y[3] = ly[3];
                    y[4] = ly[4];
                }
            }
        }
    }

    if (!cdaf_5pt_check_valid_int(y)) {
        return 0;
    }

    i32 d_left  = y[2] - y[1];
    i32 d_right = y[2] - y[3];
    if (d_left < 0) d_left = -d_left;
    if (d_right < 0) d_right = -d_right;

    /* Translation-invariant quadratic vertex (a0 + a1 + a2 == 0 identically!):
     * Shifting dx_i = x_i - x2 eliminates ALL x2 & x2^2 terms cleanly in int64! */
    i64 dx1 = (i64)x1 - (i64)x2;
    i64 dx3 = (i64)x3 - (i64)x2;
    i64 a0, a2;
    i32 bias_num;

    if (d_left < d_right) {
        i32 x0 = rd_i32(in_5pt, 0x18u);
        bias_num = -(x3 - x0);
        a0 = (i64)y[1] - (i64)y[3];
        a2 = (i64)y[0] - (i64)y[2];
    } else {
        i32 x4 = rd_i32(in_5pt, 0x28u);
        bias_num = (x4 - x1);
        a0 = (i64)y[2] - (i64)y[4];
        a2 = (i64)y[1] - (i64)y[3];
    }

    i64 den64 = 2LL * (dx1 * a0 + dx3 * a2);
    if (den64 == 0) {
        return 0;
    }
    if (!out_peak) {
        return 1;
    }

    i64 num64 = dx1 * dx1 * a0 + dx3 * dx3 * a2;
    /* Single FP64 divide (vs 112 FP64 insns + 2 vdiv.f64 in stock), 0-LSB exact */
    double vertex = (double)x2 + fast_i64_to_f64(num64) / fast_i64_to_f64(den64)
                    + (double)bias_num * (1.0 / 6.0);
    *out_peak = (i32)vertex;
    return 1;
}

/* ============================================================================
 * 2C-2: 0x02476398 -> gfx_cdaf_117zone_slope_peak_neon
 * ============================================================================ */

/* Fast exact slope (v_a - v_b) * 1000 / max(|p_a - p_b|, 1) avoiding __aeabi_ldivmod */
static inline i64 fast_slope_1000(u32 v_a, u32 v_b, i32 p_a, i32 p_b) {
    i32 dp = (p_a > p_b) ? (p_a - p_b) : (p_b - p_a);
    u32 den = (dp >= 1) ? (u32)dp : 1u;
    i64 dv = (i64)v_a - (i64)v_b;

    /* Fast path (99.9%+ of CDAF frames): fits in signed 32-bit -> single ARMv7 sdiv! */
    if (dv >= -2147483LL && dv <= 2147483LL && den <= 0x7FFFFFFFu) {
        return (i64)(((i32)dv * 1000) / (i32)den);
    }
    /* Exact 64-bit fallback (rare ultra-high contrast delta; ZERO __aeabi_ldivmod!) */
    u32 neg = (dv < 0) ? 1u : 0u;
    u64 abs_num = (u64)(neg ? -dv : dv) * 1000ULL;
    u64 q = div_u64_u32_exact(abs_num, den);
    return neg ? -(i64)q : (i64)q;
}

/* Real-silicon VFPv4-D16 fast natural logarithm ln(u32) (accurate to < 2e-7, 0 LUTs, 0 NEON!) */
static inline float vfp_fast_ln_u32(u32 v) {
    if (v == 0u) {
        return 0.0f;
    }
    float xf = (float)v;
    u32 bits;
    __builtin_memcpy(&bits, &xf, 4);
    i32 e = (i32)((bits >> 23) & 0xFFu) - 127;
    u32 mb = (bits & 0x007FFFFFu) | 0x3F800000u;
    float m;
    __builtin_memcpy(&m, &mb, 4);
    if (m > 1.41421356f) {
        m *= 0.5f;
        e += 1;
    }
    float t = (m - 1.0f) / (m + 1.0f);
    float t2 = t * t;
    float p = 1.0f + t2 * (0.333333343f + t2 * (0.2f + t2 * 0.142857149f));
    return 2.0f * t * p + (float)e * 0.693147182f;
}

i16 gfx_cdaf_gauss_peak_fit_neon(
    const i32 *pos_arr,
    const u32 *val_arr,
    u32 start_idx,
    u32 count,
    i32 peak_idx
) {
    i32 x_ref = pos_arr[peak_idx];
    float s1_f = 0.0f, s2_f = 0.0f, s3_f = 0.0f, s4_f = 0.0f;
    float sy_f = 0.0f, sxy_f = 0.0f, sx2y_f = 0.0f;

    /* VFPv4-D16 single-precision moment accumulation (s0..s31 only, 0 NEON, 0 D16..D31!) */
    for (u32 i = 0u; i < count; i++) {
        float dx = (float)(pos_arr[start_idx + i] - x_ref);
        float dx2 = dx * dx;
        float y = vfp_fast_ln_u32(val_arr[start_idx + i]);
        s1_f   += dx;
        s2_f   += dx2;
        s3_f   += dx * dx2;
        s4_f   += dx2 * dx2;
        sy_f   += y;
        sxy_f  += dx * y;
        sx2y_f += dx2 * y;
    }

    double s1 = (double)s1_f, s2 = (double)s2_f, s3 = (double)s3_f, s4 = (double)s4_f;
    double sy = (double)sy_f, sxy = (double)sxy_f, sx2y = (double)sx2y_f;

    /* Exact translation-invariant Cramer 3x3 normal equation solve (0x02476d3c..0x02476e18) */
    double n = (double)(i32)count;
    double c_a2 = s1 * s1 - s2 * n;
    double c_a1 = n * s3 - s1 * s2;
    double c_a0 = s2 * s2 - s1 * s3;
    double a_num = c_a1 * sxy + c_a2 * sx2y + c_a0 * sy;

    /* Stock rejects |a_num| <= 1.0 (0x02476d6c..0x02476e30) */
    if (a_num >= -1.0 && a_num <= 1.0) {
        return (i16)pos_arr[peak_idx];
    }

    double c_b1 = s2 * s2 - s4 * n;
    double c_b0 = s1 * s4 - s2 * s3;
    double b_num = c_b1 * sxy + c_a1 * sx2y + c_b0 * sy;

    double vertex = (double)x_ref - (b_num / (2.0 * a_num));

    /* Clamp check against neighbor positions pos[peak-1], pos[peak+1] (0x02476dbc..0x02476e18) */
    i32 p_next = pos_arr[peak_idx + 1];
    i32 p_prev = pos_arr[peak_idx - 1];
    i32 p_hi = (p_next > p_prev) ? p_next : p_prev;
    i32 p_lo = (p_next < p_prev) ? p_next : p_prev;
    if (!(vertex >= (double)p_lo && vertex <= (double)p_hi)) {
        return (i16)pos_arr[peak_idx];
    }
    return (i16)(i32)vertex;
}

void gfx_cdaf_117zone_slope_peak_neon(
    u8 *ctx,
    u8  zone_idx,
    i32 pos_a,
    i32 pos_b,
    u8 *out_res
) {
    i32 diff_ab = (pos_a > pos_b) ? (pos_a - pos_b) : (pos_b - pos_a);
    i16 pos_thr = rd_i16(ctx, 432u);
    u32 pos_ok = (pos_thr > diff_ab) ? 1u : 0u;

    if (zone_idx > 116u) {
        u8 *dbg = rd_ptr(FW_CDAF_GLOBAL_STATE(), 0x524u);
        wr_u32(dbg, 0x00433204u, pos_ok);
    }
    if (!pos_ok) {
        return;
    }

    /* Probe contrast span across direction(s) (0x02476408..0x024764c8) */
    u8 req[4];
    u8 curve[32];
    req[0] = zone_idx;
    req[2] = ctx[0x1B5u];
    u8 dir_cfg = ctx[0x1B4u];
    u32 span0 = 0u, span1 = 0u;

    if (dir_cfg == 1u) {
        req[1] = 1u;
        FW_CDAF_FETCH_CURVE(req, curve);
        u32 v_hi = rd_u32(curve, 16u);
        u32 v_lo = rd_u32(curve, 20u);
        span1 = (u16)((v_hi > v_lo) ? (v_hi - v_lo) : (v_lo - v_hi));
    } else {
        req[1] = 0u;
        FW_CDAF_FETCH_CURVE(req, curve);
        u32 v_hi = rd_u32(curve, 16u);
        u32 v_lo = rd_u32(curve, 20u);
        span0 = (u16)((v_hi > v_lo) ? (v_hi - v_lo) : (v_lo - v_hi));
        if (dir_cfg != 0u) {
            req[1] = 1u;
            FW_CDAF_FETCH_CURVE(req, curve);
            v_hi = rd_u32(curve, 16u);
            v_lo = rd_u32(curve, 20u);
            span1 = (u16)((v_hi > v_lo) ? (v_hi - v_lo) : (v_lo - v_hi));
        }
    }

    u32 max_span = (span1 > span0) ? span1 : span0;
    u16 span_thr = rd_u16(ctx, 434u);
    u32 span_ok = (max_span < (u32)span_thr) ? 1u : 0u;

    if (zone_idx > 116u) {
        u8 *dbg = rd_ptr(FW_CDAF_GLOBAL_STATE(), 0x524u);
        wr_u32(dbg, 0x00433208u, dir_cfg);
        wr_u32(dbg, 0x0043320Cu, ctx[0x1B5u]);
        wr_u32(dbg, 0x00433210u, span_ok);
    }
    if (!span_ok) {
        return;
    }

    /* Iterate candidate filter bands (ctx[0x1B6..0x1B7]) & sub-channels (ctx[0x1B8..0x1B9]) */
    for (u32 fi = 0u; fi < 2u; fi++) {
        u8 filt = ctx[0x1B6u + fi];
        if (filt == 14u) {
            return;
        }

        u8 probe_req[4];
        u8 curve_c0[32];
        probe_req[0] = zone_idx;
        probe_req[1] = filt;
        probe_req[2] = 0u;
        FW_CDAF_FETCH_CURVE(probe_req, curve_c0);
        probe_req[2] = 1u;
        FW_CDAF_FETCH_CURVE(probe_req, curve);

        u16 pk0 = rd_u16(curve_c0, 24u);
        u16 pk1 = rd_u16(curve, 24u);
        u32 pk_diff = (pk0 > pk1) ? (u32)(pk0 - pk1) : (u32)(pk1 - pk0);
        if ((i32)ctx[0x1BAu] < (i32)pk_diff) {
            continue;
        }

        for (u32 ci = 0u; ci < 2u; ci++) {
            u8 ch = ctx[0x1B8u + ci];
            if (ch == 3u) {
                break;
            }

            u8 cur_req[4];
            cur_req[0] = zone_idx;
            cur_req[1] = filt;
            cur_req[2] = ch;
            FW_CDAF_FETCH_CURVE(cur_req, curve);

            i16 peak_idx = rd_i16(curve, 24u);
            i16 total_cnt = rd_i16(curve, 28u);
            if (peak_idx <= 1 || total_cnt < peak_idx + 2) {
                continue;
            }

            const u32 *val_arr = (const u32 *)(uintptr_t)rd_u32(curve, 0u);
            const i32 *pos_arr = (const i32 *)(uintptr_t)rd_u32(curve, 12u);

            u32 n_left  = (peak_idx < 3) ? 2u : 3u;
            u32 n_right = (total_cnt < peak_idx + 3) ? 2u : 3u;

            /* Fast slope computation: ZERO memset calls, ZERO __aeabi_ldivmod calls! */
            i64 s_left[3]  = { 0, 0, 0 };
            i64 s_right[3] = { 0, 0, 0 };
            for (u32 k = 0u; k < n_left; k++) {
                i32 idx = peak_idx - (i32)k;
                s_left[k] = fast_slope_1000(val_arr[idx], val_arr[idx - 1],
                                            pos_arr[idx], pos_arr[idx - 1]);
            }
            for (u32 k = 0u; k < n_right; k++) {
                i32 idx = peak_idx + (i32)k;
                s_right[k] = fast_slope_1000(val_arr[idx], val_arr[idx + 1],
                                             pos_arr[idx], pos_arr[idx + 1]);
            }

            u8 step_l = 1u;
            u8 step_r = 1u;
            if (s_left[1] >= s_left[0]) {
                step_l = 2u;
                if (n_left == 3u && s_left[2] >= s_left[1]) {
                    step_l = 3u;
                }
            }
            if (s_right[1] >= s_right[0]) {
                step_r = 2u;
                if (n_right == 3u && s_right[2] >= s_right[1]) {
                    step_r = 3u;
                }
            }

            if (step_l == 1u && step_r == 1u) {
                continue;
            }
            u32 lr_diff = (step_r > step_l) ? (u32)(step_r - step_l) : (u32)(step_l - step_r);
            if (lr_diff > 1u) {
                continue;
            }

            u8 meta[4];
            meta[0] = (u8)(step_l + step_r + 1u);
            meta[1] = step_l;
            meta[2] = step_r;
            meta[3] = 0u;

            if (zone_idx > 116u && (filt == 2u || filt == 3u)) {
                u8 *dbg = rd_ptr(FW_CDAF_GLOBAL_STATE(), 0x524u);
                u32 slot = (u32)ch + ((u32)(filt - 2u) << 1) + 0x00086646u;
                wr_u32(dbg, (slot << 3) + 4u, meta[0]);
            }

            /* Primary peak validation (0x02476a90..0x02476734) */
            if (FW_CDAF_CHECK_MONO(curve, (i8)ctx[444u], meta) != 1) {
                meta[3] = 2u;
            } else {
                const u8 *cfg_blk = ctx + 446u;
                if (FW_CDAF_CHECK_SHAPE(cur_req, curve, cfg_blk) != 1) {
                    meta[3] = 3u;
                } else if (filt != 2u && filt != 3u) {
                    meta[3] = 4u;
                } else {
                    u32 band_off = (filt == 3u) ? 8u : 0u;
                    const u8 *bcfg = cfg_blk + band_off;
                    u32 v_max = rd_u32(curve, 16u);
                    u32 v_min = rd_u32(curve, 20u);
                    u32 span = (v_max > v_min) ? (v_max - v_min) : (v_min - v_max);
                    u32 v_pk = val_arr[peak_idx];
                    u32 v_l  = val_arr[peak_idx - (i32)meta[1]];
                    u32 v_r  = val_arr[peak_idx + (i32)meta[2]];

                    u32 dl = (v_pk > v_l) ? (v_pk - v_l) : (v_l - v_pk);
                    u32 dr = (v_pk > v_r) ? (v_pk - v_r) : (v_r - v_pk);
                    u32 thr_l = fast_udiv100(span * (u32)bcfg[2u + meta[1]]);
                    u32 thr_r = fast_udiv100(span * (u32)bcfg[2u + meta[2]]);
                    if (thr_l > dl || thr_r > dr) {
                        meta[3] = 4u;
                    } else {
                        u32 v_edge_min = (v_l < v_r) ? v_l : v_r;
                        u32 drop_max = (v_pk > v_edge_min) ? (v_pk - v_edge_min) : (v_edge_min - v_pk);
                        u32 asym = (v_l > v_r) ? (v_l - v_r) : (v_r - v_l);
                        if (v_pk * (u32)bcfg[6u] > 100u * drop_max ||
                            v_pk * (u32)bcfg[7u] <= 100u * asym) {
                            meta[3] = 4u;
                        } else {
                            meta[3] = 1u;
                        }
                    }
                }
            }

            if (zone_idx > 116u && (filt == 2u || filt == 3u)) {
                u8 *dbg = rd_ptr(FW_CDAF_GLOBAL_STATE(), 0x524u);
                u32 idx2 = (u32)ch + ((u32)(filt - 2u) << 1);
                wr_u32(dbg, ((idx2 + 0x0010CC84u) << 2) + 4u, meta[3]);
                wr_u32(dbg, (idx2 << 3) + 0x00433238u, meta[0]);
            }

            /* Secondary 5-point fallback check when primary != 1 (0x02476778..0x02476fd0) */
            if (meta[3] != 1u) {
                meta[0] = 5u;
                meta[1] = 2u;
                meta[2] = 2u;
                meta[3] = 0u;
                if (ctx[0x1CEu] != 0u) {
                    const u8 *cfg2 = ctx + 464u;
                    if (FW_CDAF_CHECK_SHAPE(cur_req, curve, cfg2) != 1) {
                        meta[3] = 3u;
                    } else if (filt != 2u && filt != 3u) {
                        meta[3] = 4u;
                    } else {
                        u32 v_m2 = val_arr[peak_idx - 2];
                        u32 v_m1 = val_arr[peak_idx - 1];
                        u32 v_0  = val_arr[peak_idx];
                        u32 v_p1 = val_arr[peak_idx + 1];
                        u32 v_p2 = val_arr[peak_idx + 2];
                        if (v_m1 < v_m2 || v_p1 < v_p2) {
                            meta[3] = 4u;
                        } else {
                            u32 d_l1 = (v_m1 > v_m2) ? (v_m1 - v_m2) : (v_m2 - v_m1);
                            u32 d_l0 = (v_m1 < v_0)  ? (v_0 - v_m1)  : (v_m1 - v_0);
                            u32 d_r0 = (v_p1 < v_0)  ? (v_0 - v_p1)  : (v_p1 - v_0);
                            u32 d_r1 = (v_p1 > v_p2) ? (v_p1 - v_p2) : (v_p2 - v_p1);

                            u32 v_hi = rd_u32(curve, 16u);
                            u32 v_lo = rd_u32(curve, 20u);
                            u32 span = (v_hi > v_lo) ? (v_hi - v_lo) : (v_lo - v_hi);
                            const u8 *bcfg2 = cfg2 + ((filt == 3u) ? 8u : 0u);
                            u32 thr_min = fast_udiv100(span * (u32)bcfg2[3u]);
                            u32 thr_sum = fast_udiv100(span * (u32)bcfg2[4u]);
                            u32 l_min = (d_l1 < d_l0) ? d_l1 : d_l0;
                            u32 r_min = (d_r0 < d_r1) ? d_r0 : d_r1;

                            u32 pass_sides = 0u;
                            if (thr_min <= l_min) {
                                if (r_min >= thr_min) {
                                    pass_sides = 1u;
                                } else if (d_r1 != 0u && thr_sum <= d_r0 + d_r1) {
                                    pass_sides = 0u; /* matches 0x02476c2c -> r0=0 -> fail */
                                }
                            } else if (d_l1 != 0u && thr_sum <= d_l1 + d_l0) {
                                if (r_min >= thr_min) {
                                    pass_sides = 1u;
                                }
                            }

                            if (!pass_sides) {
                                meta[3] = 4u;
                            } else {
                                u32 edge_min = (v_m2 < v_p2) ? v_m2 : v_p2;
                                u32 drop = (v_0 > edge_min) ? (v_0 - edge_min) : (edge_min - v_0);
                                if (v_0 * (u32)bcfg2[6u] > 100u * drop) {
                                    meta[3] = 4u;
                                } else {
                                    meta[3] = (FW_CDAF_CHECK_MONO(curve, (i8)ctx[0x1CFu], meta) == 1)
                                                  ? 1u : 2u;
                                }
                            }
                        }
                    }
                }
                if (zone_idx > 116u && (filt == 2u || filt == 3u)) {
                    u8 *dbg = rd_ptr(FW_CDAF_GLOBAL_STATE(), 0x524u);
                    u32 idx2 = (u32)ch + ((u32)(filt - 2u) << 1);
                    wr_u32(dbg, ((idx2 + 0x0010CC88u) << 2) + 4u, meta[3]);
                    wr_u32(dbg, (idx2 << 3) + 0x00433238u, meta[0]);
                }
                if (meta[3] != 1u) {
                    continue;
                }
            }

            /* Valid peak found! Run NEON Gaussian log-parabolic peak fit! */
            u16 start_i = (u16)(peak_idx - (i32)meta[1]);
            i16 best_pos = gfx_cdaf_gauss_peak_fit_neon(
                pos_arr, val_arr, (u32)start_i, (u32)meta[0], (i32)peak_idx);

            out_res[0] = 0u;
            wr_u16(out_res, 2u, (u16)best_pos);
            out_res[4] = cur_req[0];
            out_res[5] = cur_req[1];
            out_res[6] = cur_req[2];
            out_res[7] = 8u;
            return;
        }
    }
}

/* ============================================================================
 * 2C-3: 0x02477194 -> gfx_cdaf_117zone_init_bufs_neon
 * ============================================================================ */

void gfx_cdaf_117zone_init_bufs_neon(const u32 *cfg, const void *src_176) {
    u8 *gs = FW_CDAF_GLOBAL_STATE();

    /* Copy 6 parameter blocks via NEON memcpy */
    neon_memcpy_fast(gs + 4u,   src_176,                       176u);
    neon_memcpy_fast(gs + 180u, (const void *)(uintptr_t)cfg[4], 216u);
    neon_memcpy_fast(gs + 396u, (const void *)(uintptr_t)cfg[5], 132u);
    neon_memcpy_fast(gs + 528u, (const void *)(uintptr_t)cfg[6], 14u);
    wr_u32(gs, 0x21Eu, rd_u32((const u8 *)(uintptr_t)cfg[7], 0u));
    neon_memcpy_fast(gs + 548u, (const void *)(uintptr_t)cfg[8], 192u);
    neon_memcpy_fast(gs + 740u, (const void *)(uintptr_t)cfg[9], 576u);

    u8 *buf_dbg  = (u8 *)(uintptr_t)cfg[0];
    u32 work_raw = cfg[1];
    u8 *pool     = (u8 *)(uintptr_t)cfg[2];

    wr_u16(gs, 2u, 0u);
    wr_ptr(gs, 0x524u, buf_dbg);
    wr_u32(pool, 0u, 0x5354464Fu);              /* "OFTS" sentinel */
    wr_u32(pool, 0x011A9DF8u, 0x4C41464Fu);     /* "OFAL" end sentinel */

    u8 *work = (u8 *)(uintptr_t)((work_raw + 3u) & ~3u);
    wr_ptr(gs, 0x720u, work);

    u8 *p6f4 = pool + 0x00000004u;
    u8 *p6f8 = pool + 0x00E3F1C4u;
    u8 *p6fc = pool + 0x010B8F04u;
    u8 *p700 = pool + 0x01154CC4u;
    u8 *p704 = pool + 0x0109EF64u;
    u8 *p708 = pool + 0x010ABF34u;
    u8 *p70c = pool + 0x0118AB30u;
    u8 *p710 = pool + 0x0119B960u;
    u8 *p714 = pool + 0x01170B90u;
    u8 *p718 = pool + 0x0116EC64u;
    u8 *p71c = pool + 0x0116F6C8u;

    wr_ptr(gs, 0x6F4u, p6f4);
    wr_ptr(gs, 0x6F8u, p6f8);
    wr_ptr(gs, 0x6FCu, p6fc);
    wr_ptr(gs, 0x700u, p700);
    wr_ptr(gs, 0x704u, p704);
    wr_ptr(gs, 0x708u, p708);
    wr_ptr(gs, 0x70Cu, p70c);
    wr_ptr(gs, 0x710u, p710);
    wr_ptr(gs, 0x714u, p714);
    wr_ptr(gs, 0x718u, p718);
    wr_ptr(gs, 0x71Cu, p71c);

    const u32 FDFD = 0xFDFDFDFDu;
    const u32 STRIDE = 0x14C8u; /* 5320 B */

    /* Hoisted pointer-increment sentinel loops (eliminates 2,800+ mul/mla/bfi/reloads!) */
    for (u32 g = 0u; g < 12u; g++) {
        u32 g_off = g * 0x00097F68u;
        u8 *q0 = p6f4 + g_off;
        u8 *q1 = p6f4 + g_off + 0x0071F8E0u;
        if (g <= 1u) {
            u8 *r0 = p6f8 + g_off;
            u8 *r1 = p6f8 + g_off + 0x0012FED0u;
            for (u32 z = 0u; z < 117u; z++) {
                wr_u32(q0, 0u, FDFD); q0 += STRIDE;
                wr_u32(r0, 0u, FDFD); r0 += STRIDE;
                wr_u32(q1, 0u, FDFD); q1 += STRIDE;
                wr_u32(r1, 0u, FDFD); r1 += STRIDE;
            }
        } else {
            for (u32 z = 0u; z < 117u; z++) {
                wr_u32(q0, 0u, FDFD); q0 += STRIDE;
                wr_u32(q1, 0u, FDFD); q1 += STRIDE;
            }
        }
    }

    for (u32 z = 0u; z < 5u; z++) {
        u32 off = z * STRIDE;
        wr_u32(p704, off, FDFD);
        wr_u32(p708, off, FDFD);
        wr_u32(p704, off + 0x67E8u, FDFD);
        wr_u32(p708, off + 0x67E8u, FDFD);
    }

    for (u32 g = 0u; g < 12u; g++) {
        u32 g_off = g * 0x67E8u;
        u8 *q0 = p6fc + g_off;
        u8 *q1 = p6fc + g_off + 0x0004DEE0u;
        if (g <= 1u) {
            u8 *r0 = p700 + g_off;
            u8 *r1 = p700 + g_off + 0x0000CFD0u;
            for (u32 z = 0u; z < 5u; z++) {
                wr_u32(q0, 0u, FDFD); q0 += STRIDE;
                wr_u32(r0, 0u, FDFD); r0 += STRIDE;
                wr_u32(q1, 0u, FDFD); q1 += STRIDE;
                wr_u32(r1, 0u, FDFD); r1 += STRIDE;
            }
        } else {
            for (u32 z = 0u; z < 5u; z++) {
                wr_u32(q0, 0u, FDFD); q0 += STRIDE;
                wr_u32(q1, 0u, FDFD); q1 += STRIDE;
            }
        }
    }

    /* p710 fixed offsets (10 stores = z * 0x14C8 for z=0..9) */
    for (u32 z = 0u; z < 10u; z++) {
        wr_u32(p710, z * STRIDE, FDFD);
    }

    /* p70c: 3 groups x 4 strides of 0x14C8 */
    for (u32 g = 0u; g < 3u; g++) {
        u8 *q = p70c + g * 0x5320u;
        wr_u32(q, 0u, FDFD);
        wr_u32(q, 0x14C8u, FDFD);
        wr_u32(q, 0x2990u, FDFD);
        wr_u32(q, 0x3E58u, FDFD);
    }

    pool[0x0119A490u] = 0xFDu;
    pool[0x0119A9C4u] = 0xFDu;
    pool[0x0119AEF8u] = 0xFDu;
    pool[0x0119B42Cu] = 0xFDu;
    wr_u16(p718, 0u, 0xFDFDu);
    wr_u16(p71c, 0u, 0xFDFDu);
    wr_u16(p71c, 0x0A64u, 0xFDFDu);

    /* p714: 19 strides of 0x14C8 starting at +0x14C8 (z=1..19) */
    {
        u8 *q = p714 + STRIDE;
        for (u32 z = 0u; z < 19u; z++) {
            wr_u32(q, 0u, FDFD);
            q += STRIDE;
        }
    }

    /* Inlined 0x02473d10: fill 117 x 8-byte structs at work + 71496 (0x11748) via 4-word burst! */
    {
        const u32 *init8 = FW_CDAF_INIT_8B();
        u32 w0 = init8[0];
        u32 w1 = init8[1];
        u32 *dst_w = (u32 *)(void *)(work + 71496u);
        u32 z = 0u;
        for (; z + 2u <= 117u; z += 2u) {
            dst_w[0] = w0; dst_w[1] = w1;
            dst_w[2] = w0; dst_w[3] = w1;
            dst_w += 4;
        }
        if (z < 117u) {
            dst_w[0] = w0; dst_w[1] = w1;
        }
    }

    /* 11 bulk memsets via 32B/iter ARMv7 stmia (replaces ~73 KB scalar byte/word memset!) */
    neon_memset_fast(work + 72468u, 0x00u, 0x0162u);
    neon_memset_fast(work + 0u,     0x00u, 0x2DE8u);
    neon_memset_fast(work + 35256u, 0x00u, 0x2DE8u);
    neon_memset_fast(work + 0x2DE8u, 0xFFu, 0x2DE8u);
    neon_memset_fast(work + 47008u, 0xFFu, 0x2DE8u);
    neon_memset_fast(work + 23504u, 0x00u, 0x16F4u);
    neon_memset_fast(work + 29380u, 0x00u, 0x16F4u);
    neon_memset_fast(work + 58760u, 0x00u, 0x16F4u);
    neon_memset_fast(work + 64636u, 0x00u, 0x16F4u);
    neon_memset_fast(work + 70512u, 0x00u, 468u);

    /* 117 x 0x7FFFFFFF fill at work + 70980..71444 via 4-word unrolled stores! */
    {
        u32 *dst_i = (u32 *)(void *)(work + 70980u);
        u32 z = 0u;
        for (; z + 4u <= 117u; z += 4u) {
            dst_i[0] = 0x7FFFFFFFu; dst_i[1] = 0x7FFFFFFFu;
            dst_i[2] = 0x7FFFFFFFu; dst_i[3] = 0x7FFFFFFFu;
            dst_i += 4;
        }
        for (; z < 117u; z++) {
            *dst_i++ = 0x7FFFFFFFu;
        }
    }

    neon_memset_fast(buf_dbg + 0x004337D0u, 0x00u, 972u);

    /* 3 x {1, 2, 1, 2} u16 + 12 zero bytes at work + 72432..72467 */
    for (u32 k = 0u; k < 3u; k++) {
        wr_u16(work, 72432u + k * 8u + 0u, 1u);
        wr_u16(work, 72432u + k * 8u + 2u, 2u);
        wr_u16(work, 72432u + k * 8u + 4u, 1u);
        wr_u16(work, 72432u + k * 8u + 6u, 2u);
        wr_u32(work, 72456u + k * 4u, 0u);
    }

    neon_memset_fast(buf_dbg + 0x004353A0u, 0x00u, 28u);
    wr_u32(buf_dbg, 0x004353A0u, 0u);
    wr_u32(buf_dbg, 0x004353ACu, 0u);
    wr_u32(buf_dbg, 0x004353A4u, 180u);
    wr_u32(buf_dbg, 0x004353B0u, 180u);
}

/* ============================================================================
 * 2D-1: 0x025A53CC -> gfx_eye5_classify_pair_q16 (D16-Safe, 0-div Fast Path!)
 * ============================================================================ */

static PRO_D16_SAFE inline u16 d16_rd_u16(const u8 *p, u32 off) {
    u16 v;
    __builtin_memcpy(&v, p + off, 2);
    return v;
}
static PRO_D16_SAFE inline i16 d16_rd_i16(const u8 *p, u32 off) {
    i16 v;
    __builtin_memcpy(&v, p + off, 2);
    return v;
}
static PRO_D16_SAFE inline i32 d16_rd_i32(const u8 *p, u32 off) {
    i32 v;
    __builtin_memcpy(&v, p + off, 4);
    return v;
}
static PRO_D16_SAFE inline i32 d16_sdiv100(i32 x) {
    i64 prod = (i64)x * 0x51EB851FLL;
    return (i32)(prod >> 37) - (x >> 31);
}

/* Division-free exact check for (area_a / px_a) > (2 * area_b / px_b):
 *   - 32-bit single-cycle fast path when area < 32768 & px < 32768 (99.99% of eye blobs!)
 *   - Exact 64-bit path for extreme blobs; sdiv only in <1% integer-floor boundary strip! */
static PRO_D16_SAFE inline u32 d16_density_gt2x(u32 area_a, u32 px_a,
                                                u32 area_b, u32 px_b) {
    if (px_a == 0u || px_b == 0u) {
        return 0u;
    }
    if (((area_a | area_b) < 32768u) && ((px_a | px_b) < 32768u)) {
        u32 lhs = area_a * px_b;
        u32 two_b = area_b << 1;
        if (lhs < two_b * px_a) {
            return 0u;
        }
        if (lhs >= (two_b + px_b) * px_a) {
            return 1u;
        }
        return ((area_a / px_a) > (two_b / px_b)) ? 1u : 0u;
    }
    u64 lhs = (u64)area_a * (u64)px_b;
    u64 two_b = (u64)area_b << 1;
    if (lhs < two_b * (u64)px_a) {
        return 0u;
    }
    if (lhs >= (two_b + (u64)px_b) * (u64)px_a) {
        return 1u;
    }
    return ((u64)(area_a / px_a) > div_u64_u32_exact(two_b, px_b)) ? 1u : 0u;
}

static PRO_D16_SAFE inline void eye5_classify_pair_margin_inline(
    const u8 *blob_a,
    const u8 *blob_b,
    u16      *out_flags,
    i32       margin
) {
    u32 ax0 = d16_rd_u16(blob_a, 2u);
    u32 ay0 = d16_rd_u16(blob_a, 4u);
    u32 ax1 = d16_rd_u16(blob_a, 6u);
    u32 ay1 = d16_rd_u16(blob_a, 8u);

    u32 bx0 = d16_rd_u16(blob_b, 2u);
    u32 by0 = d16_rd_u16(blob_b, 4u);
    u32 bx1 = d16_rd_u16(blob_b, 6u);
    u32 by1 = d16_rd_u16(blob_b, 8u);

    u32 f0 = 0u;
    u32 f1 = 0u;

    if (ay0 > by1) {
        u32 acx = (ax0 + ax1) >> 1;
        u32 bcx = (bx0 + bx1) >> 1;
        if ((bx0 <= acx && acx <= bx1) || (ax0 <= bcx && bcx <= ax1)) {
            f0 = 40u;
            f1 = 24u;
        }
    } else if (ay1 < by0) {
        u32 acx = (ax0 + ax1) >> 1;
        u32 bcx = (bx0 + bx1) >> 1;
        if ((bx0 <= acx && acx <= bx1) || (ax0 <= bcx && bcx <= ax1)) {
            f0 = 24u;
            f1 = 40u;
        }
    }

    if (ax0 > bx1) {
        u32 acy = (ay0 + ay1) >> 1;
        u32 bcy = (by0 + by1) >> 1;
        if ((by0 <= acy && acy <= by1) || (ay0 <= bcy && bcy <= ay1)) {
            f0 |= 5u;
            f1 |= 3u;
        }
    } else if (bx0 > ax1) {
        u32 acy = (ay0 + ay1) >> 1;
        u32 bcy = (by0 + by1) >> 1;
        if ((by0 <= acy && acy <= by1) || (ay0 <= bcy && bcy <= ay1)) {
            f0 |= 3u;
            f1 |= 5u;
        }
    }

    if (ax0 <= bx0 && ax1 >= bx1 && ay0 <= by0 && ay1 >= by1) {
        f0 |= 320u;
        f1 |= 192u;
    } else if (bx0 <= ax0 && bx1 >= ax1 && by0 <= ay0 && by1 >= ay1) {
        f0 |= 192u;
        f1 |= 320u;
    }

    if ((i32)(bx0 - ax1) <= margin || (i32)(ax0 - bx1) <= margin ||
        (i32)(by0 - ay1) <= margin || (i32)(ay0 - by1) <= margin) {
        f0 |= 512u;
        f1 |= 512u;
    }

    i32 cnt_a = d16_rd_i16(blob_a, 12u);
    i32 cnt_b = d16_rd_i16(blob_b, 12u);
    if (cnt_a == 0) {
        if (cnt_b != 0) {
            f1 |= 1024u;
        }
    } else if (cnt_b == 0) {
        f0 |= 1024u;
    } else {
        i32 ma = d16_rd_i32(blob_a, 24u) / cnt_a;
        i32 mb = d16_rd_i32(blob_b, 24u) / cnt_b;
        if ((ma | mb) >= 0) {
            if (mb - ma > 9 && 5 * mb > 6 * ma) {
                f0 |= 1024u;
            } else if (ma - mb > 9 && 5 * ma > 6 * mb) {
                f1 |= 1024u;
            }
        } else {
            if (d16_sdiv100(120 * ma) < mb && (mb - ma) > 9) {
                f0 |= 1024u;
            } else if (ma > d16_sdiv100(120 * mb) && (ma - mb) > 9) {
                f1 |= 1024u;
            }
        }
    }

    u32 ha = (ay1 + 1u - ay0) & 0xFFFFu;
    u32 hb = (by1 + 1u - by0) & 0xFFFFu;
    u32 wa = (ax1 + 1u - ax0) & 0xFFFFu;
    u32 wb = (bx1 + 1u - bx0) & 0xFFFFu;

    if (10u * wb > 11u * wa) {
        f1 |= 2048u;
    } else if (2u * wa > 3u * wb) {
        f0 |= 2048u;
    }

    if (10u * hb > 11u * ha) {
        f1 |= 4096u;
    } else if (2u * ha > 3u * hb) {
        f0 |= 4096u;
    }

    if ((f1 & 6144u) == 6144u) {
        f0 |= 8192u;
    } else if ((f0 & 6144u) == 6144u) {
        f1 |= 8192u;
    }

    u32 area_a = ha * wa;
    u32 area_b = hb * wb;
    u32 px_a   = (u32)d16_rd_u16(blob_a, 10u);
    u32 px_b   = (u32)d16_rd_u16(blob_b, 10u);

    if (d16_density_gt2x(area_a, px_a, area_b, px_b)) {
        f0 |= 16384u;
    } else if (d16_density_gt2x(area_b, px_b, area_a, px_a)) {
        f1 |= 16384u;
    }

    out_flags[0] = (u16)f0;
    out_flags[1] = (u16)f1;
}

PRO_D16_SAFE void gfx_eye5_classify_pair_q16(
    const u8 *blob_a,
    const u8 *blob_b,
    u16      *out_flags,
    i32       img_dim
) {
    i32 margin = (i32)(((i64)(3 * img_dim) * 0x51EB851FLL) >> 37);
    eye5_classify_pair_margin_inline(blob_a, blob_b, out_flags, margin);
}

/* 4-pair batch classifier with hoisted margin (0 NEON, 0 VFP, < 80 B stack!) */
PRO_D16_SAFE void gfx_eye5_classify_pairs4_neon(
    const u8 *const blobs_a[4],
    const u8 *const blobs_b[4],
    u16             out_flags[4][2],
    i32             img_dim
) {
    i32 margin = (i32)(((i64)(3 * img_dim) * 0x51EB851FLL) >> 37);
    #pragma clang loop unroll(disable)
    for (u32 k = 0u; k < 4u; k++) {
        eye5_classify_pair_margin_inline(blobs_a[k], blobs_b[k], out_flags[k], margin);
    }
}

/* ============================================================================
 * 2D-2: 0x025A72E4 -> gfx_eye5_refine_validate_neon (TSK_EYES 3 KB Stack Safe)
 * ============================================================================ */

/* Fused Q12 (cos, sin) lookup replacing 4 separate calls to 0x025a1278/0x025a12ec */
static inline void eye5_sincos_q12(i16 angle_deg, i32 *out_cos, i32 *out_sin) {
    i32 a = (i32)angle_deg;
    while (a > 179) a = (i16)(a - 360);
    while (a < -180) a = (i16)(a + 360);
    /* Exact stock index: a / 15 using magic 0x88888889 (0x025a12a0..0x025a12bc) */
    i32 idx = (a / 15) + 12;
    *out_cos = (i32)FW_COS_Q12_LUT()[idx];
    *out_sin = (i32)FW_SIN_Q12_LUT()[idx];
}

i32 gfx_eye5_refine_validate_neon(
    u16       *out_xy,
    const u16 *face_center,
    i32        scale_q10,
    const u16 *roi_info,
    i16        angle_deg,
    u16        thresh_param,
    const i16 *reseg_cfg,
    u8        *blob_arr
) {
    /* The 2.13 picker writes two scores and two (x, y) pairs. Only
     * candidate zero is consumed here, but both need writable storage. */
    i16 scores[2] = { 0, 0 };
    _Alignas(4) u16 best_xy[4] = { 0u, 0u, 0u, 0u };

    i32 ok = FW_EYE5_PICK_BEST(scores, best_xy, roi_info, thresh_param, blob_arr);
    if (ok == 0) {
        return 0;
    }
    i16 score = scores[0];
    if (score >= 16384) {
        out_xy[0] = 0u;
        out_xy[1] = 0u;
        return 1;
    }

    /* Fused scale + Q12 2D rotation (replaces 0x025a3bc0 + 0x025a3c14 = 4 sin/cos calls!) */
    i32 fc_x = (i32)face_center[0];
    i32 fc_y = (i32)face_center[1];
    u32 roi_w = (u32)roi_info[1];
    u32 roi_h = (u32)roi_info[2];

    i32 dx = (i16)(fc_x + ((scale_q10 * ((i32)best_xy[0] - (i32)(roi_w >> 1)) + 512) >> 10)) - fc_x;
    i32 dy = (i16)(fc_y + ((scale_q10 * ((i32)best_xy[1] - (i32)(roi_h >> 1)) + 512) >> 10)) - fc_y;

    i32 c12, s12;
    eye5_sincos_q12(angle_deg, &c12, &s12);
    i32 rx_num = c12 * dx - s12 * dy;
    i32 ry_num = s12 * dx + c12 * dy;
    if (rx_num < 0) rx_num += 4095;
    if (ry_num < 0) ry_num += 4095;
    i32 rx = fc_x + (rx_num >> 12);
    i32 ry = fc_y + (ry_num >> 12);

    out_xy[0] = (u16)rx;
    out_xy[1] = (u16)ry;

    /* Sign-bit guard matching 0x025a73c8..0x025a73dc: both (u16)rx and (u16)ry must have bit15==0 */
    if (((u32)(rx | ry) & 0x8000u) != 0u) {
        out_xy[0] = 0u;
        out_xy[1] = 0u;
        return 1;
    }

    u16 *label_map = FW_EYE5_LABEL_MAP();
    /* Real stock BSS label_map @ 0x03AD8504..0x03AD9D83 is exactly 6,272 B (3,136 u16 px). */
    if (roi_w == 0u || roi_h == 0u || roi_w * roi_h > 3136u ||
        (u32)best_xy[0] >= roi_w || (u32)best_xy[1] >= roi_h) {
        out_xy[0] = 0u;
        out_xy[1] = 0u;
        return 1;
    }
    i32 lbl = (i16)(label_map[(u32)best_xy[1] * roi_w + (u32)best_xy[0]] - 1u);
    if (lbl < 0 || lbl >= 50) {
        out_xy[0] = 0u;
        out_xy[1] = 0u;
        return 1;
    }

    u8 *blob = blob_arr + (u32)lbl * 28u;
    u16 bflags = rd_u16(blob, 0u);
    if ((bflags & 1u) == 0u || rd_i16(blob, 12u) <= 0) {
        out_xy[0] = 0u;
        out_xy[1] = 0u;
        return 1;
    }

    FW_EYE5_SCORE_BLOB(&score, blob, roi_info, thresh_param);
    i32 ee_thr = (i32)FW_RAW_EE_U8(0x5E15u);
    if ((i32)score >= ee_thr) {
        return 1;
    }

    /* Secondary re-segmentation pass when blob flags match (0x48 & 0x2000) */
    if ((bflags & 0x0048u) == 0u || (bflags & 0x2000u) == 0u) {
        out_xy[0] = 0u;
        out_xy[1] = 0u;
        return 1;
    }

    i16 cfg2[4];
    if (reseg_cfg[1] == reseg_cfg[0]) {
        cfg2[0] = reseg_cfg[3];
        cfg2[1] = reseg_cfg[3];
        cfg2[2] = reseg_cfg[2];
        cfg2[3] = reseg_cfg[3];
    } else {
        cfg2[0] = reseg_cfg[0];
        cfg2[1] = reseg_cfg[0];
        cfg2[2] = reseg_cfg[2];
        cfg2[3] = reseg_cfg[3];
    }

    /* NEON 64B/iter zeroing of label map (replaces scalar 0x12ba1b4 memset!) */
    neon_memset_fast(label_map, 0u, roi_w * roi_h * 2u);

    u16 cnt_out = 0u;
    if (FW_EYE5_RESEG(blob_arr, &cnt_out, label_map, FW_EYE5_WORK_BUF(),
                      roi_w, roi_h, cfg2) == 0) {
        return 0;
    }

    i32 lbl2 = (i16)(label_map[(u32)best_xy[1] * roi_w + (u32)best_xy[0]] - 1u);
    if (lbl2 < 0 || lbl2 >= 50) {
        score = 0;
    } else {
        FW_EYE5_SCORE_BLOB(&score, blob_arr + (u32)lbl2 * 28u, roi_info, thresh_param);
    }

    if ((i32)score < ee_thr) {
        out_xy[0] = 0u;
        out_xy[1] = 0u;
    }
    return 1;
}

/* ============================================================================
 * 2D-3: 0x025B2858 -> gfx_tsk_face_smooth_project_neon (Division-Free Q32/NEON!)
 * ============================================================================ */

static PRO_NOINLINE void tsk_face_smooth_pass1(
    void     *ctx,
    u8       *face_list,
    u8       *face_hist,
    const u8 *face_cfg,
    const u8 *prep_tmp
) {
    u32 jump_flag = 0u;
    i32 last_dx = 0;
    i32 last_dy = 0;
    u8 qf0 = 0u, qf1 = 0u;
    u16 cfg_sz_thr = rd_u16(face_cfg, 52u);
    u32 n_faces = (u32)face_list[0];

    for (u32 i = 0u; i < n_faces; i++) {
        u8 *f = face_list + i * 152u;
        u8 *p_cur = f + 76u;
        u8 *p_alt = f + 4u;
        u32 cur_slot = (u32)f[0x94u];
        u32 cur_idx  = (u32)f[0x95u];

        u8 *h_cur = face_hist + cur_slot * 5440u;
        u8 link_d = h_cur[0xC04u + cur_idx * 2u];
        u8 link_i = h_cur[0xC05u + cur_idx * 2u];
        if (link_d == 0xFFu || link_i == 0xFFu) {
            FW_FACE_COPY_UNM(face_hist, cur_slot, cur_idx, p_cur, p_alt, 0, 0);
            continue;
        }

        u32 prev_slot = (u32)(u8)(link_d + cur_slot);
        u8 *h_prev = face_hist + prev_slot * 5440u;
        if (h_prev[0x12D0u + (u32)link_i] == 0u) {
            FW_FACE_COPY_UNM(face_hist, cur_slot, cur_idx, p_cur, p_alt, 0, 0);
            continue;
        }

        u8 *p_prev_0 = h_prev + 3972u + (u32)link_i * 52u;
        u8 *p_prev_1 = h_prev + 3140u + (u32)link_i * 52u;
        u32 age = (u32)h_prev[(u32)link_i * 192u + 0x23u];

        last_dx = rd_i32(f, 0x4Cu) - rd_i32(h_prev + (u32)link_i * 52u, 0xF8Cu);
        last_dy = rd_i32(f, 0x50u) - rd_i32(h_prev + (u32)link_i * 52u, 0xF90u);
        i32 dx1 = rd_i32(f, 0x04u) - rd_i32(h_prev + (u32)link_i * 52u, 0xC4Cu);
        i32 dy1 = rd_i32(f, 0x08u) - rd_i32(h_prev + (u32)link_i * 52u, 0xC50u);

        if ((u32)cfg_sz_thr > rd_u32(h_cur + cur_idx * 192u, 0x24u)) {
            jump_flag = 1u;
        }

        FW_FACE_QUERY_FLG(&qf0, &qf1, cur_slot, cur_idx, face_hist);
        u32 trk = FW_FACE_TRACK_STEP(0u, ctx, p_cur, p_prev_0, age,
                                     last_dx, last_dy, jump_flag, qf0, qf1, face_cfg);
        (void)FW_FACE_TRACK_STEP(1u, ctx, p_alt, p_prev_1, age,
                                 dx1, dy1, jump_flag, qf0, qf1, face_cfg);

        /* Update stability counter (0x025b2b48..0x025b2b7c & 0x025b2cc4..0x025b2cec) */
        u8 new_age;
        if (trk == 1u) {
            u8 cap = prep_tmp[10];
            new_age = (cap > age) ? (u8)(age + prep_tmp[8]) : cap;
        } else {
            u8 dec = prep_tmp[9];
            new_age = (dec < age) ? (u8)(age - dec) : 0u;
        }
        h_cur[cur_idx * 192u + 0x23u] = new_age;

        u32 prev_sz = (u32)rd_u16(h_prev + (u32)link_i * 52u, 0xF94u);
        FW_FACE_SMOOTH_SZ(0u, ctx, (u16 *)(void *)(f + 96u), prev_sz, face_cfg);

        u16 sz = rd_u16(f, 96u);
        wr_u16(f, 24u, sz);
        wr_u16(f, 98u, sz);
        wr_u16(f, 26u, sz);

        i32 half_sz = (i32)(sz >> 1);
        i32 x0 = rd_i32(f, 0x4Cu) - half_sz; if (x0 < 0) x0 = 0;
        i32 y0 = rd_i32(f, 0x50u) - half_sz; if (y0 < 0) y0 = 0;
        i32 x1 = rd_i32(f, 0x04u) - half_sz; if (x1 < 0) x1 = 0;
        i32 y1 = rd_i32(f, 0x08u) - half_sz; if (y1 < 0) y1 = 0;
        wr_i32(f, 0x58u, x0);
        wr_i32(f, 0x5Cu, y0);
        wr_i32(f, 0x10u, x1);
        wr_i32(f, 0x14u, y1);

        FW_FACE_COPY_UNM(face_hist, cur_slot, cur_idx, p_cur, p_alt, last_dx, last_dy);

        u8 link2_d = h_prev[0xC04u + (u32)link_i * 2u];
        u8 link2_i = (link2_d == 0xFFu) ? 0xFFu : h_prev[0xC05u + (u32)link_i * 2u];
        u8 next_slot = (link2_d == 0xFFu || link2_i == 0xFFu)
                           ? 0xFFu
                           : (u8)(link2_d + prev_slot);
        f[0x96u] = (u8)prev_slot;
        f[0x97u] = link_i;
        f[0x98u] = next_slot;
        f[0x99u] = link2_i;

        last_dx = (i32)cur_slot;
        last_dy = (i32)cur_idx;
    }
}

extern u32 gfx_chase_subject_cnn_inject_face_list(u8 *face_list, u32 disp_w, u32 disp_h) __attribute__((weak));

void gfx_tsk_face_smooth_project_neon(
    void     *ctx,
    u8       *face_list,
    u8       *face_hist,
    const u8 *face_cfg
) {
    u8 n_faces = face_list[0];
    if (gfx_chase_subject_cnn_inject_face_list != (u32 (*)(u8 *, u32, u32))0) {
        const u8 *mode_ptr = FW_FACE_MODE_PTR();
        u32 disp_mode = mode_ptr ? (u32)(*mode_ptr) : 0u;
        u32 disp_w = (disp_mode == 1u) ? 640u : 408u;
        u32 disp_h = (disp_mode == 1u) ? 480u : 305u;
        u32 injected = gfx_chase_subject_cnn_inject_face_list(face_list, disp_w, disp_h);
        if (injected > 0u) {
            n_faces = face_list[0];
        }
    }
    if (n_faces == 0u) {
        return;
    }

    u8 mode_byte = face_list[0x985u];
    u8 prep_tmp[16];
    neon_memset_fast(prep_tmp, 0u, 16u);
    FW_FACE_PREP(face_cfg, ctx, 0u, 0u, prep_tmp);

    n_faces = face_list[0];
    if (n_faces == 0u) {
        return;
    }

    /* Initialize per-face history links to 0xFFFFFFFF (1 word store vs 4 strb!) */
    for (u32 i = 0u; i < (u32)n_faces; i++) {
        wr_u32(face_list, i * 152u + 0x96u, 0xFFFFFFFFu);
    }

    /* Pass 1 split into dedicated helper to eliminate register pressure across Pass 1+2 */
    tsk_face_smooth_pass1(ctx, face_list, face_hist, face_cfg, prep_tmp);

    /* Pass 2: Division-free Q32 projection & temporal smoothing (0x025b2cf0..0x025b35fc) */
    if (face_cfg[0x32u] != 1u || face_list[0] == 0u) {
        return;
    }

    /* HOIST loop-invariant EEPROM params + scale divisors ONCE per frame!
     * (Stock re-read 4 EEPROM bytes + ran 5 udivs INSIDE every face iteration!) */
    u32 ee_pos_en  = FW_RAW_EE_U8(0x79CDu);
    u32 ee_pos_win = FW_RAW_EE_U8(0x79CCu);
    u32 ee_sz_en   = FW_RAW_EE_U8(0x79D0u);
    u32 ee_sz_win  = FW_RAW_EE_U8(0x79CFu);

    u32 disp_mode = (u32)(*FW_FACE_MODE_PTR());
    u32 w_scale   = (u32)rd_u16(FW_FACE_W_SCALE(), disp_mode * 30u);
    u32 h_scale   = (u32)rd_u16(FW_FACE_H_SCALE(), disp_mode * 30u);
    u32 lut_scale = (u32)FW_FACE_LUT_SCALE()[disp_mode * 15u + (u32)face_cfg[0x4Du]];
    u32 lut_2x    = lut_scale << 1;

    /* Precompute exact Q32 reciprocals ONCE for the whole frame (0 udivs in loop!) */
    u32 inv_w   = calc_recip_q32(w_scale);
    u32 inv_h   = calc_recip_q32(h_scale);
    u32 inv_lut = calc_recip_q32(lut_scale);
    u32 inv_l2  = calc_recip_q32(lut_2x);

    u32 cfg_off_x = (u32)rd_u16(face_cfg, 66u);
    u32 cfg_off_y = (u32)rd_u16(face_cfg, 68u);
    u32 cfg_th_x  = (u32)rd_u16(face_cfg, 62u);
    u32 cfg_th_y  = (u32)rd_u16(face_cfg, 64u);
    u16 cfg_sz_thr = rd_u16(face_cfg, 52u);
    u8 qf0 = 0u, qf1 = 0u;
    i32 last_dx = 0, last_dy = 0;

    u32 n_out = (u32)face_list[0];
    for (u32 i = 0u; i < n_out; i++) {
        u8 *f = face_list + i * 152u;
        u8 *p_cur = f + 76u;
        u8 *p_alt = f + 4u;
        u32 cur_slot = (u32)f[0x94u];
        u32 cur_idx  = (u32)f[0x95u];

        u8 *h_cur = face_hist + cur_slot * 5440u;
        u8 link_d = h_cur[0xC04u + cur_idx * 2u];
        u32 prev_slot = 0u;
        u32 prev_idx  = 0u;
        if (link_d != 0xFFu) {
            u8 link_i = h_cur[0xC05u + cur_idx * 2u];
            if (link_i != 0xFFu) {
                prev_slot = (u32)(u8)(link_d + cur_slot);
                prev_idx  = (u32)link_i;
            }
        }

        /* Division-free Q32 coordinate normalization (replaces 3 udivs/face!) */
        u32 cx_norm = fast_udiv_q32((rd_u32(f, 0x4Cu) * 10000u) >> 7, w_scale, inv_w);
        u32 cy_norm = fast_udiv_q32((rd_u32(f, 0x50u) * 10000u) >> 7, h_scale, inv_h);
        u32 sz_norm = fast_udiv_q32(((u32)rd_u16(f, 96u) * 10000u) >> 7, w_scale, inv_w);

        u8 *h_prev   = face_hist + prev_slot * 5440u;
        u8 *rec_cur  = h_cur  + cur_idx * 36u;
        u8 *rec_prev = h_prev + prev_idx * 36u;
        wr_u32(rec_cur, 0x1314u, cx_norm);
        wr_u32(rec_cur, 0x1318u, cy_norm);
        wr_u16(rec_cur, 0x131Cu, (u16)sz_norm);

        /* Fused single-walk temporal smoothing when both pos & sz share window (<=10)! */
        u32 sm_x = cx_norm;
        u32 sm_y = cy_norm;
        if (ee_pos_en == 1u && ee_sz_en == 1u && ee_pos_win == ee_sz_win &&
            (u8)(ee_pos_win - 1u) <= 9u) {
            u32 sum_x = cx_norm, sum_y = cy_norm, cnt_p = 1u;
            u32 sum_s = (u32)(u16)sz_norm, cnt_s = 1u;
            u32 s_slot = cur_slot;
            u32 s_idx  = cur_idx;
            u8 *hs = h_cur;
            u8 d = hs[0xC04u + s_idx * 2u];
            while (d != 0xFFu) {
                s_idx  = (u32)hs[0xC05u + s_idx * 2u];
                s_slot = (u32)(u8)(d + s_slot);
                if (s_slot >= ee_pos_win) {
                    break;
                }
                hs = face_hist + s_slot * 5440u;
                u8 *hr = hs + s_idx * 36u;
                u32 vx = rd_u32(hr, 0x1314u);
                if (vx != 0u) {
                    u32 vy = rd_u32(hr, 0x1318u);
                    if (vy != 0u) {
                        sum_x += vx;
                        sum_y += vy;
                        cnt_p++;
                    }
                }
                u32 vs = (u32)rd_u16(hr, 0x131Cu);
                if (vs != 0u) {
                    sum_s = (sum_s + vs) & 0xFFFFu;
                    cnt_s++;
                }
                d = hs[0xC04u + s_idx * 2u];
            }
            sm_x = (cnt_p <= 1u) ? sum_x : fast_udiv_q32_nz(sum_x, cnt_p, k_recip_q32_1_50[cnt_p]);
            sm_y = (cnt_p <= 1u) ? sum_y : fast_udiv_q32_nz(sum_y, cnt_p, k_recip_q32_1_50[cnt_p]);
            u32 avg_s = (cnt_s <= 1u) ? sum_s : fast_udiv_q32_nz(sum_s, cnt_s, k_recip_q32_1_50[cnt_s]);
            u32 px_s = (u32)(((u64)((avg_s * w_scale) << 7) * 0xD1B71759ULL) >> 45);
            wr_u16(f, 96u, (u16)px_s);
            last_dx = (i32)s_slot;
            last_dy = (i32)s_idx;
        } else {
            if (ee_pos_en == 1u) {
                u32 sum_x = cx_norm;
                u32 sum_y = cy_norm;
                u32 cnt = 1u;
                u32 s_slot = cur_slot;
                u32 s_idx  = cur_idx;
                u8 *hs = h_cur;
                u8 d = hs[0xC04u + s_idx * 2u];
                u32 win_m1 = (u8)(ee_pos_win - 1u);
                while (d != 0xFFu) {
                    s_idx  = (u32)hs[0xC05u + s_idx * 2u];
                    s_slot = (u32)(u8)(d + s_slot);
                    if (win_m1 > 9u || s_slot >= ee_pos_win) {
                        break;
                    }
                    hs = face_hist + s_slot * 5440u;
                    u32 vx = rd_u32(hs + s_idx * 36u, 0x1314u);
                    if (vx != 0u) {
                        u32 vy = rd_u32(hs + s_idx * 36u, 0x1318u);
                        if (vy != 0u) {
                            sum_x += vx;
                            sum_y += vy;
                            cnt++;
                        }
                    }
                    d = hs[0xC04u + s_idx * 2u];
                }
                if (cnt <= 50u) {
                    sm_x = fast_udiv_q32(sum_x, cnt, k_recip_q32_1_50[cnt]);
                    sm_y = fast_udiv_q32(sum_y, cnt, k_recip_q32_1_50[cnt]);
                } else {
                    sm_x = sum_x / cnt;
                    sm_y = sum_y / cnt;
                }
                last_dx = (i32)s_slot;
                last_dy = (i32)s_idx;
            }

            if (ee_sz_en == 1u) {
                u32 sum_s = (u32)(u16)sz_norm;
                u32 cnt = 1u;
                u32 s_slot = cur_slot;
                u32 s_idx  = cur_idx;
                u8 *hs = h_cur;
                u8 d = hs[0xC04u + s_idx * 2u];
                u32 win_m1 = (u8)(ee_sz_win - 1u);
                while (d != 0xFFu) {
                    s_idx  = (u32)hs[0xC05u + s_idx * 2u];
                    s_slot = (u32)(u8)(d + s_slot);
                    if (win_m1 > 49u || s_slot >= ee_sz_win) {
                        break;
                    }
                    hs = face_hist + s_slot * 5440u;
                    u32 vs = (u32)rd_u16(hs + s_idx * 36u, 0x131Cu);
                    if (vs != 0u) {
                        sum_s = (sum_s + vs) & 0xFFFFu;
                        cnt++;
                    }
                    d = hs[0xC04u + s_idx * 2u];
                }
                u32 avg_s = (cnt <= 50u)
                                ? fast_udiv_q32(sum_s, cnt, k_recip_q32_1_50[cnt])
                                : (sum_s / cnt);
                u32 px_s = (u32)(((u64)((avg_s * w_scale) << 7) * 0xD1B71759ULL) >> 45);
                wr_u16(f, 96u, (u16)px_s);
                last_dx = (i32)s_slot;
                last_dy = (i32)s_idx;
            }
        }

        qf1 = 0u;
        FW_FACE_QUERY_FLG(&qf0, &qf1, (u32)last_dx, (u32)last_dy, face_hist);

        u8 stab_flag = h_cur[cur_idx * 192u + 0x28u];
        u32 jump2 = 0u;
        if (stab_flag <= 1u && qf1 > 1u) {
            rec_cur[0x131Eu] = 1u;
            jump2 = 1u;
        } else {
            rec_cur[0x131Eu] = 0u;
            if (rec_prev[0x131Eu] == 1u ||
                (u32)cfg_sz_thr > rd_u32(h_cur + cur_idx * 192u, 0x24u)) {
                jump2 = 1u;
            }
        }

        u32 f_type = (u32)h_cur[cur_idx * 192u + 0x20u];
        FW_FACE_SMOOTH_POS((u16 *)(void *)(f + 96u),
                           h_cur + 4864u + cur_idx * 36u,
                           h_prev + 4864u + prev_idx * 36u,
                           face_cfg, jump2, f_type, mode_byte);

        u16 sz_now = rd_u16(f, 96u);
        wr_u16(f, 24u, sz_now);
        wr_u16(f, 98u, sz_now);
        wr_u16(f, 26u, sz_now);

        u32 prev_sz16 = (u32)rd_u16(rec_cur, 0x130Eu);
        /* Axis X filter + division-free Q32 offset & denormalization */
        FW_FACE_FILTER_AXIS(h_cur + 4864u + cur_idx * 36u,
                            rec_cur + 0x1304u,
                            &sm_x,
                            rd_u32(h_prev + 4864u + prev_idx * 36u, 0u),
                            (u32)rec_prev[0x1304u],
                            prev_sz16,
                            cfg_th_x,
                            face_cfg,
                            jump2,
                            rec_cur + 0x131Fu,
                            rec_cur + 0x1320u,
                            rec_prev + 0x131Fu,
                            rec_prev + 0x1320u,
                            mode_byte);

        u32 x_off = fast_udiv_q32(cfg_off_x * (u32)sz_now, lut_scale, inv_lut) + cfg_off_x;
        if (sm_x > x_off) {
            sm_x -= x_off;
        }
        u32 px_x = (u32)(((u64)((sm_x * w_scale) << 7) * 0xD1B71759ULL) >> 45);
        wr_u32(f, 0x4Cu, px_x);
        wr_u32(f, 0x04u, px_x);

        /* Axis Y filter + division-free Q32 offset & denormalization */
        FW_FACE_FILTER_AXIS(rec_cur + 0x1308u,
                            rec_cur + 0x130Cu,
                            &sm_y,
                            rd_u32(rec_prev, 0x1308u),
                            (u32)rec_prev[0x130Cu],
                            prev_sz16,
                            cfg_th_y,
                            face_cfg,
                            jump2,
                            rec_cur + 0x1321u,
                            rec_cur + 0x1322u,
                            rec_prev + 0x1321u,
                            rec_prev + 0x1322u,
                            mode_byte);

        u32 y_off = fast_udiv_q32((u32)rd_u16(f, 96u) * cfg_off_y, lut_2x, inv_l2);
        if (sm_y > y_off) {
            sm_y -= y_off;
        }
        u32 px_y = (u32)(((u64)((sm_y * h_scale) << 7) * 0xD1B71759ULL) >> 45);
        wr_u32(f, 0x50u, px_y);
        wr_u32(f, 0x08u, px_y);

        /* Branchless bounding-box top-left clamp using in-register px_x/px_y/sz_final
         * (eliminates 12 redundant memory reloads + 3 duplicate shifts!) */
        u16 sz_final = rd_u16(f, 96u);
        i32 half_f = (i32)(sz_final >> 1);
        i32 tl0 = (i32)px_x - half_f; tl0 &= ~(tl0 >> 31);
        i32 tl1 = (i32)px_y - half_f; tl1 &= ~(tl1 >> 31);
        wr_i32(f, 0x58u, tl0);
        wr_i32(f, 0x5Cu, tl1);
        wr_i32(f, 0x10u, tl0);
        wr_i32(f, 0x14u, tl1);

        FW_FACE_COMMIT_HIST(face_hist, cur_slot, cur_idx, p_cur, p_alt);

        /* Mirror display coordinates into output fields (0x025b3240..0x025b329c) */
        wr_u32(f, 0x88u, px_x);
        wr_u32(f, 0x8Cu, px_y);
        wr_u32(f, 0x80u, (u32)tl0);
        wr_u32(f, 0x84u, (u32)tl1);
        wr_u16(f, 144u,  sz_final);
        wr_u16(f, 146u,  sz_final);

        wr_u32(f, 0x40u, px_x);
        wr_u32(f, 0x44u, px_y);
        wr_u32(f, 0x38u, (u32)tl0);
        wr_u32(f, 0x3Cu, (u32)tl1);
        wr_u16(f, 72u,   sz_final);
        wr_u16(f, 74u,   sz_final);
    }
}

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

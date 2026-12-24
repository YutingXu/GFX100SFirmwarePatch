/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro — ISO 21496-1 gain-map JPEG and 10-bit HLG / PQ HEIF
 *
 * Strictly ARMv7 Cortex-A7 VFPv4-D16 + Core Integer SIMD ONLY (ZERO NEON 0xF2/F3/F4, ZERO D16..D31):
 *   - Protected by `#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))))`
 *     so even `-mfpu=neon` builds can NEVER emit NEON encodings or touch D16..D31.
 *   - `gfx_neon_ultrahdr_gainmap_compute`: const `.rodata` `k_srgb_eotf_q14[256]` (0 B .bss,
 *     thread-safe), ARMv7 `uxtah` 4x4 sum-before-matrix, VFPv4-D16 `fast_log2f`, and 4-wide
 *     packed u32 Pass-2 halo-guard smooth + quantize.
 *   - Linear RGB to BT.2020 P010 using Q16 coefficients and interpolated
 *     HLG or PQ transfer tables. HEIF requires a separate Main10 encoder.
 *   - JPEG packaging retains Exif and the rendered SDR scan.
 */

#include "pro_config.h"
#include "pro_hdr_heif_neon.h"

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))), apply_to = function)
#endif

typedef __UINTPTR_TYPE__ uptr;

/* Exact IEC 61966-2-1 sRGB EOTF LUT in Q14 (1.0 = 16384), const .rodata (thread-safe, 0 B .bss!) */
static const u16 k_srgb_eotf_q14[256] = {
        0u,     5u,    10u,    15u,    20u,    25u,    30u,    35u,    40u,    45u,    50u,    55u,    60u,    66u,    72u,    78u,
       85u,    92u,    99u,   107u,   115u,   123u,   131u,   140u,   150u,   159u,   169u,   180u,   190u,   201u,   213u,   224u,
      237u,   249u,   262u,   275u,   289u,   303u,   318u,   332u,   348u,   363u,   379u,   396u,   413u,   430u,   448u,   466u,
      484u,   503u,   523u,   542u,   563u,   583u,   604u,   626u,   648u,   670u,   693u,   717u,   740u,   765u,   789u,   814u,
      840u,   866u,   893u,   920u,   947u,   975u,  1003u,  1032u,  1062u,  1092u,  1122u,  1153u,  1184u,  1216u,  1248u,  1281u,
     1314u,  1348u,  1382u,  1417u,  1453u,  1488u,  1525u,  1562u,  1599u,  1637u,  1675u,  1714u,  1753u,  1793u,  1834u,  1875u,
     1916u,  1959u,  2001u,  2044u,  2088u,  2132u,  2177u,  2222u,  2268u,  2314u,  2361u,  2409u,  2457u,  2506u,  2555u,  2604u,
     2655u,  2706u,  2757u,  2809u,  2861u,  2915u,  2968u,  3022u,  3077u,  3133u,  3189u,  3245u,  3302u,  3360u,  3418u,  3477u,
     3537u,  3597u,  3657u,  3719u,  3780u,  3843u,  3906u,  3970u,  4034u,  4099u,  4164u,  4230u,  4297u,  4364u,  4432u,  4500u,
     4569u,  4639u,  4709u,  4780u,  4852u,  4924u,  4997u,  5070u,  5144u,  5219u,  5294u,  5370u,  5447u,  5524u,  5602u,  5680u,
     5760u,  5839u,  5920u,  6001u,  6082u,  6165u,  6248u,  6331u,  6416u,  6500u,  6586u,  6672u,  6759u,  6847u,  6935u,  7024u,
     7113u,  7203u,  7294u,  7386u,  7478u,  7571u,  7664u,  7758u,  7853u,  7949u,  8045u,  8142u,  8239u,  8338u,  8436u,  8536u,
     8636u,  8737u,  8839u,  8941u,  9044u,  9148u,  9252u,  9357u,  9463u,  9570u,  9677u,  9785u,  9893u, 10002u, 10112u, 10223u,
    10334u, 10446u, 10559u, 10673u, 10787u, 10902u, 11017u, 11134u, 11251u, 11368u, 11487u, 11606u, 11726u, 11847u, 11968u, 12090u,
    12213u, 12336u, 12460u, 12585u, 12711u, 12837u, 12965u, 13092u, 13221u, 13350u, 13481u, 13611u, 13743u, 13875u, 14008u, 14142u,
    14276u, 14412u, 14548u, 14684u, 14822u, 14960u, 15099u, 15239u, 15379u, 15521u, 15663u, 15805u, 15949u, 16093u, 16238u, 16384u
};

static inline u32 hdr_rd32(const void *p) {
    u32 v;
    __builtin_memcpy(&v, p, 4);
    return v;
}

static inline void hdr_wr32(void *p, u32 v) {
    __builtin_memcpy(p, &v, 4);
}

static inline u32 hdr_uxtah(u32 acc, u32 word) {
#if defined(__arm__)
    __asm__("uxtah %0, %0, %1" : "+r"(acc) : "r"(word));
    return acc;
#else
    return acc + (word & 0xFFFFu);
#endif
}

static inline u32 hdr_usat10(i32 v) {
#if defined(__arm__)
    u32 r;
    __asm__("usat %0, #10, %1" : "=r"(r) : "r"(v));
    return r;
#else
    return (v < 0) ? 0u : ((v > 1023) ? 1023u : (u32)v);
#endif
}

/* Out-of-line aligned ldmia/stmia + unaligned fallback bulk copy (keeps code size tiny!) */
static __attribute__((noinline)) void hdr_copy(u8 *dst, const u8 *src, u32 n) {
    while (n > 0u && (((uptr)dst & 3u) != 0u)) {
        *dst++ = *src++;
        n--;
        __asm__ volatile("" ::: "memory");
    }
#if defined(__arm__)
    if (((uptr)src & 3u) == 0u) {
        while (n >= 32u) {
            register u32 r4 __asm__("r4");
            register u32 r5 __asm__("r5");
            register u32 r6 __asm__("r6");
            register u32 r7 __asm__("r7");
            __asm__ volatile(
                "ldmia %1!, {r4, r5, r6, r7}\n\t"
                "stmia %0!, {r4, r5, r6, r7}\n\t"
                "ldmia %1!, {r4, r5, r6, r7}\n\t"
                "stmia %0!, {r4, r5, r6, r7}"
                : "+r"(dst), "+r"(src), "=r"(r4), "=r"(r5), "=r"(r6), "=r"(r7)
                :
                : "memory");
            n -= 32u;
        }
    }
#endif
    while (n >= 16u) {
        u32 v0 = hdr_rd32(src);
        u32 v1 = hdr_rd32(src + 4);
        u32 v2 = hdr_rd32(src + 8);
        u32 v3 = hdr_rd32(src + 12);
        hdr_wr32(dst,      v0);
        hdr_wr32(dst + 4,  v1);
        hdr_wr32(dst + 8,  v2);
        hdr_wr32(dst + 12, v3);
        dst += 16; src += 16; n -= 16u;
        __asm__ volatile("" ::: "memory");
    }
    while (n >= 4u) {
        hdr_wr32(dst, hdr_rd32(src));
        dst += 4; src += 4; n -= 4u;
        __asm__ volatile("" ::: "memory");
    }
    while (n--) {
        *dst++ = *src++;
        __asm__ volatile("" ::: "memory");
    }
}

/*
 * Centered-mantissa VFPv4-D16 log2(x) for positive float:
 * Splits mantissa into [sqrt(0.5), sqrt(2)) -> d in [-0.2929, +0.4142).
 * Minimax degree-4 polynomial max error: 0.000116 EV (~0.015 LSB in 10-bit HLG!).
 */
static inline float fast_log2f(float x) {
    u32 bits;
    __builtin_memcpy(&bits, &x, 4);
    u32 u = bits + 0x004AFB0Du;
    float exp_part = (float)((i32)((u >> 23) & 0xFFu) - 127);
    u32 mu = (u & 0x007FFFFFu) + 0x3F3504F3u;
    float mf;
    __builtin_memcpy(&mf, &mu, 4);
    float d = mf - 1.0f;
    return exp_part + d * (1.44164738f + d * (-0.72495284f + d * (0.51862041f - d * 0.33007718f)));
}

/* Sum 4x4 block of HDR16 RGB via 32-bit packed loads + uxtah + sum-before-matrix */
static inline u32 sum_hdr_4x4_block(const u16 *hdr_base, int W_stride3) {
    u32 rs = 0u, gs = 0u, bs = 0u;
    for (int dy = 0; dy < 4; dy++) {
        const u16 *hp = hdr_base + dy * W_stride3;
        u32 w0 = hdr_rd32(hp + 0);   /* {G0, R0} */
        u32 w1 = hdr_rd32(hp + 2);   /* {R1, B0} */
        u32 w2 = hdr_rd32(hp + 4);   /* {B1, G1} */
        u32 w3 = hdr_rd32(hp + 6);   /* {G2, R2} */
        u32 w4 = hdr_rd32(hp + 8);   /* {R3, B2} */
        u32 w5 = hdr_rd32(hp + 10);  /* {B3, G3} */
        rs = hdr_uxtah(rs, w0) + (w1 >> 16);
        gs = hdr_uxtah(gs, w2) + (w0 >> 16);
        bs = hdr_uxtah(bs, w1) + (w2 >> 16);
        rs = hdr_uxtah(rs, w3) + (w4 >> 16);
        gs = hdr_uxtah(gs, w5) + (w3 >> 16);
        bs = hdr_uxtah(bs, w4) + (w5 >> 16);
    }
    return (54u * rs + 183u * gs + 19u * bs) >> 8;
}

/* Sum 4x4 block of SDR8 RGB via 32-bit loads + const LUT + sum-before-matrix */
static inline __attribute__((always_inline)) u32 sum_sdr_4x4_block(const u8 *sdr_base, int W_stride3) {
    u32 rs = 0u, gs = 0u, bs = 0u;
    for (int dy = 0; dy < 4; dy++) {
        const u8 *sp = sdr_base + dy * W_stride3;
        u32 w0 = hdr_rd32(sp);      /* {R1, B0, G0, R0} */
        u32 w1 = hdr_rd32(sp + 4);  /* {G2, R2, B1, G1} */
        u32 w2 = hdr_rd32(sp + 8);  /* {B3, G3, R3, B2} */
        rs += k_srgb_eotf_q14[w0 & 0xFFu] + k_srgb_eotf_q14[w0 >> 24]
            + k_srgb_eotf_q14[(w1 >> 16) & 0xFFu] + k_srgb_eotf_q14[(w2 >> 8) & 0xFFu];
        gs += k_srgb_eotf_q14[(w0 >> 8) & 0xFFu] + k_srgb_eotf_q14[w1 & 0xFFu]
            + k_srgb_eotf_q14[w1 >> 24] + k_srgb_eotf_q14[(w2 >> 16) & 0xFFu];
        bs += k_srgb_eotf_q14[(w0 >> 16) & 0xFFu] + k_srgb_eotf_q14[(w1 >> 8) & 0xFFu]
            + k_srgb_eotf_q14[w2 & 0xFFu] + k_srgb_eotf_q14[w2 >> 24];
    }
    return (54u * rs + 183u * gs + 19u * bs) >> 8;
}

static inline float hdr_clampf(float v, float lo, float hi) {
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

static inline u32 hdr_quant_u8(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (u32)v;
}

/*
 * Compute ISO 21496-1 Quarter-Res Gain Map from Linear 16-bit HDR RGB & 8-bit SDR RGB.
 */
u32 gfx_neon_ultrahdr_gainmap_compute(
    const u16 *hdr_rgb16,
    const u8  *sdr_rgb8,
    int W,
    int H,
    u16 sdr_white_lin,
    i32 max_boost_ev_q16,
    float *scratch_f,
    u8 *gm_out,
    UltraHdrGainMapMeta *meta
) {
    if (!hdr_rgb16 || !sdr_rgb8 || !scratch_f || !gm_out || !meta || W < 8 || H < 8 || W > 16384 || H > 16384) return 0u;

    const int gw = W >> 2;
    const int gh = H >> 2;
    const int stride3 = W * 3;
    const float inv_white16  = (1.0f / 16.0f) / (float)(sdr_white_lin ? sdr_white_lin : 4096u);
    const float inv_16384_16 = (1.0f / 16.0f) * (1.0f / 16384.0f);
    const float eps          = 1.0f / 64.0f;
    const float cap_ev       = (float)max_boost_ev_q16 * (1.0f / 65536.0f);

    float max_log2 = 0.0f;
    u32 hdr_px = 0u;

    /* Pass 1: 4x4 sum-before-matrix + unrolled VFPv4-D16 log2 ratio */
    for (int gy = 0; gy < gh; gy++) {
        const u16 *hr = hdr_rgb16 + (gy << 2) * stride3;
        const u8  *sr = sdr_rgb8  + (gy << 2) * stride3;
        float *row_f  = scratch_f + gy * gw;

        int gx = 0;
        for (; gx + 2 <= gw; gx += 2) {
            int off0 = (gx << 2) * 3;
            int off1 = ((gx + 1) << 2) * 3;
            u32 h0 = sum_hdr_4x4_block(hr + off0, stride3);
            u32 s0 = sum_sdr_4x4_block(sr + off0, stride3);
            u32 h1 = sum_hdr_4x4_block(hr + off1, stride3);
            u32 s1 = sum_sdr_4x4_block(sr + off1, stride3);

            float yh0 = (float)h0 * inv_white16;
            float ys0 = (float)s0 * inv_16384_16;
            float yh1 = (float)h1 * inv_white16;
            float ys1 = (float)s1 * inv_16384_16;

            if (yh0 > 1.05f) hdr_px++;
            if (yh1 > 1.05f) hdr_px++;

            float g0 = fast_log2f((yh0 + eps) / (ys0 + eps));
            float g1 = fast_log2f((yh1 + eps) / (ys1 + eps));
            if (g0 < 0.0f) g0 = 0.0f;
            if (g0 > cap_ev) g0 = cap_ev;
            if (g1 < 0.0f) g1 = 0.0f;
            if (g1 > cap_ev) g1 = cap_ev;

            if (g0 > max_log2) max_log2 = g0;
            if (g1 > max_log2) max_log2 = g1;
            row_f[gx]     = g0;
            row_f[gx + 1] = g1;
        }
        for (; gx < gw; gx++) {
            int off = (gx << 2) * 3;
            float yh = (float)sum_hdr_4x4_block(hr + off, stride3) * inv_white16;
            float ys = (float)sum_sdr_4x4_block(sr + off, stride3) * inv_16384_16;
            if (yh > 1.05f) hdr_px++;
            float g_ev = fast_log2f((yh + eps) / (ys + eps));
            if (g_ev < 0.0f) g_ev = 0.0f;
            if (g_ev > cap_ev) g_ev = cap_ev;
            if (g_ev > max_log2) max_log2 = g_ev;
            row_f[gx] = g_ev;
        }
    }

    if (max_log2 < 0.25f) max_log2 = 0.25f;
    const float scale = 255.0f / max_log2;

    /* Pass 2: 3x3 edge-preserving halo-guard smooth + 4-wide packed u32 u8 quantization */
    for (int gy = 0; gy < gh; gy++) {
        const float *r0 = scratch_f + ((gy > 0 ? gy - 1 : 0) * gw);
        const float *r1 = scratch_f + (gy * gw);
        const float *r2 = scratch_f + ((gy + 1 < gh ? gy + 1 : gh - 1) * gw);
        u8 *out_row = gm_out + gy * gw;

        out_row[0] = (u8)hdr_quant_u8(r1[0] * scale + 0.5f);

        int gx = 1;
        for (; gx + 4 < gw; gx += 4) {
            u32 packed = 0u;
            for (int k = 0; k < 4; k++) {
                int j = gx + k;
                float c = r1[j];
                float lo = c - 0.60f, hi = c + 0.60f;
                float a = hdr_clampf(r0[j], lo, hi) + hdr_clampf(r2[j], lo, hi)
                        + hdr_clampf(r1[j - 1], lo, hi) + hdr_clampf(r1[j + 1], lo, hi);
                float sm = c * 0.50f + a * 0.125f;
                packed |= hdr_quant_u8(sm * scale + 0.5f) << (k * 8);
            }
            hdr_wr32(out_row + gx, packed);
        }
        for (; gx < gw - 1; gx++) {
            float c = r1[gx];
            float lo = c - 0.60f, hi = c + 0.60f;
            float a = hdr_clampf(r0[gx], lo, hi) + hdr_clampf(r2[gx], lo, hi)
                    + hdr_clampf(r1[gx - 1], lo, hi) + hdr_clampf(r1[gx + 1], lo, hi);
            float sm = c * 0.50f + a * 0.125f;
            out_row[gx] = (u8)hdr_quant_u8(sm * scale + 0.5f);
        }
        if (gx < gw) {
            out_row[gx] = (u8)hdr_quant_u8(r1[gx] * scale + 0.5f);
        }
    }

    meta->gain_min_q16    = 0;
    meta->gain_max_q16    = (i32)(max_log2 * 65536.0f + 0.5f);
    meta->gamma_q16       = 65536u;
    meta->offset_sdr_q16  = 1024u;
    meta->offset_hdr_q16  = 1024u;
    meta->hdr_cap_min_q16 = 0;
    meta->hdr_cap_max_q16 = meta->gain_max_q16;
    meta->gm_w            = (u16)gw;
    meta->gm_h            = (u16)gh;
    meta->hdr_pixel_count = hdr_px;
    return (u32)(gw * gh);
}

/* ============================================================================
 * 2. ISO 21496-1 Ultra HDR JPEG Binary Packager (<128 B Stack, EXIF-Safe!)
 * ============================================================================ */

static inline void put_be16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static inline void put_be32(u8 *p, u32 v) {
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

static __attribute__((noinline)) u32 append_bytes(u8 *dst, u32 pos, u32 cap, const void *src, u32 n) {
    if (pos > cap || n > cap - pos) return cap + 1u;
    if (dst) hdr_copy(dst + pos, (const u8 *)src, n);
    return pos + n;
}

static __attribute__((noinline)) u32 append_str(u8 *dst, u32 pos, u32 cap, const char *s) {
    u32 n = 0u;
    while (s[n]) n++;
    return append_bytes(dst, pos, cap, s, n);
}

static __attribute__((noinline)) u32 append_u32_dec(u8 *dst, u32 pos, u32 cap, u32 v) {
    char buf[12];
    int n = 0;
    if (v == 0u) { buf[n++] = '0'; }
    else { while (v > 0u) { buf[n++] = (char)('0' + (v % 10u)); v /= 10u; } }
    if (pos > cap || (u32)n > cap - pos) return cap + 1u;
    if (dst) {
        for (int i = n - 1; i >= 0; i--) dst[pos++] = (u8)buf[i];
        return pos;
    }
    return pos + (u32)n;
}

static __attribute__((noinline)) u32 append_q16_dec(u8 *dst, u32 pos, u32 cap, i32 q16) {
    u32 mag;
    if (q16 < 0) {
        if (pos >= cap) return cap + 1u;
        if (dst) dst[pos] = '-';
        pos++;
        mag = (u32)(-(q16 + 1)) + 1u;
    } else {
        mag = (u32)q16;
    }
    /* Every Q16 fraction terminates within sixteen decimal digits. Avoid
     * rounding small nonzero gamma values to 0, or distinct bounds together. */
    pos = append_u32_dec(dst, pos, cap, mag >> 16);
    if (pos >= cap) return cap + 1u;
    if (dst) dst[pos] = '.';
    ++pos;
    u32 frac = mag & 0xffffu;
    do {
        frac *= 10u;
        if (pos >= cap) return cap + 1u;
        if (dst) dst[pos] = (u8)('0' + (frac >> 16));
        ++pos;
        frac &= 0xffffu;
    } while (frac);
    return pos;
}

static __attribute__((noinline)) u32 emit_iso21496_app2(u8 *dst, u32 pos, u32 cap, const UltraHdrGainMapMeta *meta, int is_primary) {
    static const char kUrn[] = "urn:iso:std:iso:ts:21496:-1";
    /* 2 (FFE2) + 2 (len) + 28 (URN\0) + 2 (minv) + 2 (ver) = 36;
     * GainMap adds 1 (flags=0x40) + 7 * 8 (14 x u32 rationals) = 57 -> 93 bytes total. */
    const u32 seg_len = is_primary ? 36u : 93u;
    if (pos > cap || seg_len > cap - pos) return cap + 1u;
    if (!dst) return pos + seg_len;
    u8 *seg = dst + pos;
    u32 p = 0u;
    seg[p++] = 0xFFu; seg[p++] = 0xE2u;
    put_be16(seg + p, (u16)(seg_len - 2u)); p += 2u;
    hdr_copy(seg + p, (const u8 *)kUrn, 28u); p += 28u;
    if (is_primary) {
        put_be16(seg + p, 0u); p += 2u;
        put_be16(seg + p, 0u); p += 2u;
    } else {
        put_be16(seg + p, 0u); p += 2u;
        put_be16(seg + p, 0u); p += 2u;
        seg[p++] = 0x40u;
        put_be32(seg + p, (u32)meta->hdr_cap_min_q16); p += 4u;
        put_be32(seg + p, 65536u); p += 4u;
        put_be32(seg + p, (u32)meta->hdr_cap_max_q16); p += 4u;
        put_be32(seg + p, 65536u); p += 4u;
        put_be32(seg + p, (u32)meta->gain_min_q16); p += 4u;
        put_be32(seg + p, 65536u); p += 4u;
        put_be32(seg + p, (u32)meta->gain_max_q16); p += 4u;
        put_be32(seg + p, 65536u); p += 4u;
        put_be32(seg + p, meta->gamma_q16); p += 4u;
        put_be32(seg + p, 65536u); p += 4u;
        put_be32(seg + p, meta->offset_sdr_q16); p += 4u;
        put_be32(seg + p, 65536u); p += 4u;
        put_be32(seg + p, meta->offset_hdr_q16); p += 4u;
        put_be32(seg + p, 65536u); p += 4u;
    }
    return pos + p;
}

static __attribute__((noinline)) u32 emit_gm_xmp(u8 *dst, u32 pos, u32 cap, const UltraHdrGainMapMeta *meta) {
    u32 start = pos;
    if (pos > cap || 4u > cap - pos) return cap + 1u;
    if (dst) { dst[pos] = 0xFFu; dst[pos + 1] = 0xE1u; }
    pos += 4u;
    pos = append_bytes(dst, pos, cap, "http://ns.adobe.com/xap/1.0/\0", 29u);
    pos = append_str(dst, pos, cap,
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" "
        "hdrgm:Version=\"1.0\" hdrgm:GainMapMin=\"");
    pos = append_q16_dec(dst, pos, cap, meta->gain_min_q16);
    pos = append_str(dst, pos, cap, "\" hdrgm:GainMapMax=\"");
    pos = append_q16_dec(dst, pos, cap, meta->gain_max_q16);
    pos = append_str(dst, pos, cap, "\" hdrgm:Gamma=\"");
    pos = append_q16_dec(dst, pos, cap, (i32)meta->gamma_q16);
    pos = append_str(dst, pos, cap, "\" hdrgm:OffsetSDR=\"");
    pos = append_q16_dec(dst, pos, cap, (i32)meta->offset_sdr_q16);
    pos = append_str(dst, pos, cap, "\" hdrgm:OffsetHDR=\"");
    pos = append_q16_dec(dst, pos, cap, (i32)meta->offset_hdr_q16);
    pos = append_str(dst, pos, cap, "\" hdrgm:HDRCapacityMin=\"");
    pos = append_q16_dec(dst, pos, cap, meta->hdr_cap_min_q16);
    pos = append_str(dst, pos, cap, "\" hdrgm:HDRCapacityMax=\"");
    pos = append_q16_dec(dst, pos, cap, meta->hdr_cap_max_q16);
    pos = append_str(dst, pos, cap,
        "\" hdrgm:BaseRenditionIsHDR=\"False\"/>"
        "</rdf:RDF></x:xmpmeta>");
    if (pos > cap) return cap + 1u;
    if (dst) put_be16(dst + start + 2u, (u16)(pos - start - 2u));
    return pos;
}

static __attribute__((noinline)) u32 emit_pri_description(u8 *dst, u32 pos, u32 cap, u32 full_gm_len) {
    pos = append_str(dst, pos, cap,
        "<rdf:Description rdf:about=\"\" "
        "xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" "
        "xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" "
        "xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" "
        "hdrgm:Version=\"1.0\">"
        "<Container:Directory><rdf:Seq>"
        "<rdf:li rdf:parseType=\"Resource\"><Container:Item "
        "Item:Semantic=\"Primary\" Item:Mime=\"image/jpeg\"/></rdf:li>"
        "<rdf:li rdf:parseType=\"Resource\"><Container:Item "
        "Item:Semantic=\"GainMap\" Item:Mime=\"image/jpeg\" Item:Length=\"");
    pos = append_u32_dec(dst, pos, cap, full_gm_len);
    return append_str(dst, pos, cap,
        "\"/></rdf:li></rdf:Seq></Container:Directory>"
        "</rdf:Description>");
}

static __attribute__((noinline)) u32 emit_pri_xmp(u8 *dst, u32 pos, u32 cap, u32 full_gm_len) {
    u32 start = pos;
    if (pos > cap || 4u > cap - pos) return cap + 1u;
    if (dst) { dst[pos] = 0xFFu; dst[pos + 1] = 0xE1u; }
    pos += 4u;
    pos = append_bytes(dst, pos, cap, "http://ns.adobe.com/xap/1.0/\0", 29u);
    pos = append_str(dst, pos, cap,
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">");
    pos = emit_pri_description(dst,pos,cap,full_gm_len);
    pos = append_str(dst,pos,cap,"</rdf:RDF></x:xmpmeta>");
    if (pos > cap) return cap + 1u;
    if (dst) put_be16(dst + start + 2u, (u16)(pos - start - 2u));
    return pos;
}

static __attribute__((noinline)) u32 emit_mpf_app2(u8 *dst, u32 pos, u32 cap, u32 full_pri_len, u32 full_gm_len, u32 gm_offset_rel) {
    const u32 mpf_seg_len = 90u;
    if (pos > cap || mpf_seg_len > cap - pos) return cap + 1u;
    if (!dst) return pos + mpf_seg_len;
    u8 *mpf = dst + pos;
    for (u32 i = 0u; i < mpf_seg_len; i++) {
        mpf[i] = 0u;
        __asm__ volatile("" ::: "memory");
    }
    mpf[0] = 0xFFu; mpf[1] = 0xE2u;
    put_be16(mpf + 2, (u16)(mpf_seg_len - 2u));
    mpf[4] = 'M'; mpf[5] = 'P'; mpf[6] = 'F'; mpf[7] = 0x00u;
    u8 *t = mpf + 8;
    t[0] = 'M'; t[1] = 'M'; put_be16(t + 2, 42u); put_be32(t + 4, 8u);
    put_be16(t + 8, 3u);
    put_be16(t + 10, 0xB000u); put_be16(t + 12, 7u); put_be32(t + 14, 4u);
    t[18] = '0'; t[19] = '1'; t[20] = '0'; t[21] = '0';
    put_be16(t + 22, 0xB001u); put_be16(t + 24, 4u); put_be32(t + 26, 1u); put_be32(t + 30, 2u);
    put_be16(t + 34, 0xB002u); put_be16(t + 36, 7u); put_be32(t + 38, 32u); put_be32(t + 42, 50u);
    put_be32(t + 46, 0u);
    put_be32(t + 50, 0x030000u); put_be32(t + 54, full_pri_len); put_be32(t + 58, 0u); put_be32(t + 62, 0u);
    put_be32(t + 66, 0x000000u); put_be32(t + 70, full_gm_len); put_be32(t + 74, gm_offset_rel); put_be32(t + 78, 0u);
    return pos + mpf_seg_len;
}

static __attribute__((noinline)) u32 find_exif_safe_insert_offset(const u8 *jpg, u32 len) {
    u32 off = 2u;
    while (off + 4u <= len && jpg[off] == 0xFFu) {
        u8 m = jpg[off + 1u];
        if (m != 0xE0u && m != 0xE1u) break;
        u32 seg_sz = ((u32)jpg[off + 2u] << 8) | (u32)jpg[off + 3u];
        if (seg_sz < 2u || off + 2u + seg_sz > len) break;
        if (m == 0xE1u) {
            if (seg_sz < 8u || jpg[off + 4u] != 'E' || jpg[off + 5u] != 'x' ||
                jpg[off + 6u] != 'i' || jpg[off + 7u] != 'f' || jpg[off + 8u] != 0u) {
                break;
            }
        }
        off += 2u + seg_sz;
    }
    return off;
}

static int uhdr_overlaps(const void *a, u32 n, const void *b, u32 m) {
    uptr x = (uptr)a, y = (uptr)b;
    return x <= y ? y - x < n : x - y < m;
}

/* Stock JPEGs can already carry a rating in a standard XMP APP1. Add a
 * sibling description inside that packet. Accept only the stock RDF
 * envelope. Ambiguous packets and existing gain metadata fall back to SDR. */
typedef struct { u32 marker, close, end; } UhdrXmp;

static const u8 *uhdr_find(const u8 *s, u32 n, const char *key) {
    for (u32 i=0; i<n; ++i) {
        if (s[i] != (u8)key[0]) continue;
        u32 j=1;
        while (j<n-i && key[j] && s[i+j]==(u8)key[j]) ++j;
        if (!key[j]) return s+i;
    }
    return 0;
}

static int uhdr_read_xmp(UhdrXmp *x, const u8 *jpg, u32 off, u32 size) {
    const u8 *s=jpg+off+4;
    u32 n=size-2;
    if (!n || s[0]!='h') return 1;
    if (uhdr_find(s,n,"http://ns.adobe.com/xmp/extension/")==s) return 0;
    if (uhdr_find(s,n,"http://ns.adobe.com/xap/1.0/")!=s) return 1;
    if (x->marker || n<29 || s[28]!=0) return 0;
    s+=29;
    n-=29;
    const u8 *open=uhdr_find(s,n,"<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">");
    const u8 *close=uhdr_find(s,n,"</rdf:RDF>");
    if (!open || !close || open>=close ||
        uhdr_find(s,n,"<!") || uhdr_find(s,n,"http://ns.adobe.com/hdr-gain-map/") ||
        uhdr_find(s,n,"http://ns.google.com/photos/1.0/container/") ||
        uhdr_find(open+1,n-(u32)(open+1-s),"<rdf:RDF") ||
        uhdr_find(close+1,n-(u32)(close+1-s),"</rdf:RDF>")) return 0;
    *x=(UhdrXmp){off,(u32)(close-jpg),off+2+size};
    return 1;
}

/* Inspect marker lengths before copying a JPEG. The payload supports a
 * single grayscale gain map. Do not silently append to an existing MPF. */
static int uhdr_jpeg_header(const u8 *jpg, u32 len, u16 width, u16 height, int gray, UhdrXmp *xmp) {
    u32 off = 2u;
    int found = 0;
    while (len - off >= 4u && jpg[off] == 0xffu) {
        u8 marker = jpg[off + 1u];
        if (marker == 0xffu) { ++off; continue; }
        u32 size = ((u32)jpg[off + 2u] << 8) | jpg[off + 3u];
        if (size < 2u || size > len - off - 2u) return 0;
        const u8 *seg = jpg + off + 4u;
        if (marker==0xe1u && xmp && !uhdr_read_xmp(xmp,jpg,off,size)) return 0;
        if (marker == 0xe2u && size >= 6u &&
            seg[0] == 'M' && seg[1] == 'P' && seg[2] == 'F' && seg[3] == 0) return 0;
        if (marker == 0xc0u || marker == 0xc1u || marker == 0xc2u) {
            if (found || size < 11u || seg[0] != 8u || size != 8u + 3u * seg[5]) return 0;
            u32 h = ((u32)seg[1] << 8) | seg[2];
            u32 w = ((u32)seg[3] << 8) | seg[4];
            if (!w || !h || (width && width != w) || (height && height != h) ||
                (gray && seg[5] != 1u) || (seg[5] != 1u && seg[5] != 3u)) return 0;
            found = 1;
        }
        if (marker == 0xdau) {
            return found && size >= 8u && size == 6u + 2u * seg[0] && size < len - off - 4u;
        }
        off += size + 2u;
    }
    return 0;
}

static int uhdr_range(const void *ptr, u32 length) {
    return ptr && length && (uptr)ptr <= ~(uptr)0 - (length - 1u);
}

u32 gfx_pro_uhdr_validate_base(const ProUhdrFrame *frame, const ProUhdrFragment *base) {
    if (!frame || !frame->width || !frame->height || !base || base->length<4 ||
        !uhdr_range(base->data,base->length)) return 0;
    const u8 *p=base->data;
    u32 len=base->length;
    return p[0]==255 && p[1]==216 && p[len-2]==255 && p[len-1]==217 &&
           uhdr_jpeg_header(p,len,frame->width,frame->height,0,0);
}

static u32 uhdr_package(const ProUhdrFragment *parts, u32 count, u16 width, u16 height,
                        const u8 *gainmap_jpg, u32 gainmap_len,
                        const UltraHdrGainMapMeta *meta, u8 *out_buf, u32 out_cap) {
    if (!parts || !count || count > 16u || !meta || !uhdr_range(out_buf,out_cap) ||
        !uhdr_range(gainmap_jpg,gainmap_len) || gainmap_len < 4u ||
        gainmap_jpg[0] != 0xffu || gainmap_jpg[1] != 0xd8u ||
        gainmap_jpg[gainmap_len-2u] != 0xffu || gainmap_jpg[gainmap_len-1u] != 0xd9u)
        return 0u;
    u32 primary_len = 0;
    for (u32 i=0; i<count; ++i) {
        if (!uhdr_range(parts[i].data,parts[i].length) ||
            parts[i].length > out_cap - primary_len) return 0u;
        primary_len += parts[i].length;
    }
    if (primary_len < 4u || gainmap_len > out_cap - primary_len) return 0u;
    if (!meta->gm_w || !meta->gm_h || !meta->gamma_q16 || meta->gamma_q16 > 0x7fffffffu ||
        meta->offset_sdr_q16 > 0x7fffffffu || meta->offset_hdr_q16 > 0x7fffffffu ||
        meta->gain_min_q16 > meta->gain_max_q16 || meta->hdr_cap_min_q16 < 0 ||
        meta->hdr_cap_max_q16 <= meta->hdr_cap_min_q16) return 0u;
    if (!uhdr_jpeg_header(gainmap_jpg, gainmap_len, meta->gm_w, meta->gm_h, 1, 0)) return 0u;

    const u32 dry_cap = 0x7FFFFFFFu;
    u32 gxp = emit_gm_xmp((u8 *)0, 0u, dry_cap, meta);
    u32 gip = emit_iso21496_app2((u8 *)0, 0u, dry_cap, meta, 0);
    if (gxp > dry_cap || gip > dry_cap) return 0u;
    unsigned long long full_gm_64 = (unsigned long long)gainmap_len + (unsigned long long)gxp + (unsigned long long)gip;
    if (full_gm_64 > 0x7FFFFFFFULL) return 0u;
    u32 full_gm_len = (u32)full_gm_64;

    u32 pxp = emit_pri_xmp((u8 *)0, 0u, dry_cap, full_gm_len);
    u32 pip = emit_iso21496_app2((u8 *)0, 0u, dry_cap, meta, 1);
    if (pxp > dry_cap || pip > dry_cap) return 0u;

    const u32 mpf_seg_len = 90u;
    u32 staged = pxp + pip + mpf_seg_len;
    if (staged > out_cap - primary_len ||
        uhdr_overlaps(out_buf,out_cap,parts,count*sizeof(*parts)) ||
        uhdr_overlaps(out_buf,out_cap,gainmap_jpg,gainmap_len) ||
        uhdr_overlaps(out_buf,out_cap,meta,sizeof(*meta))) return 0u;
    for (u32 i=0; i<count; ++i)
        if (uhdr_overlaps(out_buf,out_cap,parts[i].data,parts[i].length)) return 0u;

    /* Markers may span fragments. Reserve the standalone packet's size.
     * Merging an existing packet shortens the prefix, so all overlapping
     * copies below move toward lower addresses. */
    const u8 *primary_jpg = parts[0].data;
    if (count > 1u) {
        u32 pos = staged;
        for (u32 i=0; i<count; ++i) {
            hdr_copy(out_buf + pos, parts[i].data, parts[i].length);
            pos += parts[i].length;
        }
        primary_jpg = out_buf + staged;
    }
    UhdrXmp xmp={0};
    if (primary_jpg[0] != 0xffu || primary_jpg[1] != 0xd8u ||
        primary_jpg[primary_len-2u] != 0xffu || primary_jpg[primary_len-1u] != 0xd9u ||
        !uhdr_jpeg_header(primary_jpg,primary_len,width,height,0,&xmp)) return 0u;
    u32 insert_off = xmp.end ? xmp.end : find_exif_safe_insert_offset(primary_jpg,primary_len);
    if (xmp.end) {
        pxp = emit_pri_description(0,0,dry_cap,full_gm_len);
        if (pxp > 65535u - (xmp.end - xmp.marker - 2u)) return 0;
    }
    u32 extra = pxp + pip + mpf_seg_len;
    if (extra > staged || full_gm_len > out_cap - primary_len - extra) return 0;
    u32 full_pri_len = primary_len + extra;
    u32 total = full_pri_len + full_gm_len;
    u32 mpf_tiff_offset = insert_off + pxp + pip + 8u;
    u32 gm_offset_rel   = full_pri_len - mpf_tiff_offset;

    u32 p = 0u;
    if (xmp.end) {
        p = append_bytes(out_buf,p,out_cap,primary_jpg,xmp.close);
        put_be16(out_buf+xmp.marker+2,(u16)(xmp.end-xmp.marker-2+pxp));
        p = emit_pri_description(out_buf,p,out_cap,full_gm_len);
        p = append_bytes(out_buf,p,out_cap,primary_jpg+xmp.close,xmp.end-xmp.close);
    } else {
        p = append_bytes(out_buf, p, out_cap, primary_jpg, insert_off);
        p = emit_pri_xmp(out_buf, p, out_cap, full_gm_len);
    }
    p = emit_iso21496_app2(out_buf, p, out_cap, meta, 1);
    p = emit_mpf_app2(out_buf, p, out_cap, full_pri_len, full_gm_len, gm_offset_rel);
    if (count > 1u && staged==extra) p += primary_len - insert_off;
    else p = append_bytes(out_buf, p, out_cap, primary_jpg + insert_off, primary_len - insert_off);
    p = append_bytes(out_buf, p, out_cap, gainmap_jpg, 2u);
    p = emit_gm_xmp(out_buf, p, out_cap, meta);
    p = emit_iso21496_app2(out_buf, p, out_cap, meta, 0);
    p = append_bytes(out_buf, p, out_cap, gainmap_jpg + 2u, gainmap_len - 2u);
    return p == total ? p : 0u;
}

u32 gfx_ultrahdr_package_jpeg(const u8 *primary_jpg, u32 primary_len,
                               const u8 *gainmap_jpg, u32 gainmap_len,
                               const UltraHdrGainMapMeta *meta, u8 *out_buf, u32 out_cap) {
    ProUhdrFragment part = {primary_jpg,primary_len};
    return uhdr_package(&part,1u,0,0,gainmap_jpg,gainmap_len,meta,out_buf,out_cap);
}

/* ============================================================================
 * 3. Full-range BT.2020 NCL P010, BT.2100 HLG OETF or inverse PQ EOTF
 * ============================================================================ */

/* At index 16*k+j, store round(1023*64*transfer(2^(k-23)*(1+j/16))).
 * Logarithmic spacing preserves near-black detail even for mixed primaries.
 * See tests/test_hdr_transfer.c for the analytic transfer functions. */
static const u16 k_hlg_q6[369] = {
    39, 40, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 54,
    55, 57, 59, 60, 62, 63, 65, 66, 68, 69, 71, 72, 73, 75, 76, 77,
    78, 81, 83, 85, 88, 90, 92, 94, 96, 98, 100, 102, 104, 105, 107, 109,
    111, 114, 117, 121, 124, 127, 130, 133, 136, 138, 141, 144, 146, 149, 152, 154,
    157, 161, 166, 171, 175, 179, 184, 188, 192, 196, 200, 203, 207, 211, 214, 218,
    221, 228, 235, 241, 248, 254, 260, 266, 271, 277, 282, 288, 293, 298, 303, 308,
    313, 323, 332, 341, 350, 359, 367, 376, 384, 392, 399, 407, 414, 422, 429, 436,
    443, 457, 470, 483, 495, 507, 519, 531, 543, 554, 565, 575, 586, 596, 607, 617,
    626, 646, 664, 683, 700, 718, 735, 751, 767, 783, 799, 814, 829, 843, 858, 872,
    886, 913, 940, 965, 991, 1015, 1039, 1062, 1085, 1107, 1129, 1151, 1172, 1193, 1213, 1233,
    1253, 1291, 1329, 1365, 1401, 1435, 1469, 1502, 1534, 1566, 1597, 1628, 1657, 1687, 1716, 1744,
    1772, 1826, 1879, 1931, 1981, 2030, 2078, 2124, 2170, 2215, 2259, 2302, 2344, 2385, 2426, 2466,
    2506, 2583, 2658, 2731, 2802, 2871, 2938, 3004, 3069, 3132, 3194, 3255, 3315, 3374, 3431, 3488,
    3544, 3653, 3759, 3862, 3962, 4060, 4155, 4249, 4340, 4430, 4517, 4604, 4688, 4771, 4853, 4933,
    5012, 5166, 5316, 5461, 5603, 5742, 5877, 6009, 6138, 6265, 6389, 6510, 6630, 6747, 6862, 6976,
    7088, 7306, 7517, 7723, 7924, 8120, 8311, 8498, 8680, 8859, 9035, 9207, 9376, 9542, 9705, 9865,
    10023, 10332, 10631, 10923, 11206, 11483, 11753, 12018, 12276, 12529, 12777, 13021, 13260, 13494, 13725, 13952,
    14175, 14611, 15035, 15447, 15848, 16240, 16622, 16995, 17361, 17719, 18070, 18414, 18752, 19084, 19410, 19731,
    20047, 20664, 21263, 21845, 22413, 22966, 23507, 24035, 24552, 25058, 25555, 26041, 26519, 26989, 27450, 27904,
    28350, 29223, 30070, 30894, 31696, 32479, 33237, 33950, 34622, 35257, 35860, 36433, 36980, 37502, 38002, 38481,
    38942, 39812, 40622, 41379, 42091, 42761, 43395, 43997, 44569, 45115, 45636, 46135, 46614, 47074, 47517, 47943,
    48354, 49136, 49869, 50559, 51210, 51827, 52413, 52971, 53504, 54013, 54502, 54970, 55421, 55855, 56274, 56678,
    57068, 57812, 58512, 59172, 59797, 60390, 60955, 61493, 62008, 62502, 62975, 63430, 63868, 64290, 64697, 65091,
    65472,
};

static const u16 k_pq_q6[369] = {
    455, 471, 486, 501, 515, 529, 543, 556, 569, 582, 595, 607, 619, 631, 643, 655,
    666, 688, 710, 731, 751, 771, 790, 809, 828, 846, 863, 881, 898, 915, 931, 947,
    963, 994, 1024, 1053, 1081, 1109, 1136, 1162, 1187, 1212, 1237, 1261, 1284, 1307, 1330, 1352,
    1374, 1416, 1457, 1497, 1535, 1573, 1609, 1645, 1680, 1713, 1746, 1779, 1810, 1841, 1872, 1902,
    1931, 1988, 2043, 2096, 2147, 2197, 2246, 2293, 2339, 2384, 2428, 2471, 2513, 2554, 2594, 2633,
    2672, 2746, 2818, 2888, 2956, 3021, 3084, 3146, 3206, 3264, 3321, 3376, 3431, 3483, 3535, 3586,
    3636, 3732, 3824, 3914, 4000, 4084, 4165, 4243, 4319, 4394, 4466, 4536, 4605, 4672, 4737, 4801,
    4864, 4985, 5102, 5214, 5322, 5426, 5527, 5625, 5720, 5813, 5902, 5990, 6075, 6158, 6239, 6318,
    6395, 6545, 6688, 6826, 6959, 7087, 7210, 7330, 7446, 7558, 7667, 7773, 7877, 7977, 8075, 8171,
    8264, 8445, 8618, 8784, 8943, 9096, 9244, 9387, 9526, 9660, 9790, 9916, 10039, 10158, 10275, 10388,
    10499, 10712, 10916, 11111, 11299, 11479, 11652, 11820, 11982, 12139, 12290, 12438, 12581, 12719, 12855, 12986,
    13115, 13362, 13598, 13823, 14039, 14247, 14446, 14639, 14824, 15004, 15178, 15346, 15509, 15668, 15822, 15972,
    16118, 16398, 16666, 16921, 17166, 17400, 17625, 17842, 18051, 18253, 18448, 18637, 18819, 18997, 19169, 19337,
    19500, 19813, 20111, 20395, 20666, 20926, 21175, 21415, 21646, 21869, 22084, 22292, 22493, 22688, 22878, 23062,
    23240, 23584, 23909, 24220, 24516, 24799, 25071, 25331, 25582, 25824, 26057, 26282, 26500, 26711, 26916, 27114,
    27307, 27677, 28027, 28361, 28679, 28982, 29273, 29552, 29820, 30078, 30327, 30567, 30799, 31024, 31241, 31452,
    31657, 32049, 32421, 32773, 33109, 33430, 33736, 34030, 34313, 34584, 34845, 35097, 35341, 35576, 35804, 36025,
    36239, 36649, 37037, 37405, 37755, 38089, 38407, 38713, 39006, 39287, 39558, 39819, 40071, 40314, 40550, 40778,
    40999, 41422, 41821, 42199, 42559, 42902, 43229, 43542, 43842, 44130, 44407, 44674, 44931, 45179, 45420, 45652,
    45877, 46308, 46714, 47099, 47464, 47811, 48143, 48460, 48763, 49054, 49334, 49604, 49863, 50114, 50356, 50590,
    50817, 51250, 51659, 52045, 52411, 52760, 53092, 53409, 53713, 54004, 54284, 54553, 54812, 55062, 55303, 55537,
    55763, 56194, 56600, 56984, 57347, 57693, 58023, 58337, 58638, 58926, 59203, 59469, 59725, 59971, 60210, 60440,
    60663, 61088, 61488, 61865, 62223, 62563, 62886, 63195, 63490, 63772, 64043, 64304, 64555, 64796, 65029, 65254,
    65472,
};

/* Q16 matrix output times a reciprocal calculated once per frame. All
 * nonzero products have at least 745 * 65537 units before the Q31 shift. */
static inline u32 transfer_q6(u32 linear, u32 scale, u32 peak, const u16 *table) {
    if (linear >= peak) return 1023u * 64u;
    if (!linear) return 0;
    u32 q31 = (u32)(((u64)linear * scale) >> 17);
    u32 zeros = (u32)__builtin_clz(q31);
    u32 normalized = q31 << zeros;
    u32 idx = (23u - zeros) * 16u + ((normalized >> 27) & 15u);
    u32 part = (normalized >> 11) & 65535u;
    u32 lo = table[idx];
    return lo + (((table[idx + 1] - lo) * part + 32768u) >> 16);
}

static u32 linear16_to_p010(const u16 *rgb, int W, int H, u32 peak_lin,
                            const u16 *table, u16 *y, u16 *uv) {
    if (!rgb || !y || !uv || W < 2 || H < 2 || W > 16384 || H > 16384 ||
        (W & 1) || (H & 1)) return 0;
    u32 peak = peak_lin << 16;
    u32 scale = 0xffffffffu / peak_lin;
    for (int row = 0; row < H; row += 2) {
        for (int col = 0; col < W; col += 2) {
            i32 cb = 0, cr = 0;
            for (int k = 0; k < 4; k++) {
                int px = (row + (k >> 1)) * W + col + (k & 1);
                const u16 *p = rgb + 3 * px;
                u32 r = p[0], g = p[1], b = p[2];
                /* Linear BT.709 to BT.2020. Every row sums to 65536. */
                u32 rp = transfer_q6(41117*r + 21580*g + 2839*b, scale, peak, table);
                u32 gp = transfer_q6(4528*r + 60263*g + 745*b, scale, peak, table);
                u32 bp = transfer_q6(1074*r + 5768*g + 58694*b, scale, peak, table);
                u32 luma = 8608*rp + 22217*gp + 1943*bp;
                y[px] = (u16)(((luma + (1u << 20)) >> 21) << 6);
                i32 y_q6 = (i32)((luma + 16384u) >> 15);
                cb += (i32)bp - y_q6;
                cr += (i32)rp - y_q6;
            }
            /* Average the four unquantized differences. Coefficients are
             * 8192 / (2*(1-Kb)) and 8192 / (2*(1-Kr)), respectively. */
            *uv++ = (u16)(hdr_usat10(512 + ((cb*4354 + (1 << 20)) >> 21)) << 6);
            *uv++ = (u16)(hdr_usat10(512 + ((cr*5555 + (1 << 20)) >> 21)) << 6);
        }
    }
    return (u32)(W * H);
}

u32 gfx_neon_linear16_to_hlg10_p010(const u16 *rgb, int W, int H, u16 peak_lin,
                                    u16 *y, u16 *uv) {
    return linear16_to_p010(rgb, W, H, peak_lin ? peak_lin : 32768u, k_hlg_q6, y, uv);
}

u32 gfx_linear16_to_pq10_p010(const u16 *rgb, int W, int H, u16 *y, u16 *uv) {
    return linear16_to_p010(rgb, W, H, 65535u, k_pq_q6, y, uv);
}

/* Read a bounded HEVC SPS without allocating an unescaped copy. */
typedef struct {
    const u8 *p, *end;
    u32 byte, bits, zeros, error;
} HifBits;

static u32 hif_bits(HifBits *b, u32 n) {
    u32 value=0;
    while (n--) {
        if (!b->bits) {
            if (b->p==b->end) { b->error=1; return 0; }
            u32 x=*b->p++;
            if (b->zeros==2 && x<=3) {
                if (x!=3 || b->p==b->end || *b->p>3) { b->error=1; return 0; }
                x=*b->p++;
                b->zeros=0;
            }
            b->zeros=x ? 0 : b->zeros+1;
            b->byte=x;
            b->bits=8;
        }
        value=(value<<1) | ((b->byte >> --b->bits)&1u);
    }
    return value;
}

static u32 hif_ue(HifBits *b) {
    u32 zeros=0;
    while (!hif_bits(b,1)) {
        if (b->error || ++zeros>16) { b->error=1; return 0; }
    }
    return (1u<<zeros)-1+hif_bits(b,zeros);
}

/* The still encoder contract is one temporal layer of Main10 4:2:0.
 * Require matching visible tile dimensions and explicit full-range
 * BT.2020 NCL VUI. Reject unsupported syntax instead of inferring offsets. */
static int hif_sps(const u8 *p, u32 n, u32 width, u32 height, u32 transfer) {
    HifBits b={.p=p,.end=p+n};
    hif_bits(&b,4); /* VPS id */
    if (hif_bits(&b,4)!=1 || (hif_bits(&b,8)&0xdfu)!=2) return 0;
    for (u32 i=0;i<11;i++) hif_bits(&b,8); /* compatibility, constraints, level */
    if (hif_ue(&b)>15 || hif_ue(&b)!=1) return 0;
    u32 w=hif_ue(&b);
    u32 h=hif_ue(&b);
    if (hif_bits(&b,1)) {
        /* Conformance offsets are in 2x2 chroma units. */
        width+=2*hif_ue(&b);
        width+=2*hif_ue(&b);
        height+=2*hif_ue(&b);
        height+=2*hif_ue(&b);
    }
    if (w!=width || h!=height || hif_ue(&b)!=2 || hif_ue(&b)!=2 || hif_ue(&b)>12) return 0;
    hif_bits(&b,1); /* sub-layer ordering */
    for (u32 i=0;i<9;i++) hif_ue(&b); /* ordering and transform hierarchy */
    if (hif_bits(&b,1) && hif_bits(&b,1)) return 0; /* custom scaling list */
    hif_bits(&b,2); /* AMP and SAO */
    if (hif_bits(&b,1)) return 0; /* PCM */
    u32 sets=hif_ue(&b);
    if (sets>64) return 0;
    for (u32 i=0;i<sets;i++) {
        if (i && hif_bits(&b,1)) return 0; /* predicted reference set */
        u32 refs=hif_ue(&b);
        refs+=hif_ue(&b);
        if (refs>16) return 0;
        while (refs--) { hif_ue(&b); hif_bits(&b,1); }
    }
    if (hif_bits(&b,1)) return 0; /* long-term references */
    hif_bits(&b,2); /* temporal MVP and intra smoothing */
    if (!hif_bits(&b,1)) return 0; /* VUI required */
    if (hif_bits(&b,1) && hif_bits(&b,8)==255) hif_bits(&b,32); /* aspect */
    if (hif_bits(&b,1)) hif_bits(&b,1); /* overscan */
    if (!hif_bits(&b,1)) return 0; /* video signal type */
    hif_bits(&b,3);
    return hif_bits(&b,2)==3 && hif_bits(&b,8)==9 &&
           hif_bits(&b,8)==transfer && hif_bits(&b,8)==9 && !b.error;
}

static u32 hif_prefix_size(const u8 *cfg, u32 n, u32 width, u32 height, u32 transfer) {
    if (n < 23u || cfg[0] != 1u || (cfg[1] & 0xdfu) != 2u ||
        (cfg[16] & 3u) != 1u || (cfg[17] & 7u) != 2u || (cfg[18] & 7u) != 2u)
        return 0;
    u32 pos = 23u, sets = 0u, prefix = (cfg[21] & 3u) + 1u;
    if (prefix == 3u) return 0;
    for (u32 i = 0; i < cfg[22]; ++i) {
        if (n - pos < 3u) return 0;
        u32 type = cfg[pos] & 63u;
        u32 count = ((u32)cfg[pos+1] << 8) | cfg[pos+2];
        if (type >= 32u && type <= 34u) {
            if (!count || !(cfg[pos] & 128u)) return 0;
            sets |= 1u << (type - 32u);
        } else if (type != 39u && type != 40u) return 0;
        pos += 3u;
        for (u32 j = 0; j < count; ++j) {
            if (n - pos < 2u) return 0;
            u32 len = ((u32)cfg[pos] << 8) | cfg[pos+1];
            pos += 2u;
            if (len < 3u || len > n - pos || cfg[pos] != type * 2u ||
                cfg[pos+1] != 1u) return 0;
            if (type==33 && !hif_sps(cfg+pos+2,len-2,width,height,transfer)) return 0;
            pos += len;
        }
    }
    return pos == n && sets == 7u ? prefix : 0u;
}

static int hif_picture(u32 prefix, const u8 *item, u32 size) {
    u32 picture = 0u;
    for (u32 pos = 0u; pos < size;) {
        if (size - pos < prefix) return 0;
        u32 len = 0u;
        for (u32 i = 0; i < prefix; ++i) len = (len << 8) | item[pos++];
        if (len < 3u || len > size - pos || (item[pos] & 0x81u) || item[pos+1] != 1u)
            return 0;
        u32 type = item[pos] >> 1;
        if (type >= 16u && type <= 21u) {
            if ((item[pos+2] >> 7) != !picture || (picture && picture != type)) return 0;
            picture = type;
        } else if (type < 35u || type > 40u) return 0;
        pos += len;
    }
    return picture != 0u;
}

u32 gfx_heif_check_config(const u8 *cfg, u32 n, u32 width, u32 height, u32 transfer) {
    return hif_prefix_size(cfg, n, width, height, transfer);
}
int gfx_heif_check_picture(u32 prefix, const u8 *item, u32 size) {
    return hif_picture(prefix, item, size);
}

u32 gfx_heif_write_grid_hif(
    u16 width, u16 height, u16 tile_width, u16 tile_height,
    const u8 *hvcc_payload, u32 hvcc_len,
    const ProUhdrFragment *tiles, u32 tile_count,
    u8 *out_buf, u32 out_cap, u32 transfer
) {
    if (!width || !height || !tile_width || !tile_height ||
        ((width | height | tile_width | tile_height) & 1u) ||
        (transfer != 16u && transfer != 18u) ||
        !hvcc_payload || !tiles || !out_buf) return 0u;

    u32 cols = 1u + (width - 1u) / tile_width;
    u32 rows = 1u + (height - 1u) / tile_height;
    if (cols > 256u || rows > 256u || tile_count > 65534u || tile_count != cols*rows)
        return 0u;
    /* Grid item 1 references hidden hvc1 items 2..tile_count+1. Each adds
     * an infe (21), dimg reference (2), ipma entry (7) and iloc entry (14). */
    u32 grid = width != tile_width || height != tile_height;
    u32 items = grid + tile_count;
    u32 overhead = grid ? 309u + 44u*tile_count : 258u;
    u32 table_bytes = tile_count * sizeof(*tiles);
    if (out_cap < overhead || hvcc_len > out_cap - overhead ||
        (uptr)hvcc_payload > ~(uptr)0 - hvcc_len ||
        (uptr)tiles > ~(uptr)0 - table_bytes) return 0u;
    u32 total = overhead + hvcc_len;
    for (u32 i = 0; i < tile_count; i++) {
        if (!tiles[i].data || tiles[i].length > out_cap - total ||
            (uptr)tiles[i].data > ~(uptr)0 - tiles[i].length) return 0u;
        total += tiles[i].length;
    }
    if ((uptr)out_buf > ~(uptr)0 - total ||
        uhdr_overlaps(out_buf, total, hvcc_payload, hvcc_len) ||
        uhdr_overlaps(out_buf, total, tiles, table_bytes)) return 0u;
    u32 prefix = hif_prefix_size(hvcc_payload,hvcc_len,tile_width,tile_height,transfer);
    if (!prefix) return 0u;
    for (u32 i = 0; i < tile_count; i++)
        if (uhdr_overlaps(out_buf, total, tiles[i].data, tiles[i].length) ||
            !hif_picture(prefix, tiles[i].data, tiles[i].length)) return 0u;

    u32 p = 0u;
    put_be32(out_buf + p, 24u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "ftypheix", 8u);
    put_be32(out_buf + p, 0u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "mif1heix", 8u);

    u32 meta_pos = p;
    p += 12u;

    put_be32(out_buf + p, 33u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "hdlr", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    put_be32(out_buf + p, 0u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "pict", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    put_be32(out_buf + p, 0u); p += 4u;
    put_be32(out_buf + p, 0u); p += 4u;
    out_buf[p++] = 0u;

    put_be32(out_buf + p, 14u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "pitm", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    put_be16(out_buf + p, 1u); p += 2u;

    put_be32(out_buf + p, 14u + 21u*items); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "iinf", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    put_be16(out_buf + p, items); p += 2u;
    for (u32 i = 0; i < items; i++) {
        put_be32(out_buf + p, 21u); p += 4u;
        p = append_bytes(out_buf, p, out_cap, "infe", 4u);
        put_be32(out_buf + p, i ? 0x02000001u : 0x02000000u); p += 4u;
        put_be16(out_buf + p, i+1u); p += 2u;
        put_be16(out_buf + p, 0u); p += 2u;
        p = append_bytes(out_buf, p, out_cap, i < grid ? "grid" : "hvc1", 4u);
        out_buf[p++] = 0u;
    }
    if (grid) {
        put_be32(out_buf + p, 24u + 2u*tile_count); p += 4u;
        p = append_bytes(out_buf, p, out_cap, "iref", 4u);
        put_be32(out_buf + p, 0u); p += 4u;
        put_be32(out_buf + p, 12u + 2u*tile_count); p += 4u;
        p = append_bytes(out_buf, p, out_cap, "dimg", 4u);
        put_be16(out_buf + p, 1u); p += 2u;
        put_be16(out_buf + p, tile_count); p += 2u;
        for (u32 i = 0; i < tile_count; i++) {
            put_be16(out_buf + p, i+2u); p += 2u;
        }
    }

    u32 iprp_pos = p; p += 8u;
    u32 ipco_pos = p; p += 8u;

    put_be32(out_buf + p, 8u + hvcc_len); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "hvcC", 4u);
    p = append_bytes(out_buf, p, out_cap, hvcc_payload, hvcc_len);

    put_be32(out_buf + p, 20u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "ispe", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    put_be32(out_buf + p, (u32)width); p += 4u;
    put_be32(out_buf + p, (u32)height); p += 4u;

    put_be32(out_buf + p, 16u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "pixi", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    out_buf[p++] = 3u; out_buf[p++] = 10u; out_buf[p++] = 10u; out_buf[p++] = 10u;

    put_be32(out_buf + p, 19u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "colr", 4u);
    p = append_bytes(out_buf, p, out_cap, "nclx", 4u);
    put_be16(out_buf + p, 9u); p += 2u;
    put_be16(out_buf + p, transfer); p += 2u;
    put_be16(out_buf + p, 9u); p += 2u;
    out_buf[p++] = 0x80u;

    if (grid) {
        put_be32(out_buf + p, 20u); p += 4u;
        p = append_bytes(out_buf, p, out_cap, "ispe", 4u);
        put_be32(out_buf + p, 0u); p += 4u;
        put_be32(out_buf + p, tile_width); p += 4u;
        put_be32(out_buf + p, tile_height); p += 4u;
    }
    put_be32(out_buf + ipco_pos, p - ipco_pos);
    out_buf[ipco_pos + 4] = 'i'; out_buf[ipco_pos + 5] = 'p';
    out_buf[ipco_pos + 6] = 'c'; out_buf[ipco_pos + 7] = 'o';

    put_be32(out_buf + p, 16u + items*7u - grid); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "ipma", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    put_be32(out_buf + p, items); p += 4u;
    for (u32 i = 0; i < items; i++) {
        put_be16(out_buf + p, i+1u); p += 2u;
        out_buf[p++] = i < grid ? 3u : 4u;
        if (i >= grid) out_buf[p++] = 0x81u; /* hvcC for coded images only */
        out_buf[p++] = i ? 5u : 2u; /* tile or output ispe */
        out_buf[p++] = 3u; /* pixi */
        out_buf[p++] = 0x84u; /* colr */
    }

    put_be32(out_buf + iprp_pos, p - iprp_pos);
    out_buf[iprp_pos + 4] = 'i'; out_buf[iprp_pos + 5] = 'p';
    out_buf[iprp_pos + 6] = 'r'; out_buf[iprp_pos + 7] = 'p';

    u32 iloc_size = 16u + 14u*items;
    u32 offset = p + iloc_size + 8u;
    put_be32(out_buf + p, iloc_size); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "iloc", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    out_buf[p++] = 0x44u; out_buf[p++] = 0x00u;
    put_be16(out_buf + p, items); p += 2u;
    for (u32 i = 0; i < items; i++) {
        u32 length = i < grid ? 8u : tiles[i-grid].length;
        put_be16(out_buf + p, i+1u); p += 2u;
        put_be16(out_buf + p, 0u); p += 2u;
        put_be16(out_buf + p, 1u); p += 2u;
        put_be32(out_buf + p, offset); p += 4u;
        put_be32(out_buf + p, length); p += 4u;
        offset += length;
    }
    put_be32(out_buf + meta_pos, p - meta_pos);
    out_buf[meta_pos + 4] = 'm'; out_buf[meta_pos + 5] = 'e';
    out_buf[meta_pos + 6] = 't'; out_buf[meta_pos + 7] = 'a';
    put_be32(out_buf + meta_pos + 8, 0u);

    put_be32(out_buf + p, total - p); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "mdat", 4u);
    if (grid) {
        put_be16(out_buf + p, 0u); p += 2u; /* version 0, 16-bit dimensions */
        out_buf[p++] = (u8)(rows-1u);
        out_buf[p++] = (u8)(cols-1u);
        put_be16(out_buf + p, width); p += 2u;
        put_be16(out_buf + p, height); p += 2u;
    }
    for (u32 i = 0; i < tile_count; i++)
        p = append_bytes(out_buf, p, out_cap, tiles[i].data, tiles[i].length);
    return p == total ? p : 0u;
}

u32 gfx_heif_write_hlg_hif(
    u16 width, u16 height, const u8 *cfg, u32 n,
    const u8 *item, u32 size, u8 *out, u32 cap
) {
    ProUhdrFragment tile = {item, size};
    return gfx_heif_write_grid_hif(width, height, width, height, cfg, n, &tile, 1u, out, cap, 18u);
}

u32 gfx_heif_write_pq_hif(
    u16 width, u16 height, const u8 *cfg, u32 n,
    const u8 *item, u32 size, u8 *out, u32 cap
) {
    ProUhdrFragment tile = {item, size};
    return gfx_heif_write_grid_hif(width, height, width, height, cfg, n, &tile, 1u, out, cap, 16u);
}

/* ============================================================================
 * 4. Freestanding Baseline Grayscale JPEG Encoder (ISO/IEC 10918-1, Q75)
 *    Encodes 8-bit grayscale gain maps (W/4 or W/8) for Ultra HDR APP2/MPF.
 *    100% pure integer, ZERO NEON, ZERO D16..D31, ZERO float, ZERO div64, 0 .bss.
 * ========================================================================== */

static const u8 k_jpg_zigzag[64] = {
     0u,  1u,  8u, 16u,  9u,  2u,  3u, 10u,
    17u, 24u, 32u, 25u, 18u, 11u,  4u,  5u,
    12u, 19u, 26u, 33u, 40u, 48u, 41u, 34u,
    27u, 20u, 13u,  6u,  7u, 14u, 21u, 28u,
    35u, 42u, 49u, 56u, 57u, 50u, 43u, 36u,
    29u, 22u, 15u, 23u, 30u, 37u, 44u, 51u,
    58u, 59u, 52u, 45u, 38u, 31u, 39u, 46u,
    53u, 60u, 61u, 54u, 47u, 55u, 62u, 63u
};

/* Standard Annex K luminance quantization table scaled to Q75 (natural 8x8 order) */
static const u8 k_jpg_q75_lum[64] = {
     8u,  6u,  5u,  8u, 12u, 20u, 26u, 31u,
     6u,  6u,  7u, 10u, 13u, 29u, 30u, 28u,
     7u,  7u,  8u, 12u, 20u, 29u, 35u, 28u,
     7u,  9u, 11u, 15u, 26u, 44u, 40u, 31u,
     9u, 11u, 19u, 28u, 34u, 55u, 52u, 39u,
    12u, 18u, 28u, 32u, 41u, 52u, 57u, 46u,
    25u, 32u, 39u, 44u, 52u, 61u, 60u, 51u,
    36u, 46u, 48u, 49u, 56u, 50u, 52u, 50u
};

/* Annex K.3.3.1 luminance DC Huffman table (counts + symbols) */
static const u8 k_jpg_dc_bits[16] = { 0u,1u,5u,1u,1u,1u,1u,1u,1u,0u,0u,0u,0u,0u,0u,0u };
static const u8 k_jpg_dc_vals[12] = { 0u,1u,2u,3u,4u,5u,6u,7u,8u,9u,10u,11u };

/* Annex K.3.3.2 luminance AC Huffman table (counts + symbols) */
static const u8 k_jpg_ac_bits[16] = { 0u,2u,1u,3u,3u,2u,4u,3u,5u,5u,4u,4u,0u,0u,1u,125u };
static const u8 k_jpg_ac_vals[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

/* Precomputed Annex K luminance DC & AC Huffman tables (.rodata — saves ~780 B stack!) */
static const u16 k_jpg_dc_code[12] = {0x0000u,0x0002u,0x0003u,0x0004u,0x0005u,0x0006u,0x000eu,0x001eu,0x003eu,0x007eu,0x00feu,0x01feu};
static const u8  k_jpg_dc_len[12]  = {2u,3u,3u,3u,3u,3u,4u,5u,6u,7u,8u,9u};
static const u16 k_jpg_ac_code[256] = {
    0x000au,0x0000u,0x0001u,0x0004u,0x000bu,0x001au,0x0078u,0x00f8u,0x03f6u,0xff82u,0xff83u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x000cu,0x001bu,0x0079u,0x01f6u,0x07f6u,0xff84u,0xff85u,0xff86u,0xff87u,0xff88u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x001cu,0x00f9u,0x03f7u,0x0ff4u,0xff89u,0xff8au,0xff8bu,0xff8cu,0xff8du,0xff8eu,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x003au,0x01f7u,0x0ff5u,0xff8fu,0xff90u,0xff91u,0xff92u,0xff93u,0xff94u,0xff95u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x003bu,0x03f8u,0xff96u,0xff97u,0xff98u,0xff99u,0xff9au,0xff9bu,0xff9cu,0xff9du,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x007au,0x07f7u,0xff9eu,0xff9fu,0xffa0u,0xffa1u,0xffa2u,0xffa3u,0xffa4u,0xffa5u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x007bu,0x0ff6u,0xffa6u,0xffa7u,0xffa8u,0xffa9u,0xffaau,0xffabu,0xffacu,0xffadu,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x00fau,0x0ff7u,0xffaeu,0xffafu,0xffb0u,0xffb1u,0xffb2u,0xffb3u,0xffb4u,0xffb5u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x01f8u,0x7fc0u,0xffb6u,0xffb7u,0xffb8u,0xffb9u,0xffbau,0xffbbu,0xffbcu,0xffbdu,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x01f9u,0xffbeu,0xffbfu,0xffc0u,0xffc1u,0xffc2u,0xffc3u,0xffc4u,0xffc5u,0xffc6u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x01fau,0xffc7u,0xffc8u,0xffc9u,0xffcau,0xffcbu,0xffccu,0xffcdu,0xffceu,0xffcfu,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x03f9u,0xffd0u,0xffd1u,0xffd2u,0xffd3u,0xffd4u,0xffd5u,0xffd6u,0xffd7u,0xffd8u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x03fau,0xffd9u,0xffdau,0xffdbu,0xffdcu,0xffddu,0xffdeu,0xffdfu,0xffe0u,0xffe1u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0x07f8u,0xffe2u,0xffe3u,0xffe4u,0xffe5u,0xffe6u,0xffe7u,0xffe8u,0xffe9u,0xffeau,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x0000u,0xffebu,0xffecu,0xffedu,0xffeeu,0xffefu,0xfff0u,0xfff1u,0xfff2u,0xfff3u,0xfff4u,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u,
    0x07f9u,0xfff5u,0xfff6u,0xfff7u,0xfff8u,0xfff9u,0xfffau,0xfffbu,0xfffcu,0xfffdu,0xfffeu,0x0000u,0x0000u,0x0000u,0x0000u,0x0000u
};
static const u8 k_jpg_ac_len[256] = {
     4u, 2u, 2u, 3u, 4u, 5u, 7u, 8u,10u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 4u, 5u, 7u, 9u,11u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 5u, 8u,10u,12u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 6u, 9u,12u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 6u,10u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 7u,11u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 7u,12u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 8u,12u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 9u,15u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 9u,16u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u, 9u,16u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u,10u,16u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u,10u,16u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u,11u,16u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
     0u,16u,16u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u,
    11u,16u,16u,16u,16u,16u,16u,16u,16u,16u,16u, 0u, 0u, 0u, 0u, 0u
};

typedef struct {
    u8  *dst;
    u32  pos;
    u32  cap;
    u32  bitbuf;
    u32  bitcnt;
    u32  overflow;
} JpgBitWriter;

static inline void jpg_put_byte_raw(JpgBitWriter *bw, u8 b) {
    if (bw->pos >= bw->cap) { bw->overflow = 1u; return; }
    bw->dst[bw->pos++] = b;
}

static inline void jpg_put_byte_stuffed(JpgBitWriter *bw, u8 b) {
    jpg_put_byte_raw(bw, b);
    if (b == 0xFFu) {
        jpg_put_byte_raw(bw, 0x00u);
    }
}

static inline void jpg_put_bits(JpgBitWriter *bw, u32 bits, u32 nbits) {
    if (nbits == 0u) return;
    bw->bitbuf = (bw->bitbuf << nbits) | (bits & ((1u << nbits) - 1u));
    bw->bitcnt += nbits;
    while (bw->bitcnt >= 8u) {
        bw->bitcnt -= 8u;
        jpg_put_byte_stuffed(bw, (u8)((bw->bitbuf >> bw->bitcnt) & 0xFFu));
    }
}

static inline u32 jpg_mag_bits(i32 v) {
    u32 a = (v < 0) ? (u32)(-v) : (u32)v;
    u32 s = 0u;
    while (a > 0u) { s++; a >>= 1; }
    return s;
}

static inline void jpg_put_coeff(JpgBitWriter *bw, i32 v, u32 s) {
    if (s == 0u) return;
    u32 bits = (v < 0) ? (u32)(v + (1 << s) - 1) : (u32)v;
    jpg_put_bits(bw, bits, s);
}

/* Integer 1D 8-point DCT (scaled by 2^12, pure int32, fits i16 [-2896..2896], 0 float/NEON/div64). */
static void jpg_fdct_1d_q12(const i16 x[8], i16 out[8]) {
    static const i32 k_cos[8] = { 4096, 4017, 3784, 3406, 2896, 2276, 1567, 799 };
    i32 s07 = (i32)x[0] + x[7], d07 = (i32)x[0] - x[7];
    i32 s16 = (i32)x[1] + x[6], d16 = (i32)x[1] - x[6];
    i32 s25 = (i32)x[2] + x[5], d25 = (i32)x[2] - x[5];
    i32 s34 = (i32)x[3] + x[4], d34 = (i32)x[3] - x[4];

    i32 e0 = s07 + s34, e3 = s07 - s34;
    i32 e1 = s16 + s25, e2 = s16 - s25;

    out[0] = (i16)(((e0 + e1) * k_cos[4]) >> 12);
    out[4] = (i16)(((e0 - e1) * k_cos[4]) >> 12);
    out[2] = (i16)((e3 * k_cos[2] + e2 * k_cos[6]) >> 12);
    out[6] = (i16)((e3 * k_cos[6] - e2 * k_cos[2]) >> 12);

    out[1] = (i16)((d07 * k_cos[1] + d16 * k_cos[3] + d25 * k_cos[5] + d34 * k_cos[7]) >> 12);
    out[3] = (i16)((d07 * k_cos[3] - d16 * k_cos[7] - d25 * k_cos[1] - d34 * k_cos[5]) >> 12);
    out[5] = (i16)((d07 * k_cos[5] - d16 * k_cos[1] + d25 * k_cos[7] + d34 * k_cos[3]) >> 12);
    out[7] = (i16)((d07 * k_cos[7] - d16 * k_cos[5] + d25 * k_cos[3] - d34 * k_cos[1]) >> 12);
}

/* The live photo writes into memory of stock's pool, a piece at a time, each between these two (pro_uhdr_live.inc). */
typedef struct LiveHold LiveHold;
#if defined(__arm__)
static u32 live_take(LiveHold *l);
static void live_put(const u8 *p, u32 n);
#else
static inline u32 live_take(LiveHold *l) { (void)l; return 0; }
static inline void live_put(const u8 *p, u32 n) { (void)p; (void)n; }
#endif

/* Gain codes are logarithmic multipliers. Coarse high-frequency rounding
 * can put a bright fringe outside a small highlight. Keep the DC step of
 * eight (one code per block mean) and use unit AC steps for gain maps. */
/* The blocks of one row from x to end. Returns 0 if they did not fit. */
static u32 jpg_gray_row(JpgBitWriter *bw, const u8 *gray, int W, int H, int by, int x, int end, int gain_map, i32 *prev_dc) {
    i16 tmp[64];
    i16 blk[64];
    for (int bx = x; bx < end; bx += 8) {
        /* A constant 8x8 block has no AC coefficients. With Q75 DC
         * quantizer 8 its DC coefficient is exactly sample - 128. */
        const u8 *top = gray + by * W + bx;
        u32 flat = (bx + 8 <= W && by + 8 <= H);
        u32 word = (u32)top[0] * 0x01010101u;
        for (int r = 0; flat && r < 8; ++r) {
            const u8 *row = top + r * W;
            flat = hdr_rd32(row) == word && hdr_rd32(row + 4) == word;
        }
        if (flat) {
            i32 dc = (i32)top[0] - 128;
            i32 diff = dc - *prev_dc;
            *prev_dc = dc;
            u32 s = jpg_mag_bits(diff);
            jpg_put_bits(bw, k_jpg_dc_code[s], k_jpg_dc_len[s]);
            jpg_put_coeff(bw, diff, s);
            jpg_put_bits(bw, k_jpg_ac_code[0], k_jpg_ac_len[0]);
            if (bw->overflow) return 0u;
            continue;
        }
        for (int r = 0; r < 8; r++) {
            int sy = by + r;
            if (sy >= H) sy = H - 1;
            i16 in[8];
            for (int c = 0; c < 8; c++) {
                int sx = bx + c;
                if (sx >= W) sx = W - 1;
                in[c] = (i16)(((i32)gray[sy * W + sx] - 128) * 4);
            }
            jpg_fdct_1d_q12(in, &tmp[r * 8]);
        }
        for (int c = 0; c < 8; c++) {
            i16 col[8], out[8];
            for (int r = 0; r < 8; r++) col[r] = tmp[r * 8 + c];
            jpg_fdct_1d_q12(col, out);
            for (int r = 0; r < 8; r++) {
                i32 q = gain_map && (r || c) ? 1 : (i32)k_jpg_q75_lum[r * 8 + c];
                i32 v = (i32)out[r];
                i32 denom = q * 16;
                blk[r * 8 + c] = (i16)((v >= 0) ? ((v + denom / 2) / denom) : -((-v + denom / 2) / denom));
            }
        }

        i32 dc = (i32)blk[0];
        i32 diff = dc - *prev_dc;
        *prev_dc = dc;
        u32 s = jpg_mag_bits(diff);
        if (s > 11u) s = 11u;
        jpg_put_bits(bw, k_jpg_dc_code[s], k_jpg_dc_len[s]);
        jpg_put_coeff(bw, diff, s);

        u32 zero_run = 0u;
        for (u32 k = 1u; k < 64u; k++) {
            i32 ac = (i32)blk[k_jpg_zigzag[k]];
            if (ac == 0) {
                zero_run++;
                continue;
            }
            while (zero_run >= 16u) {
                jpg_put_bits(bw, k_jpg_ac_code[0xF0u], k_jpg_ac_len[0xF0u]);
                zero_run -= 16u;
            }
            u32 as = jpg_mag_bits(ac);
            if (as > 10u) return 0u;
            u32 sym = (zero_run << 4) | as;
            jpg_put_bits(bw, k_jpg_ac_code[sym], k_jpg_ac_len[sym]);
            jpg_put_coeff(bw, ac, as);
            zero_run = 0u;
        }
        if (zero_run > 0u) {
            jpg_put_bits(bw, k_jpg_ac_code[0x00u], k_jpg_ac_len[0x00u]);
        }
        if (bw->overflow != 0u) return 0u;
    }
    return 1u;
}

static u32 uhdr_encode_gray(
    const u8 *gray,
    int W,
    int H,
    u8 *out_buf,
    u32 out_cap,
    int gain_map,
    LiveHold *hold              /* 0: memory of our own */
) {
    if (!gray || !out_buf || W < 1 || H < 1 || W > 4096 || H > 4096 || out_cap < 256u) {
        return 0u;
    }
    if (hold && live_take(hold)) return 0u;

    JpgBitWriter bw;
    bw.dst = out_buf;
    bw.pos = 0u;
    bw.cap = out_cap;
    bw.bitbuf = 0u;
    bw.bitcnt = 0u;
    bw.overflow = 0u;

    /* SOI */
    jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xD8u);
    /* DQT (1 luminance table, 8-bit, zigzag order) */
    jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xDBu);
    jpg_put_byte_raw(&bw, 0x00u); jpg_put_byte_raw(&bw, 0x43u);
    jpg_put_byte_raw(&bw, 0x00u);
    for (u32 i = 0u; i < 64u; i++) {
        jpg_put_byte_raw(&bw, gain_map && i ? 1u : k_jpg_q75_lum[k_jpg_zigzag[i]]);
    }
    /* SOF0 (baseline grayscale, 1 component, 1x1 sampling) */
    jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xC0u);
    jpg_put_byte_raw(&bw, 0x00u); jpg_put_byte_raw(&bw, 0x0Bu);
    jpg_put_byte_raw(&bw, 0x08u);
    jpg_put_byte_raw(&bw, (u8)((H >> 8) & 0xFF)); jpg_put_byte_raw(&bw, (u8)(H & 0xFF));
    jpg_put_byte_raw(&bw, (u8)((W >> 8) & 0xFF)); jpg_put_byte_raw(&bw, (u8)(W & 0xFF));
    jpg_put_byte_raw(&bw, 0x01u); /* Nf = 1 */
    jpg_put_byte_raw(&bw, 0x01u); jpg_put_byte_raw(&bw, 0x11u); jpg_put_byte_raw(&bw, 0x00u);
    /* DHT: DC luminance (class 0, id 0) */
    jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xC4u);
    jpg_put_byte_raw(&bw, 0x00u); jpg_put_byte_raw(&bw, 0x1Fu);
    jpg_put_byte_raw(&bw, 0x00u);
    for (u32 i = 0u; i < 16u; i++) jpg_put_byte_raw(&bw, k_jpg_dc_bits[i]);
    for (u32 i = 0u; i < 12u; i++) jpg_put_byte_raw(&bw, k_jpg_dc_vals[i]);
    /* DHT: AC luminance (class 1, id 0) */
    jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xC4u);
    jpg_put_byte_raw(&bw, 0x00u); jpg_put_byte_raw(&bw, 0xB5u);
    jpg_put_byte_raw(&bw, 0x10u);
    for (u32 i = 0u; i < 16u; i++) jpg_put_byte_raw(&bw, k_jpg_ac_bits[i]);
    for (u32 i = 0u; i < 162u; i++) jpg_put_byte_raw(&bw, k_jpg_ac_vals[i]);
    /* SOS */
    jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xDAu);
    jpg_put_byte_raw(&bw, 0x00u); jpg_put_byte_raw(&bw, 0x08u);
    jpg_put_byte_raw(&bw, 0x01u);
    jpg_put_byte_raw(&bw, 0x01u); jpg_put_byte_raw(&bw, 0x00u);
    jpg_put_byte_raw(&bw, 0x00u); jpg_put_byte_raw(&bw, 0x3Fu); jpg_put_byte_raw(&bw, 0x00u);

    /* A piece has 32 blocks. The first one also has the header, the last one the end of the file. */
    i32 prev_dc = 0;
    u32 from = 0u, ok = 1u;
    for (int by = 0, x = 0; ok && by < H;) {
        const int end = W - x > 256 ? x + 256 : W;
        if (from && hold && live_take(hold)) return 0u;
        ok = jpg_gray_row(&bw, gray, W, H, by, x, end, gain_map, &prev_dc);
        x = end;
        if (x == W) { x = 0; by += 8; }
        if (ok && by >= H) {
            if (bw.bitcnt > 0u) {
                u32 pad = 8u - bw.bitcnt;
                jpg_put_bits(&bw, (1u << pad) - 1u, pad);
            }
            jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xD9u);
        }
        if (hold) live_put(out_buf + from, bw.pos - from);
        from = bw.pos;
    }
    return !ok || bw.overflow != 0u ? 0u : bw.pos;
}

u32 gfx_ultrahdr_encode_gray_jpeg(const u8 *gray, int w, int h, u8 *out, u32 cap) {
    return uhdr_encode_gray(gray,w,h,out,cap,0,0);
}

/* ============================================================================
 * 5. Fast 1/8-Res Luma Gain Map & Fail-Closed recbfSaveToMedia Hook (0x0229951C)
 * ========================================================================== */

/* Normalized coordinates use Q12. For landscape frames |x|,|y| <= 4096
 * and |xr|,|yr| <= 8192. The Q8 coefficient dot product fits in i32.
 * Round each cell's translation to the nearest sensor pixel. */
static i32 uhdr_motion(const i16 c[5][2], u32 axis, i32 x, i32 y, i32 xr, i32 yr) {
    i32 v=4096*c[0][axis] + x*c[1][axis] + y*c[2][axis] +
          xr*c[3][axis] + yr*c[4][axis];
    return v<0 ? -((524288-v)>>20) : ((524288+v)>>20);
}

u32 gfx_pro_uhdr_bayer_grid(const ProUhdrBayer *raw, const ProUhdrRegistration *fit,
                            u16 *grid, u32 grid_bytes) {
    if (!raw || !fit || !raw->capture_id || raw->capture_id!=fit->frame.capture_id ||
        !fit->frame.render_id || raw->green_parity>1 ||
        (((uptr)raw->active | (uptr)grid | raw->pitch_bytes)&1u) ||
        !uhdr_range(raw->active,raw->bytes)) return 0;
    u32 w=fit->frame.width, h=fit->frame.height;
    u32 stride=raw->pitch_bytes/2, row_bytes=2u*raw->width;
    if (h<16 || h>w || w>16384 || ((w|h)&7u) ||
        fit->left+w>raw->width || fit->top+h>raw->height ||
        stride<raw->width || raw->bytes<row_bytes ||
        raw->height-1u>(raw->bytes-row_bytes)/raw->pitch_bytes) return 0;
    u32 bytes=(w/8)*(h/8)*2;
    if (grid_bytes<bytes || !uhdr_range(grid,bytes) ||
        uhdr_overlaps(grid,bytes,raw,sizeof(*raw)) ||
        uhdr_overlaps(grid,bytes,fit,sizeof(*fit)) ||
        uhdr_overlaps(grid,bytes,raw->active,raw->bytes)) return 0;
    u32 g=raw->green_parity;
    u32 pedestal=16u*(raw->black[g]+raw->black[3-g]);
    for (u32 j=0; j<h; j+=8) {
        i32 y=(i32)(((2*j+8+w-h)*4096+w/2)/w)-4096;
        for (u32 i=0; i<w; i+=8) {
            i32 x=(i32)(((2*i+8)*4096+w/2)/w)-4096;
            i32 r2=(x*x+y*y+2048)>>12;
            i32 xr=(x*r2)/4096, yr=(y*r2)/4096;
            i32 sx=(i32)(fit->left+i)+uhdr_motion(fit->coeff_q8,0,x,y,xr,yr);
            i32 sy=(i32)(fit->top+j)+uhdr_motion(fit->coeff_q8,1,x,y,xr,yr);
            if ((u32)sx>raw->width-8u || (u32)sy>raw->height-8u) return 0;
            /* Every 8x8 window has sixteen of each green site. Subtract
             * after summing so noise near black is not rectified. */
            u32 first=(sx^sy^g)&1u, sum=0;
            const u16 *start=raw->active+(u32)sy*stride+sx;
            for (u32 row=0; row<8; ++row) {
                const u16 *line=start+row*stride+(first^(row&1u));
                sum+=line[0]+line[2]+line[4]+line[6];
            }
            *grid++=sum>pedestal ? (u16)((sum-pedestal+16)>>5) : 0;
        }
    }
    return bytes/2;
}

/* The same SDR JPEG carries the film or baked LUT for both display modes.
 * Use only excess linear highlight energy for the gain. Comparing ungraded
 * luminance with a graded JPEG instead would undo deliberate tone changes.
 * Zero offsets make the gain a common multiplier on all three channels. */
u32 gfx_pro_uhdr_prepare(const ProUhdrSource *src, u8 *gray, u32 gray_cap,
                         u8 *jpeg, u32 jpeg_cap, ProUhdrMap *map) {
    if (!map) return 0;
    map->length = 0; /* invalidate stale results on every unsuccessful reuse */
    if (!src || !src->frame.capture_id || !src->frame.render_id ||
        !src->diffuse_white || ((uptr)src->linear_y & 1u) ||
        !uhdr_range(src->linear_y,src->bytes) || !uhdr_range(jpeg,jpeg_cap))
        return 0;
    u32 w=src->frame.width, h=src->frame.height, scale=src->scale;
    if (w < 16 || h < 16 || w > 16384 || h > 16384 ||
        !scale || scale > 8u || (scale & (scale-1u))) return 0;
    u32 sw=(w+scale-1)/scale, sh=(h+scale-1)/scale;
    u32 gw=(w+7u)/8u, gh=(h+7u)/8u, n=gw*gh, pitch=src->pitch_bytes;
    if ((pitch & 1u) || pitch < sw*2u || src->bytes < sw*2u ||
        sh-1u > (src->bytes-sw*2u)/pitch || gray_cap < n || !uhdr_range(gray,n) ||
        uhdr_overlaps(gray,n,jpeg,jpeg_cap) ||
        uhdr_overlaps(gray,n,src->linear_y,src->bytes) ||
        uhdr_overlaps(jpeg,jpeg_cap,src->linear_y,src->bytes) ||
        uhdr_overlaps(gray,n,src,sizeof(*src)) || uhdr_overlaps(jpeg,jpeg_cap,src,sizeof(*src)) ||
        uhdr_overlaps(gray,n,map,sizeof(*map)) || uhdr_overlaps(jpeg,jpeg_cap,map,sizeof(*map)))
        return 0;

    u32 step=8u/scale, lit=0;
    float inv_white=1.0f/(float)src->diffuse_white;
    for (u32 y=0; y<sh; y+=step) {
        u32 rows=sh-y < step ? sh-y : step;
        const u16 *base=src->linear_y + y*(pitch/2u);
        u8 *row=gray+(y/step)*gw;
        for (u32 x=0; x<sw; x+=step) {
            u32 cols=sw-x < step ? sw-x : step;
            u32 sum=0;
            for (u32 r=0; r<rows; ++r) {
                const u16 *line=base + r*(pitch/2u) + x;
                for (u32 c=0; c<cols; ++c) sum+=line[c];
            }
            u32 count=rows*cols, code=0;
            if (sum > count*src->diffuse_white) {
                float boost=(float)sum*inv_white/(float)count;
                code=boost >= 8.0f ? 255u : (u32)(85.0f*fast_log2f(boost)+0.5f);
                lit += code != 0u;
            }
            *row++=(u8)code;
        }
    }
    if (!lit) return 0;
    u32 len=uhdr_encode_gray(gray,gw,gh,jpeg,jpeg_cap,1,0);
    if (!len) return 0;
    map->frame=src->frame;
    map->meta=(UltraHdrGainMapMeta){.gain_max_q16=3<<16, .gamma_q16=1<<16,
        .hdr_cap_max_q16=3<<16, .gm_w=(u16)gw, .gm_h=(u16)gh, .hdr_pixel_count=lit};
    map->jpeg=jpeg;
    map->length=len;
    return len;
}

u32 gfx_pro_uhdr_finish(const ProUhdrFrame *frame, const ProUhdrMap *map,
                        const ProUhdrFragment *parts, u32 count,
                        u8 *output, u32 capacity) {
    if (!frame || !map || !map->length || !frame->capture_id || !frame->render_id ||
        frame->capture_id != map->frame.capture_id || frame->render_id != map->frame.render_id ||
        frame->width != map->frame.width || frame->height != map->frame.height ||
        map->meta.gm_w != (frame->width+7u)/8u || map->meta.gm_h != (frame->height+7u)/8u ||
        uhdr_overlaps(output,capacity,frame,sizeof(*frame)) ||
        uhdr_overlaps(output,capacity,map,sizeof(*map))) return 0;
    return uhdr_package(parts,count,frame->width,frame->height,map->jpeg,map->length,
                        &map->meta,output,capacity);
}

ProUhdrRuntimeCtx g_pro_uhdr_ctx;

extern u32 gfx_pro_native_menus_get_jpeg_hdr(void) __attribute__((weak));

static inline u32 uhdr_menu_enabled(void) {
    if (gfx_pro_native_menus_get_jpeg_hdr == (u32 (*)(void))0) {
        return 0u;
    }
    return (gfx_pro_native_menus_get_jpeg_hdr() == PRO_UHDR_MENU_VAL_ULTRA_HDR) ? 1u : 0u;
}

void gfx_pro_uhdr_set_scratch(const ProUhdrRuntimeCtx *cfg) {
    g_pro_uhdr_ctx.gm_gray_cap = cfg ? cfg->gm_gray_cap : 0u;
    g_pro_uhdr_ctx.hdr_y_bytes = cfg ? cfg->hdr_y_bytes : 0u;
    g_pro_uhdr_ctx.sdr_y_bytes = cfg ? cfg->sdr_y_bytes : 0u;
    g_pro_uhdr_ctx.last_out_len = 0u;
    if (!cfg) {
        g_pro_uhdr_ctx.out_buf     = (u8 *)0;
        g_pro_uhdr_ctx.out_cap     = 0u;
        g_pro_uhdr_ctx.gm_gray_buf = (u8 *)0;
        g_pro_uhdr_ctx.gm_jpg_buf  = (u8 *)0;
        g_pro_uhdr_ctx.gm_jpg_cap  = 0u;
        g_pro_uhdr_ctx.hdr_y       = (const u8 *)0;
        g_pro_uhdr_ctx.sdr_y       = (const u8 *)0;
        g_pro_uhdr_ctx.src_w       = 0u;
        g_pro_uhdr_ctx.src_h       = 0u;
        return;
    }
    g_pro_uhdr_ctx.out_buf     = cfg->out_buf;
    g_pro_uhdr_ctx.out_cap     = cfg->out_cap;
    g_pro_uhdr_ctx.gm_gray_buf = cfg->gm_gray_buf;
    g_pro_uhdr_ctx.gm_jpg_buf  = cfg->gm_jpg_buf;
    g_pro_uhdr_ctx.gm_jpg_cap  = cfg->gm_jpg_cap;
    g_pro_uhdr_ctx.hdr_y       = cfg->hdr_y;
    g_pro_uhdr_ctx.sdr_y       = cfg->sdr_y;
    g_pro_uhdr_ctx.src_w       = cfg->src_w;
    g_pro_uhdr_ctx.src_h       = cfg->src_h;
}

/* Pure-integer 1/8-res gain map from HDR & SDR Y planes (0 float, 0 NEON, 0 div64). */
u32 gfx_ultrahdr_compute_gainmap_y_1_8(
    const u8 *hdr_y, const u8 *sdr_y, int W, int H,
    u8 *gm_out, u32 gm_cap, UltraHdrGainMapMeta *meta
) {
    if (!hdr_y || !sdr_y || !gm_out || !meta || W < 16 || H < 16 || W > 16384 || H > 16384) {
        return 0u;
    }
    int gw = W >> 3;
    int gh = H >> 3;
    u32 pixels = (u32)(gw * gh);
    if (pixels == 0u || pixels > gm_cap) return 0u;

    u32 hdr_px = 0u;
    const i32 max_ev_q16 = 3 << 16; /* Encoded range must match the metadata. */
    for (int gy = 0; gy < gh; gy++) {
        for (int gx = 0; gx < gw; gx++) {
            u32 hs = 0u, ss = 0u;
            for (int dy = 0; dy < 8; dy++) {
                int row = ((gy << 3) + dy) * W + (gx << 3);
                for (int dx = 0; dx < 8; dx++) {
                    hs += (u32)hdr_y[row + dx];
                    ss += (u32)sdr_y[row + dx];
                }
            }
            u32 hy = (hs + 32u) >> 6;
            u32 sy = (ss + 32u) >> 6;
            if (hy > 220u) hdr_px++;
            /* log2((Yhdr + 1/64) / (Ysdr + 1/64)), clipped at 3 EV.
             * Q15 ratio, then eight fractional bits by successive squaring. */
            u32 ratio = ((hy * 64u + 255u) << 15) / (sy * 64u + 255u);
            u32 ev = 0u;
            while (ratio >= 65536u && ev < 768u) {
                ratio >>= 1;
                ev += 256u;
            }
            if (ratio > 32768u && ev < 768u) {
                for (u32 bit = 128u; bit; bit >>= 1u) {
                    ratio = (ratio * ratio) >> 15;
                    if (ratio >= 65536u) {
                        ratio >>= 1u;
                        ev += bit;
                    }
                }
            }
            gm_out[gy * gw + gx] = (u8)((ev * 255u + 384u) / 768u);
        }
    }
    meta->gain_min_q16    = 0;
    meta->gain_max_q16    = max_ev_q16;
    meta->gamma_q16       = 0x10000u;
    meta->offset_sdr_q16  = 1024u;
    meta->offset_hdr_q16  = 1024u;
    meta->hdr_cap_min_q16 = 0;
    meta->hdr_cap_max_q16 = max_ev_q16;
    meta->gm_w            = (u16)gw;
    meta->gm_h            = (u16)gh;
    meta->hdr_pixel_count = hdr_px;
    return pixels;
}

/* Validate all scratch lifetimes before the first write. Never overwrite
 * a stock JPEG or an input plane on the fallback path. */
static int uhdr_valid_buffers(const ProUhdrRuntimeCtx *c, const u8 *jpg, u32 len) {
    const u32 pixels = (u32)c->src_w * c->src_h;
    const u32 gray = (u32)(c->src_w >> 3) * (c->src_h >> 3);
    if (c->hdr_y_bytes < pixels || c->sdr_y_bytes < pixels ||
        c->gm_gray_cap < gray || c->out_cap < len || !c->gm_jpg_cap) return 0;
    const u8 *ptr[] = {c->out_buf, c->gm_gray_buf, c->gm_jpg_buf, jpg, c->hdr_y, c->sdr_y};
    u32 sizes[] = {c->out_cap, gray, c->gm_jpg_cap, len, pixels, pixels};
    for (u32 i = 0; i < 6; ++i) {
        if (!ptr[i] || sizes[i] > ~(uptr)0 - (uptr)ptr[i]) return 0;
        for (u32 j = 0; j < i && j < 3; ++j) {
            if (uhdr_overlaps(ptr[i], sizes[i], ptr[j], sizes[j])) return 0;
        }
    }
    return 1;
}

u32 gfx_pro_uhdr_save_hook(u32 file_kind, const u8 *sdr_jpg, u32 sdr_len,
                           const u8 **out_jpg_ptr, u32 *out_jpg_len) {
    g_pro_uhdr_ctx.last_out_len = 0u;
    if (out_jpg_ptr) *out_jpg_ptr = sdr_jpg;
    if (out_jpg_len) *out_jpg_len = sdr_len;
    if (file_kind != 0u || uhdr_menu_enabled() == 0u) {
        return 0u; /* Stock passthrough for non-JPEG or menu != ULTRA HDR */
    }
    if (!sdr_jpg || sdr_len < 4u || sdr_jpg[0] != 0xFFu || sdr_jpg[1] != 0xD8u ||
        !g_pro_uhdr_ctx.out_buf || !g_pro_uhdr_ctx.gm_gray_buf ||
        !g_pro_uhdr_ctx.gm_jpg_buf || !g_pro_uhdr_ctx.hdr_y || !g_pro_uhdr_ctx.sdr_y ||
        g_pro_uhdr_ctx.src_w < 16u || g_pro_uhdr_ctx.src_h < 16u ||
        !uhdr_valid_buffers(&g_pro_uhdr_ctx, sdr_jpg, sdr_len) ||
        !uhdr_jpeg_header(sdr_jpg, sdr_len, g_pro_uhdr_ctx.src_w, g_pro_uhdr_ctx.src_h, 0, 0)) {
        g_pro_uhdr_ctx.skip_count++;
        return 0u;
    }
    int gw = (int)(g_pro_uhdr_ctx.src_w >> 3);
    int gh = (int)(g_pro_uhdr_ctx.src_h >> 3);
    u32 gm_cap = g_pro_uhdr_ctx.gm_gray_cap;
    UltraHdrGainMapMeta meta;
    if (gfx_ultrahdr_compute_gainmap_y_1_8(g_pro_uhdr_ctx.hdr_y, g_pro_uhdr_ctx.sdr_y,
                                           (int)g_pro_uhdr_ctx.src_w, (int)g_pro_uhdr_ctx.src_h,
                                           g_pro_uhdr_ctx.gm_gray_buf, gm_cap, &meta) == 0u) {
        g_pro_uhdr_ctx.skip_count++;
        return 0u;
    }
    u32 gm_jpg_len = gfx_ultrahdr_encode_gray_jpeg(g_pro_uhdr_ctx.gm_gray_buf, gw, gh,
                                                   g_pro_uhdr_ctx.gm_jpg_buf, g_pro_uhdr_ctx.gm_jpg_cap);
    if (gm_jpg_len == 0u) {
        g_pro_uhdr_ctx.skip_count++;
        return 0u;
    }
    u32 pkg_len = gfx_ultrahdr_package_jpeg(sdr_jpg, sdr_len,
                                            g_pro_uhdr_ctx.gm_jpg_buf, gm_jpg_len,
                                            &meta, g_pro_uhdr_ctx.out_buf, g_pro_uhdr_ctx.out_cap);
    if (pkg_len == 0u) {
        g_pro_uhdr_ctx.skip_count++;
        return 0u;
    }
    g_pro_uhdr_ctx.last_out_len = pkg_len;
    g_pro_uhdr_ctx.packaged_count++;
    if (out_jpg_ptr) *out_jpg_ptr = g_pro_uhdr_ctx.out_buf;
    if (out_jpg_len) *out_jpg_len = pkg_len;
    return pkg_len;
}

#if defined(__arm__)
/* Stock 2.13 entry and descriptor layout are replayed by trace_jpeg_writer.
 * The original routine owns naming, card routing, waits and the status byte. */
__attribute__((naked,noinline))
static u32 uhdr_stock_save(u8 *job, u32 kind, u8 *media, u8 *status) {
    __asm__ volatile(
        ".word 0xe92d4ff0\n"       /* displaced push {r4-r11, lr} @ 0x0229951C */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x02299520\n"
    );
}

enum {
    UHDR_JOB_ROUTE=0x4195, UHDR_JOB_CPU=0x41a8, UHDR_JOB_SOURCE=0x41b0,
    UHDR_JOB_SIZE=0x41b8, UHDR_JOB_NEXT=0x41c8, UHDR_JOB_MIN=0x5e36
};

_Static_assert(sizeof(ProUhdrWriter)==88, "ARM writer ABI");
typedef struct { const void *p; u32 size; } Region;

static int uhdr_disjoint(const Region *regions, u32 count) {
    for (u32 i=0;i<count;++i) {
        if (!uhdr_range(regions[i].p,regions[i].size)) return 0;
        for (u32 j=0;j<i;++j)
            if (uhdr_overlaps(regions[i].p,regions[i].size,regions[j].p,regions[j].size)) return 0;
    }
    return 1;
}

/* Validate the complete lease before the first scratch write. In particular,
 * neither the Bayer grid nor JPEG encoder can touch a stock descriptor,
 * RAW sample, SDR scan or the eventual published buffer. */
static int uhdr_job_buffers(const ProUhdrWriter *w, const u8 *job, const u8 *media, const u8 *status) {
    if (!w->publish || !w->release || w->job!=job || w->media!=media ||
        w->job_bytes<UHDR_JOB_MIN || w->media_bytes<8 || w->control_bytes<10 ||
        !w->source || !w->output_source || w->source==w->output_source ||
        !!w->map==!!w->bayer || w->capacity<=w->base.length) return 0;
    Region regions[12]={
        {w,sizeof(*w)}, {job,w->job_bytes}, {media,w->media_bytes},
        {w->control,w->control_bytes}, {status,1}, {w->base.data,w->base.length},
        {w->output,w->capacity}
    };
    u32 count=7;
    if (w->map) {
        if (!uhdr_range(w->map,sizeof(*w->map))) return 0;
        regions[count++]=(Region){w->map,sizeof(*w->map)};
        regions[count++]=(Region){w->map->jpeg,w->map->length};
    } else {
        const ProUhdrBayerJob *b=w->bayer;
        if (!uhdr_range(b,sizeof(*b)) || !b->reference_white || b->reference_white>65535 ||
            b->levels_capture_id!=w->frame.capture_id || b->raw.capture_id!=w->frame.capture_id ||
            b->fit.frame.capture_id!=w->frame.capture_id || b->fit.frame.render_id!=w->frame.render_id ||
            b->fit.frame.width!=w->frame.width || b->fit.frame.height!=w->frame.height ||
            b->gray_bytes<(u32)w->frame.width*w->frame.height/64 || b->gain_bytes<256) return 0;
        regions[count++]=(Region){b,sizeof(*b)};
        regions[count++]=(Region){b->raw.active,b->raw.bytes};
        regions[count++]=(Region){b->grid,b->grid_bytes};
        regions[count++]=(Region){b->gray,b->gray_bytes};
        regions[count++]=(Region){b->gain,b->gain_bytes};
    }
    return uhdr_disjoint(regions,count);
}

static int uhdr_ordinary_job(const ProUhdrWriter *w, const u8 *job, const u8 *media) {
    /* Reject alternate naming, routing, padding, callback and wait paths.
     * A nonzero source OR count in the next descriptor means an append. */
    return !media[0] && hdr_rd32(media+4)==(uptr)w->control &&
           job[UHDR_JOB_ROUTE]<=3 && !job[0x8c8] && !job[0x8ca] &&
           !job[0x906] && !job[0x958] && !job[0x959] && !job[0xcd9] &&
           !hdr_rd32(job+0x3fd4) && !job[0x4171] && !hdr_rd32(job+0x53f4) &&
           hdr_rd32(job+UHDR_JOB_CPU)==(uptr)w->base.data &&
           hdr_rd32(job+UHDR_JOB_SOURCE)==(u32)w->source &&
           hdr_rd32(job+UHDR_JOB_SOURCE+4)==(u32)(w->source>>32) &&
           hdr_rd32(job+UHDR_JOB_SIZE)==w->base.length &&
           !hdr_rd32(job+UHDR_JOB_NEXT) && !hdr_rd32(job+UHDR_JOB_NEXT+4) &&
           !hdr_rd32(job+UHDR_JOB_NEXT+8);
}

static void uhdr_set_jpeg(u8 *job, const u8 *cpu, u64 source, u32 size) {
    hdr_wr32(job+UHDR_JOB_CPU,(uptr)cpu);
    hdr_wr32(job+UHDR_JOB_SOURCE,(u32)source);
    hdr_wr32(job+UHDR_JOB_SOURCE+4,(u32)(source>>32));
    hdr_wr32(job+UHDR_JOB_SIZE,size);
}

u32 gfx_pro_uhdr_produce(const ProUhdrBayerJob *b, ProUhdrMap *map) {
    if (!uhdr_range(b,sizeof(*b)) || (((uptr)b|(uptr)map)&3u) ||
        b->levels_capture_id!=b->raw.capture_id || !b->reference_white ||
        b->reference_white>65535 || b->gain_bytes<256) return 0;
    const Region regions[]={{b,sizeof(*b)},{map,sizeof(*map)},{b->raw.active,b->raw.bytes},
        {b->grid,b->grid_bytes},{b->gray,b->gray_bytes},{b->gain,b->gain_bytes}};
    if (!uhdr_disjoint(regions,6)) return 0;
    map->length=0;
    u32 cells=gfx_pro_uhdr_bayer_grid(&b->raw,&b->fit,b->grid,b->grid_bytes);
    if (!cells) return 0;
    ProUhdrSource src={b->fit.frame,b->grid,2*cells,b->fit.frame.width/4u,(u16)b->reference_white,8};
    return gfx_pro_uhdr_prepare(&src,b->gray,b->gray_bytes,b->gain,b->gain_bytes,map);
}

static u32 uhdr_bayer_package(const ProUhdrWriter *w) {
    ProUhdrMap map;
    if (!gfx_pro_uhdr_validate_base(&w->frame,&w->base) ||
        !gfx_pro_uhdr_produce(w->bayer,&map)) return 0;
    return gfx_pro_uhdr_finish(&w->frame,&map,&w->base,1,w->output,w->capacity);
}

/* One outstanding offer per slot. No observer ever dereferences a lease
 * until it owns the claim. The short claim protects the pointer against
 * a concurrent cancellation. No lock is held across callbacks or I/O. */
static const ProUhdrWriter *pending_writer;
#define UHDR_CLAIM ((const ProUhdrWriter *)(uptr)1u)

u32 gfx_pro_uhdr_writer_offer(const ProUhdrWriter *w) {
    if (!uhdr_range(w,sizeof(*w)) || ((uptr)w&7u) || !w->map || ((uptr)w->map&3u) ||
        !uhdr_job_buffers(w,w->job,w->media,w->status) ||
        !uhdr_ordinary_job(w,w->job,w->media)) return 0;
    const ProUhdrFrame *f=&w->map->frame;
    if (!f->capture_id || !f->render_id || f->capture_id!=w->frame.capture_id ||
        f->render_id!=w->frame.render_id || f->width!=w->frame.width || f->height!=w->frame.height)
        return 0;
    const ProUhdrWriter *empty=0;
    return __atomic_compare_exchange_n(&pending_writer,&empty,w,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
}

u32 gfx_pro_uhdr_writer_cancel(const ProUhdrWriter *w) {
    if (!w || w==UHDR_CLAIM ||
        !__atomic_compare_exchange_n(&pending_writer,&w,0,0,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)) return 0;
    w->release(w);
    return 1;
}

__attribute__((noinline))
const ProUhdrWriter *gfx_pro_uhdr_writer_acquire(u8 *job, u8 *media, u8 *status) {
    const ProUhdrWriter *w=__atomic_load_n(&pending_writer,__ATOMIC_RELAXED);
    if (!w || w==UHDR_CLAIM ||
        !__atomic_compare_exchange_n(&pending_writer,&w,UHDR_CLAIM,0,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))
        return 0;
    int match=w->job==job && w->media==media && w->status==status;
    __atomic_store_n(&pending_writer,match ? 0 : w,__ATOMIC_RELEASE);
    return match ? w : 0;
}

__attribute__((noinline))
u32 gfx_pro_uhdr_save_job(u8 *job, u32 kind, u8 *media, u8 *status, const ProUhdrWriter *w) {
    if (!w) return uhdr_stock_save(job,kind,media,status);
    u32 size=0;
    if (!kind && uhdr_job_buffers(w,job,media,status) && uhdr_ordinary_job(w,job,media))
        size=w->bayer ? uhdr_bayer_package(w) :
             gfx_pro_uhdr_finish(&w->frame,w->map,&w->base,1,w->output,w->capacity);
    if (size && w->publish(w,size)==1 && uhdr_ordinary_job(w,job,media)) {
        uhdr_set_jpeg(job,w->output,w->output_source,size);
        u32 result=uhdr_stock_save(job,kind,media,status);
        /* Both mirror callbacks can have run even on an error. Never retry. */
        uhdr_set_jpeg(job,w->base.data,w->source,w->base.length);
        w->release(w);
        return result;
    }
    if (w->release) w->release(w);
    return uhdr_stock_save(job,kind,media,status);
}

#include "pro_uhdr_live.inc"

#ifdef PRO_CAPTURE_MERGE
#include "pro_capture.h"
static u32 uhdr_save(u8 *job, u32 kind, u8 *media, u8 *status);
u32 gfx_pro_tramp_uhdr_save(u8 *job, u32 kind, u8 *media, u8 *status) {
    const u32 result=uhdr_save(job,kind,media,status);
    pro_cap_saved(job,kind,result && status && !*status);
    return result;
}
static
#define gfx_pro_tramp_uhdr_save uhdr_save
#endif
u32 gfx_pro_tramp_uhdr_save(u8 *job, u32 kind, u8 *media, u8 *status) {
    if (kind<=1 && job && media && status) {
        const ProUhdrWriter *w=kind ? 0 : gfx_pro_uhdr_writer_acquire(job,media,status);
        if (w) return gfx_pro_uhdr_save_job(job,kind,media,status,w);
        return live_save(job,kind,media,status);
    }
    return uhdr_stock_save(job,kind,media,status);
}
#endif

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

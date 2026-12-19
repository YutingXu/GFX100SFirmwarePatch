/*
 * GFX100S Pro v9 — ISO 21496-1 Ultra HDR Gain Map JPEG & 10-bit Rec.2100 HLG HEIF (.HIF)
 *
 * Strictly ARMv7 Cortex-A7 VFPv4-D16 + Core Integer SIMD ONLY (ZERO NEON 0xF2/F3/F4, ZERO D16..D31):
 *   - Protected by `#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))))`
 *     so even `-mfpu=neon` builds can NEVER emit NEON encodings or touch D16..D31.
 *   - `gfx_neon_ultrahdr_gainmap_compute`: const `.rodata` `k_srgb_eotf_q14[256]` (0 B .bss,
 *     thread-safe), ARMv7 `uxtah` 4x4 sum-before-matrix, VFPv4-D16 `fast_log2f`, and 4-wide
 *     packed u32 Pass-2 halo-guard smooth + quantize.
 *   - `gfx_neon_linear16_to_hlg10_p010`: 100% pure-integer zero-stack-spill 2x2 BT.2087 Q14 +
 *     1.66 KB L1D HLG LUT + ARMv7 `usat #10` packed P010 Y/UV output.
 *   - `gfx_ultrahdr_package_jpeg` & `gfx_heif_write_hlg_hif`: <128 B stack, EXIF-safe insertion,
 *     aligned `ldmia`/`stmia` bulk copy.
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
    u32 whole = mag >> 16;
    u32 frac  = ((mag & 0xFFFFu) * 10000u + 32768u) >> 16;
    if (frac >= 10000u) { whole++; frac -= 10000u; }
    pos = append_u32_dec(dst, pos, cap, whole);
    if (pos > cap || 5u > cap - pos) return cap + 1u;
    char fbuf[5];
    fbuf[0] = '.';
    fbuf[4] = (char)('0' + (frac % 10u)); frac /= 10u;
    fbuf[3] = (char)('0' + (frac % 10u)); frac /= 10u;
    fbuf[2] = (char)('0' + (frac % 10u)); frac /= 10u;
    fbuf[1] = (char)('0' + (frac % 10u));
    return append_bytes(dst, pos, cap, fbuf, 5u);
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
        put_be32(seg + p, 0u); p += 4u;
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
    pos = append_str(dst, pos, cap, "\" hdrgm:Gamma=\"1.0\" "
        "hdrgm:OffsetSDR=\"0.015625\" hdrgm:OffsetHDR=\"0.015625\" "
        "hdrgm:HDRCapacityMin=\"0.0\" hdrgm:HDRCapacityMax=\"");
    pos = append_q16_dec(dst, pos, cap, meta->hdr_cap_max_q16);
    pos = append_str(dst, pos, cap,
        "\" hdrgm:BaseRenditionIsHDR=\"False\"/>"
        "</rdf:RDF></x:xmpmeta>");
    if (pos > cap) return cap + 1u;
    if (dst) put_be16(dst + start + 2u, (u16)(pos - start - 2u));
    return pos;
}

static __attribute__((noinline)) u32 emit_pri_xmp(u8 *dst, u32 pos, u32 cap, u32 full_gm_len) {
    u32 start = pos;
    if (pos > cap || 4u > cap - pos) return cap + 1u;
    if (dst) { dst[pos] = 0xFFu; dst[pos + 1] = 0xE1u; }
    pos += 4u;
    pos = append_bytes(dst, pos, cap, "http://ns.adobe.com/xap/1.0/\0", 29u);
    pos = append_str(dst, pos, cap,
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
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
    pos = append_str(dst, pos, cap,
        "\"/></rdf:li></rdf:Seq></Container:Directory>"
        "</rdf:Description></rdf:RDF></x:xmpmeta>");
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

u32 gfx_ultrahdr_package_jpeg(
    const u8 *primary_jpg, u32 primary_len,
    const u8 *gainmap_jpg, u32 gainmap_len,
    const UltraHdrGainMapMeta *meta,
    u8 *out_buf, u32 out_cap
) {
    if (!primary_jpg || !gainmap_jpg || !meta || !out_buf) return 0u;
    if (primary_len < 4u || primary_jpg[0] != 0xFFu || primary_jpg[1] != 0xD8u) return 0u;
    if (gainmap_len < 4u || gainmap_jpg[0] != 0xFFu || gainmap_jpg[1] != 0xD8u) return 0u;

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
    u32 insert_off = find_exif_safe_insert_offset(primary_jpg, primary_len);
    unsigned long long mpf_tiff_64 = (unsigned long long)insert_off + (unsigned long long)pxp + (unsigned long long)pip + 8ULL;
    unsigned long long full_pri_64 = (unsigned long long)primary_len + (unsigned long long)pxp + (unsigned long long)pip + (unsigned long long)mpf_seg_len;
    if (full_pri_64 > 0x7FFFFFFFULL || mpf_tiff_64 > full_pri_64) return 0u;
    if (full_pri_64 + full_gm_64 > (unsigned long long)out_cap) return 0u;
    u32 mpf_tiff_offset = (u32)mpf_tiff_64;
    u32 full_pri_len    = (u32)full_pri_64;
    u32 gm_offset_rel   = full_pri_len - mpf_tiff_offset;

    u32 p = 0u;
    p = append_bytes(out_buf, p, out_cap, primary_jpg, insert_off);
    p = emit_pri_xmp(out_buf, p, out_cap, full_gm_len);
    p = emit_iso21496_app2(out_buf, p, out_cap, meta, 1);
    p = emit_mpf_app2(out_buf, p, out_cap, full_pri_len, full_gm_len, gm_offset_rel);
    p = append_bytes(out_buf, p, out_cap, primary_jpg + insert_off, primary_len - insert_off);
    p = append_bytes(out_buf, p, out_cap, gainmap_jpg, 2u);
    p = emit_gm_xmp(out_buf, p, out_cap, meta);
    p = emit_iso21496_app2(out_buf, p, out_cap, meta, 0);
    p = append_bytes(out_buf, p, out_cap, gainmap_jpg + 2u, gainmap_len - 2u);
    if (p > out_cap) return 0u;
    return p;
}

/* ============================================================================
 * 3. 10-bit Rec.2100 HLG OETF (ARIB STD-B67) -> P010 & ISO/IEC 23008-12 .HIF
 * ============================================================================ */

/*
 * Single flat 1.66 KB L1D-resident 3-tier ZERO-interpolation ARIB STD-B67 HLG LUT in Q12 (0..4095):
 *   - e < 256:  k_hlg_lut_q12[e]                 (step 1, exact 0.00 LSB)
 *   - e < 1024: k_hlg_lut_q12[192 + (e >> 2)]    (step 4, midpoint-sampled)
 *   - e < 4096: k_hlg_lut_q12[320 + (e >> 3)]    (step 8, midpoint-sampled)
 * ZERO float, ZERO vdiv.f32, ZERO multiplies, branchless ARM conditional ops!
 */
static const u16 k_hlg_lut_q12[832] = {
       0u,  111u,  157u,  192u,  222u,  248u,  271u,  293u,  313u,  333u,  350u,  368u,  384u,  400u,  415u,  429u,
     443u,  457u,  470u,  483u,  496u,  508u,  520u,  532u,  543u,  554u,  565u,  576u,  586u,  597u,  607u,  617u,
     627u,  637u,  646u,  656u,  665u,  674u,  683u,  692u,  701u,  710u,  718u,  727u,  735u,  744u,  752u,  760u,
     768u,  776u,  784u,  792u,  799u,  807u,  814u,  822u,  829u,  837u,  844u,  851u,  859u,  866u,  873u,  880u,
     887u,  894u,  900u,  907u,  914u,  921u,  927u,  934u,  940u,  947u,  953u,  960u,  966u,  973u,  979u,  985u,
     991u,  998u, 1004u, 1010u, 1016u, 1022u, 1028u, 1034u, 1040u, 1046u, 1051u, 1057u, 1063u, 1069u, 1075u, 1080u,
    1086u, 1092u, 1097u, 1103u, 1108u, 1114u, 1119u, 1125u, 1130u, 1136u, 1141u, 1147u, 1152u, 1157u, 1162u, 1168u,
    1173u, 1178u, 1183u, 1189u, 1194u, 1199u, 1204u, 1209u, 1214u, 1219u, 1224u, 1229u, 1234u, 1239u, 1244u, 1249u,
    1254u, 1259u, 1264u, 1269u, 1273u, 1278u, 1283u, 1288u, 1293u, 1297u, 1302u, 1307u, 1311u, 1316u, 1321u, 1325u,
    1330u, 1335u, 1339u, 1344u, 1348u, 1353u, 1357u, 1362u, 1366u, 1371u, 1375u, 1380u, 1384u, 1389u, 1393u, 1398u,
    1402u, 1406u, 1411u, 1415u, 1419u, 1424u, 1428u, 1432u, 1437u, 1441u, 1445u, 1449u, 1454u, 1458u, 1462u, 1466u,
    1470u, 1475u, 1479u, 1483u, 1487u, 1491u, 1495u, 1499u, 1503u, 1508u, 1512u, 1516u, 1520u, 1524u, 1528u, 1532u,
    1536u, 1540u, 1544u, 1548u, 1552u, 1556u, 1560u, 1564u, 1567u, 1571u, 1575u, 1579u, 1583u, 1587u, 1591u, 1595u,
    1599u, 1602u, 1606u, 1610u, 1614u, 1618u, 1621u, 1625u, 1629u, 1633u, 1636u, 1640u, 1644u, 1648u, 1651u, 1655u,
    1659u, 1663u, 1666u, 1670u, 1674u, 1677u, 1681u, 1685u, 1688u, 1692u, 1695u, 1699u, 1703u, 1706u, 1710u, 1714u,
    1717u, 1721u, 1724u, 1728u, 1731u, 1735u, 1738u, 1742u, 1745u, 1749u, 1752u, 1756u, 1759u, 1763u, 1766u, 1770u,
    1779u, 1792u, 1806u, 1820u, 1833u, 1846u, 1860u, 1873u, 1886u, 1899u, 1912u, 1925u, 1937u, 1950u, 1962u, 1975u,
    1987u, 2000u, 2012u, 2024u, 2036u, 2048u, 2060u, 2072u, 2083u, 2095u, 2106u, 2117u, 2128u, 2138u, 2149u, 2159u,
    2169u, 2180u, 2190u, 2199u, 2209u, 2219u, 2228u, 2237u, 2247u, 2256u, 2265u, 2273u, 2282u, 2291u, 2299u, 2308u,
    2316u, 2325u, 2333u, 2341u, 2349u, 2357u, 2365u, 2372u, 2380u, 2388u, 2395u, 2402u, 2410u, 2417u, 2424u, 2431u,
    2439u, 2446u, 2452u, 2459u, 2466u, 2473u, 2480u, 2486u, 2493u, 2499u, 2506u, 2512u, 2518u, 2525u, 2531u, 2537u,
    2543u, 2549u, 2555u, 2561u, 2567u, 2573u, 2579u, 2585u, 2590u, 2596u, 2602u, 2607u, 2613u, 2618u, 2624u, 2629u,
    2635u, 2640u, 2646u, 2651u, 2656u, 2661u, 2666u, 2672u, 2677u, 2682u, 2687u, 2692u, 2697u, 2702u, 2707u, 2711u,
    2716u, 2721u, 2726u, 2731u, 2735u, 2740u, 2745u, 2749u, 2754u, 2758u, 2763u, 2767u, 2772u, 2776u, 2781u, 2785u,
    2789u, 2794u, 2798u, 2802u, 2807u, 2811u, 2815u, 2819u, 2824u, 2828u, 2832u, 2836u, 2840u, 2844u, 2848u, 2852u,
    2856u, 2860u, 2864u, 2868u, 2872u, 2876u, 2880u, 2883u, 2887u, 2891u, 2895u, 2899u, 2902u, 2906u, 2910u, 2913u,
    2917u, 2921u, 2924u, 2928u, 2932u, 2935u, 2939u, 2942u, 2946u, 2949u, 2953u, 2956u, 2960u, 2963u, 2967u, 2970u,
    2973u, 2977u, 2980u, 2984u, 2987u, 2990u, 2993u, 2997u, 3000u, 3003u, 3007u, 3010u, 3013u, 3016u, 3019u, 3023u,
    3027u, 3034u, 3040u, 3046u, 3052u, 3058u, 3064u, 3070u, 3076u, 3082u, 3088u, 3094u, 3099u, 3105u, 3111u, 3116u,
    3122u, 3127u, 3133u, 3138u, 3144u, 3149u, 3154u, 3159u, 3165u, 3170u, 3175u, 3180u, 3185u, 3190u, 3195u, 3200u,
    3205u, 3210u, 3215u, 3220u, 3225u, 3230u, 3234u, 3239u, 3244u, 3248u, 3253u, 3258u, 3262u, 3267u, 3271u, 3276u,
    3280u, 3285u, 3289u, 3294u, 3298u, 3302u, 3307u, 3311u, 3315u, 3319u, 3324u, 3328u, 3332u, 3336u, 3340u, 3344u,
    3348u, 3352u, 3356u, 3360u, 3364u, 3368u, 3372u, 3376u, 3380u, 3384u, 3388u, 3392u, 3396u, 3399u, 3403u, 3407u,
    3411u, 3414u, 3418u, 3422u, 3425u, 3429u, 3433u, 3436u, 3440u, 3444u, 3447u, 3451u, 3454u, 3458u, 3461u, 3465u,
    3468u, 3472u, 3475u, 3478u, 3482u, 3485u, 3488u, 3492u, 3495u, 3498u, 3502u, 3505u, 3508u, 3512u, 3515u, 3518u,
    3521u, 3524u, 3528u, 3531u, 3534u, 3537u, 3540u, 3543u, 3546u, 3550u, 3553u, 3556u, 3559u, 3562u, 3565u, 3568u,
    3571u, 3574u, 3577u, 3580u, 3583u, 3586u, 3589u, 3592u, 3594u, 3597u, 3600u, 3603u, 3606u, 3609u, 3612u, 3615u,
    3617u, 3620u, 3623u, 3626u, 3629u, 3631u, 3634u, 3637u, 3640u, 3642u, 3645u, 3648u, 3650u, 3653u, 3656u, 3658u,
    3661u, 3664u, 3666u, 3669u, 3672u, 3674u, 3677u, 3679u, 3682u, 3684u, 3687u, 3690u, 3692u, 3695u, 3697u, 3700u,
    3702u, 3705u, 3707u, 3710u, 3712u, 3715u, 3717u, 3720u, 3722u, 3724u, 3727u, 3729u, 3732u, 3734u, 3737u, 3739u,
    3741u, 3744u, 3746u, 3748u, 3751u, 3753u, 3755u, 3758u, 3760u, 3762u, 3765u, 3767u, 3769u, 3772u, 3774u, 3776u,
    3778u, 3781u, 3783u, 3785u, 3787u, 3790u, 3792u, 3794u, 3796u, 3798u, 3801u, 3803u, 3805u, 3807u, 3809u, 3811u,
    3814u, 3816u, 3818u, 3820u, 3822u, 3824u, 3826u, 3829u, 3831u, 3833u, 3835u, 3837u, 3839u, 3841u, 3843u, 3845u,
    3847u, 3849u, 3851u, 3853u, 3855u, 3857u, 3859u, 3861u, 3864u, 3866u, 3868u, 3870u, 3872u, 3873u, 3875u, 3877u,
    3879u, 3881u, 3883u, 3885u, 3887u, 3889u, 3891u, 3893u, 3895u, 3897u, 3899u, 3901u, 3903u, 3905u, 3906u, 3908u,
    3910u, 3912u, 3914u, 3916u, 3918u, 3920u, 3921u, 3923u, 3925u, 3927u, 3929u, 3931u, 3933u, 3934u, 3936u, 3938u,
    3940u, 3942u, 3943u, 3945u, 3947u, 3949u, 3951u, 3952u, 3954u, 3956u, 3958u, 3959u, 3961u, 3963u, 3965u, 3966u,
    3968u, 3970u, 3972u, 3973u, 3975u, 3977u, 3979u, 3980u, 3982u, 3984u, 3985u, 3987u, 3989u, 3991u, 3992u, 3994u,
    3996u, 3997u, 3999u, 4001u, 4002u, 4004u, 4006u, 4007u, 4009u, 4011u, 4012u, 4014u, 4015u, 4017u, 4019u, 4020u,
    4022u, 4024u, 4025u, 4027u, 4028u, 4030u, 4032u, 4033u, 4035u, 4036u, 4038u, 4040u, 4041u, 4043u, 4044u, 4046u,
    4047u, 4049u, 4051u, 4052u, 4054u, 4055u, 4057u, 4058u, 4060u, 4061u, 4063u, 4064u, 4066u, 4067u, 4069u, 4071u,
    4072u, 4074u, 4075u, 4077u, 4078u, 4080u, 4081u, 4083u, 4084u, 4086u, 4087u, 4088u, 4090u, 4091u, 4093u, 4094u
};

static inline __attribute__((always_inline)) u32 hlg_lut_q12(u32 e12) {
    if (e12 > 4095u) e12 = 4095u;
    u32 idx = (e12 < 256u) ? e12 : ((e12 < 1024u) ? (192u + (e12 >> 2)) : (320u + (e12 >> 3)));
    return (u32)k_hlg_lut_q12[idx];
}

static inline __attribute__((always_inline)) u32 hlg_px_pair_row(
    const u16 *rp, u32 scale_u32, int sc_shift, u32 sc_rnd,
    u32 *ra_acc, u32 *ga_acc, u32 *ba_acc
) {
    u32 w0 = hdr_rd32(rp + 0);  /* {G0, R0} */
    u32 w1 = hdr_rd32(rp + 2);  /* {R1, B0} */
    u32 w2 = hdr_rd32(rp + 4);  /* {B1, G1} */

    u32 r0 = w0 & 0xFFFFu, g0 = w0 >> 16, b0 = w1 & 0xFFFFu;
    u32 r20 = (10279u * r0 +  5395u * g0 +   710u * b0 + 8192u) >> 14;
    u32 g20 = ( 1132u * r0 + 15066u * g0 +   186u * b0 + 8192u) >> 14;
    u32 b20 = (  269u * r0 +  1442u * g0 + 14673u * b0 + 8192u) >> 14;
    u32 hr0 = hlg_lut_q12((r20 * scale_u32 + sc_rnd) >> sc_shift);
    u32 hg0 = hlg_lut_q12((g20 * scale_u32 + sc_rnd) >> sc_shift);
    u32 hb0 = hlg_lut_q12((b20 * scale_u32 + sc_rnd) >> sc_shift);
    u32 y0  = hdr_usat10((i32)((1076u * hr0 + 2777u * hg0 + 243u * hb0 + 8192u) >> 14));

    u32 r1 = w1 >> 16, g1 = w2 & 0xFFFFu, b1 = w2 >> 16;
    u32 r21 = (10279u * r1 +  5395u * g1 +   710u * b1 + 8192u) >> 14;
    u32 g21 = ( 1132u * r1 + 15066u * g1 +   186u * b1 + 8192u) >> 14;
    u32 b21 = (  269u * r1 +  1442u * g1 + 14673u * b1 + 8192u) >> 14;
    u32 hr1 = hlg_lut_q12((r21 * scale_u32 + sc_rnd) >> sc_shift);
    u32 hg1 = hlg_lut_q12((g21 * scale_u32 + sc_rnd) >> sc_shift);
    u32 hb1 = hlg_lut_q12((b21 * scale_u32 + sc_rnd) >> sc_shift);
    u32 y1  = hdr_usat10((i32)((1076u * hr1 + 2777u * hg1 + 243u * hb1 + 8192u) >> 14));

    *ra_acc += hr0 + hr1;
    *ga_acc += hg0 + hg1;
    *ba_acc += hb0 + hb1;
    return (y0 << 6) | (y1 << 22);
}

/*
 * Pure-integer ARMv7 BT.2087 sRGB->BT.2020 matrix + 1.66 KB L1D HLG LUT + integer BT.2020 YCbCr!
 * ZERO float, ZERO NEON, ZERO stack spills!
 */
u32 gfx_neon_linear16_to_hlg10_p010(
    const u16 *hdr_rgb16,
    int W,
    int H,
    u16 peak_lin,
    u16 *y_p010,
    u16 *uv_p010
) {
    if (!hdr_rgb16 || !y_p010 || !uv_p010 || W < 2 || H < 2 || W > 16384 || H > 16384 || (W & 1) || (H & 1)) return 0u;
    const u32 pk = peak_lin ? (u32)peak_lin : 32768u;
    const int sc_shift = (pk >= 1024u) ? 14 : 8;
    const u32 sc_rnd   = 1u << (sc_shift - 1);
    u32 scale_u32 = ((4095u << sc_shift) + (pk >> 1)) / pk;
    if (scale_u32 > 65535u) scale_u32 = 65535u;

    for (int y = 0; y < H; y += 2) {
        const u16 *row0 = hdr_rgb16 + (y * W) * 3;
        const u16 *row1 = hdr_rgb16 + ((y + 1) * W) * 3;
        u16 *y0_out = y_p010 + y * W;
        u16 *y1_out = y_p010 + (y + 1) * W;
        u16 *uv_out = uv_p010 + (y >> 1) * W;

        for (int x = 0; x < W; x += 2) {
            u32 ra = 0u, ga = 0u, ba = 0u;
            u32 y0_pair = hlg_px_pair_row(row0 + x * 3, scale_u32, sc_shift, sc_rnd, &ra, &ga, &ba);
            u32 y1_pair = hlg_px_pair_row(row1 + x * 3, scale_u32, sc_shift, sc_rnd, &ra, &ga, &ba);
            hdr_wr32(y0_out + x, y0_pair);
            hdr_wr32(y1_out + x, y1_pair);

            ra = (ra + 2u) >> 2;
            ga = (ga + 2u) >> 2;
            ba = (ba + 2u) >> 2;
            i32 ya   = (i32)((1076u * ra + 2777u * ga + 243u * ba + 2048u) >> 12);
            u32 cb10 = hdr_usat10(512 + ((((i32)ba - ya) * 2176 + 8192) >> 14));
            u32 cr10 = hdr_usat10(512 + ((((i32)ra - ya) * 2776 + 8192) >> 14));
            hdr_wr32(uv_out + x, (cb10 << 6) | (cr10 << 22));
        }
    }
    return (u32)(W * H);
}

/*
 * Wrap a 10-bit HEVC Main10 Intra bitstream + hvcC config into a standards-compliant
 * ISO/IEC 23008-12 `.HIF` HEIF file with BT.2020 + HLG (`colr` nclx 9/18/9 full-range).
 */
u32 gfx_heif_write_hlg_hif(
    u16 width, u16 height,
    const u8 *hvcc_payload, u32 hvcc_len,
    const u8 *hevc_item, u32 hevc_len,
    u8 *out_buf, u32 out_cap
) {
    if (!hvcc_payload || !hevc_item || !out_buf || hvcc_len < 23u || hevc_len < 8u) return 0u;
    if (hvcc_len > 0x7FFFFFF0u || hevc_len > 0x7FFFFFF0u) return 0u;
    if ((unsigned long long)hvcc_len + (unsigned long long)hevc_len + 512ULL > (unsigned long long)out_cap) {
        return 0u;
    }

    u32 p = 0u;
    put_be32(out_buf + p, 24u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "ftypmif1", 8u);
    put_be32(out_buf + p, 0u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "mif1heic", 8u);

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

    u32 iinf_pos = p;
    p += 14u;
    put_be32(out_buf + p, 21u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "infe", 4u);
    put_be32(out_buf + p, 0x02000000u); p += 4u;
    put_be16(out_buf + p, 1u); p += 2u;
    put_be16(out_buf + p, 0u); p += 2u;
    p = append_bytes(out_buf, p, out_cap, "hvc1", 4u);
    out_buf[p++] = 0u;
    put_be32(out_buf + iinf_pos, p - iinf_pos);
    out_buf[iinf_pos + 4] = 'i'; out_buf[iinf_pos + 5] = 'i';
    out_buf[iinf_pos + 6] = 'n'; out_buf[iinf_pos + 7] = 'f';
    put_be32(out_buf + iinf_pos + 8, 0u);
    put_be16(out_buf + iinf_pos + 12, 1u);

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
    put_be16(out_buf + p, 18u); p += 2u;
    put_be16(out_buf + p, 9u); p += 2u;
    out_buf[p++] = 0x80u;

    put_be32(out_buf + ipco_pos, p - ipco_pos);
    out_buf[ipco_pos + 4] = 'i'; out_buf[ipco_pos + 5] = 'p';
    out_buf[ipco_pos + 6] = 'c'; out_buf[ipco_pos + 7] = 'o';

    put_be32(out_buf + p, 23u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "ipma", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    put_be32(out_buf + p, 1u); p += 4u;
    put_be16(out_buf + p, 1u); p += 2u;
    out_buf[p++] = 4u;
    out_buf[p++] = 0x81u; out_buf[p++] = 0x02u; out_buf[p++] = 0x03u; out_buf[p++] = 0x84u;

    put_be32(out_buf + iprp_pos, p - iprp_pos);
    out_buf[iprp_pos + 4] = 'i'; out_buf[iprp_pos + 5] = 'p';
    out_buf[iprp_pos + 6] = 'r'; out_buf[iprp_pos + 7] = 'p';

    put_be32(out_buf + p, 30u); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "iloc", 4u);
    put_be32(out_buf + p, 0u); p += 4u;
    out_buf[p++] = 0x44u; out_buf[p++] = 0x00u;
    put_be16(out_buf + p, 1u); p += 2u;
    put_be16(out_buf + p, 1u); p += 2u;
    put_be16(out_buf + p, 0u); p += 2u;
    put_be16(out_buf + p, 1u); p += 2u;
    u32 extent_off_pos = p;
    put_be32(out_buf + p, 0u); p += 4u;
    put_be32(out_buf + p, hevc_len); p += 4u;

    put_be32(out_buf + meta_pos, p - meta_pos);
    out_buf[meta_pos + 4] = 'm'; out_buf[meta_pos + 5] = 'e';
    out_buf[meta_pos + 6] = 't'; out_buf[meta_pos + 7] = 'a';
    put_be32(out_buf + meta_pos + 8, 0u);

    u32 mdat_data_off = p + 8u;
    put_be32(out_buf + extent_off_pos, mdat_data_off);
    put_be32(out_buf + p, 8u + hevc_len); p += 4u;
    p = append_bytes(out_buf, p, out_cap, "mdat", 4u);
    p = append_bytes(out_buf, p, out_cap, hevc_item, hevc_len);
    if (p > out_cap) return 0u;
    return p;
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

u32 gfx_ultrahdr_encode_gray_jpeg(
    const u8 *gray,
    int W,
    int H,
    u8 *out_buf,
    u32 out_cap
) {
    if (!gray || !out_buf || W < 1 || H < 1 || W > 4096 || H > 4096 || out_cap < 256u) {
        return 0u;
    }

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
        jpg_put_byte_raw(&bw, k_jpg_q75_lum[k_jpg_zigzag[i]]);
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

    i32 prev_dc = 0;
    i16 tmp[64];
    i16 blk[64];
    for (int by = 0; by < H; by += 8) {
        for (int bx = 0; bx < W; bx += 8) {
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
                    i32 q = (i32)k_jpg_q75_lum[r * 8 + c];
                    i32 v = (i32)out[r];
                    i32 denom = q * 16;
                    blk[r * 8 + c] = (i16)((v >= 0) ? ((v + denom / 2) / denom) : -((-v + denom / 2) / denom));
                }
            }

            i32 dc = (i32)blk[0];
            i32 diff = dc - prev_dc;
            prev_dc = dc;
            u32 s = jpg_mag_bits(diff);
            if (s > 11u) s = 11u;
            jpg_put_bits(&bw, k_jpg_dc_code[s], k_jpg_dc_len[s]);
            jpg_put_coeff(&bw, diff, s);

            u32 zero_run = 0u;
            for (u32 k = 1u; k < 64u; k++) {
                i32 ac = (i32)blk[k_jpg_zigzag[k]];
                if (ac == 0) {
                    zero_run++;
                    continue;
                }
                while (zero_run >= 16u) {
                    jpg_put_bits(&bw, k_jpg_ac_code[0xF0u], k_jpg_ac_len[0xF0u]);
                    zero_run -= 16u;
                }
                u32 as = jpg_mag_bits(ac);
                if (as > 10u) as = 10u;
                u32 sym = (zero_run << 4) | as;
                jpg_put_bits(&bw, k_jpg_ac_code[sym], k_jpg_ac_len[sym]);
                jpg_put_coeff(&bw, ac, as);
                zero_run = 0u;
            }
            if (zero_run > 0u) {
                jpg_put_bits(&bw, k_jpg_ac_code[0x00u], k_jpg_ac_len[0x00u]);
            }
            if (bw.overflow != 0u) return 0u;
        }
    }

    if (bw.bitcnt > 0u) {
        u32 pad = 8u - bw.bitcnt;
        jpg_put_bits(&bw, (1u << pad) - 1u, pad);
    }
    jpg_put_byte_raw(&bw, 0xFFu); jpg_put_byte_raw(&bw, 0xD9u);
    return (bw.overflow != 0u) ? 0u : bw.pos;
}

/* ============================================================================
 * 5. Fast 1/8-Res Luma Gain Map & Fail-Closed recbfSaveToMedia Hook (0x0229951C)
 * ========================================================================== */

ProUhdrRuntimeCtx g_pro_uhdr_ctx;

extern u32 gfx_pro_native_menus_get_jpeg_hdr(void) __attribute__((weak));

static inline u32 uhdr_menu_enabled(void) {
    if (gfx_pro_native_menus_get_jpeg_hdr == (u32 (*)(void))0) {
        return 0u;
    }
    return (gfx_pro_native_menus_get_jpeg_hdr() == PRO_UHDR_MENU_VAL_ULTRA_HDR) ? 1u : 0u;
}

void gfx_pro_uhdr_set_scratch(const ProUhdrRuntimeCtx *cfg) {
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
    i32 max_ev_q16 = 0x10000; /* floor 1.0 EV */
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
            /* Highlight excess ratio clamped to [0..3.0 EV] mapped linearly to [0..255] */
            i32 diff = (i32)hy - (i32)sy;
            if (diff <= 0) {
                gm_out[gy * gw + gx] = 0u;
            } else {
                u32 v = ((u32)diff * 255u) / (sy + 32u);
                if (v > 255u) v = 255u;
                gm_out[gy * gw + gx] = (u8)v;
                i32 ev = (i32)((v * 0x30000u) / 255u);
                if (ev > max_ev_q16) max_ev_q16 = ev;
            }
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

u32 gfx_pro_uhdr_save_hook(u32 file_kind, const u8 *sdr_jpg, u32 sdr_len,
                           const u8 **out_jpg_ptr, u32 *out_jpg_len) {
    if (out_jpg_ptr) *out_jpg_ptr = sdr_jpg;
    if (out_jpg_len) *out_jpg_len = sdr_len;
    if (file_kind != 0u || uhdr_menu_enabled() == 0u) {
        return 0u; /* Stock passthrough for non-JPEG or menu != ULTRA HDR */
    }
    if (!sdr_jpg || sdr_len < 4u || sdr_jpg[0] != 0xFFu || sdr_jpg[1] != 0xD8u ||
        !g_pro_uhdr_ctx.out_buf || !g_pro_uhdr_ctx.gm_gray_buf ||
        !g_pro_uhdr_ctx.gm_jpg_buf || !g_pro_uhdr_ctx.hdr_y || !g_pro_uhdr_ctx.sdr_y ||
        g_pro_uhdr_ctx.src_w < 16u || g_pro_uhdr_ctx.src_h < 16u) {
        g_pro_uhdr_ctx.skip_count++;
        return 0u;
    }
    int gw = (int)(g_pro_uhdr_ctx.src_w >> 3);
    int gh = (int)(g_pro_uhdr_ctx.src_h >> 3);
    u32 gm_cap = (u32)(gw * gh);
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
/* Hook @ 0x0229951C (recbfSaveToMedia file writer, exp_orig 0xE92D4FF0):
 * Entry: r0=job, r1=file_kind (0=.JPG, 2=.RAF), r2=media_desc, r3=out_err.
 * Preserves ALL r0..r3, r12, lr and 8-byte SP alignment; fail-closed stock passthrough
 * until Phase 2B binds exact job->jpg_ptr/len from 0x02299E50 (r9) on live capture. */
__attribute__((naked)) void gfx_pro_tramp_uhdr_save(void) {
    __asm__ volatile(
        "push  {r0-r3, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "cmp   r1, #0\n"
        "bne   1f\n"
        "mov   r0, #0\n"           /* file_kind = 0 (.JPG) */
        "mov   r1, #0\n"           /* sdr_jpg = NULL (fail-closed until r9 bound) */
        "mov   r2, #0\n"           /* sdr_len = 0 */
        "mov   r3, #0\n"           /* out_jpg_ptr = NULL */
        "sub   sp, sp, #8\n"       /* 8 B SP aligned 5th arg */
        "str   r3, [sp, #0]\n"     /* out_jpg_len = NULL */
        "bl    gfx_pro_uhdr_save_hook\n"
        "add   sp, sp, #8\n"
        "1:\n"
        "pop   {r0-r3, r12, lr}\n"
        ".word 0xe92d4ff0\n"       /* displaced push {r4-r11, lr} @ 0x0229951C */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x02299520\n"
    );
}
#else
void gfx_pro_tramp_uhdr_save(void) {}
#endif

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

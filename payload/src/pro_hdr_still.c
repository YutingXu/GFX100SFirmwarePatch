/* SPDX-License-Identifier: GPL-2.0-only
 * HLG and PQ .HIF photos for GFX100S 2.13.
 *
 * The owner starts a RAW conversion in Playback with FILE TYPE = TIFF 16-bit
 * while PLAY BACK MENU > HDR HEIF is on. The stock ISP renders that job with an
 * HLG or PQ tone curve and BT.2020 primaries. Stock then writes the 16-bit RGB
 * image. This file reads the 10-bit 4:2:2 image the RGB came from, encodes it
 * with the stock HEVC driver in 24 tiles inside the RGB buffer, and hands
 * the stock card writer a .HIF instead of the .TIF.
 *
 *   0x02324178  leaves CLARITY out of such a job (stock makes 8-bit images with it)
 *   0x022B1FA0  marks the ISP settings of such a job
 *   0x022F59AC  after the stock RGB conversion: encode
 *   0x02299838  the .TIF branch of the card writer: swap name and data
 *
 * Integer only. If a step fails, the stock RGB conversion runs again and the
 * TIFF gets SDR tones. If that fails too, nothing is saved and the stock save
 * error is shown. An HDR-coded TIFF is never written. */
#include "pro_ab_slots.h"
#include "pro_hdr_heif_neon.h"
#include "pro_hdr_still.h"
#include "pro_hw_lut_rawconv.h"
#include "pro_natural_color_isp.h"
#include "pro_native_menus.h"
#include "pro_time.h"

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int16_t i16; typedef int32_t i32;

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))), apply_to = function)
#endif

#if defined(__arm__)
__attribute__((section(".pro_late_state"), aligned(8)))
#endif
ProHdrStillState g_pro_hdr_still;

#define STOCK(addr, ret, ...) ((ret (*)(__VA_ARGS__))(uintptr_t)(addr))
#if defined(__arm__)
#define sleep_ms(ms)    STOCK(0x012B60A4, void, u32)(ms)
#else
#define sleep_ms(ms)    ((void)(ms))
#endif

enum { TILE_W = 2912, TILE_H = 1456, STRIDE = 3072, MAX_TILES = 64,
       JPEG_EXIF = 1024, META_MAX = 0x4000 };

/* ---- Tone and colour ---------------------------------------------------- */

/* Code values (14 bit) at E = 2^k * (1 + j/8), k = -14..-1, then E = 1.
 * E = 1 is the HLG peak and 1000 cd/m2 in PQ. PQ includes the 1.2 system gamma. */
static const uint16_t k_hlg[113] = {
    222u, 235u, 248u, 260u, 272u, 283u, 293u, 304u, 314u, 333u, 351u, 368u,
    384u, 400u, 415u, 429u, 443u, 470u, 496u, 520u, 543u, 565u, 587u, 607u,
    627u, 665u, 701u, 735u, 768u, 799u, 829u, 859u, 887u, 941u, 991u, 1040u,
    1086u, 1130u, 1173u, 1214u, 1254u, 1330u, 1402u, 1471u, 1536u, 1599u, 1659u, 1717u,
    1774u, 1881u, 1983u, 2080u, 2172u, 2261u, 2346u, 2428u, 2508u, 2660u, 2804u, 2941u,
    3072u, 3197u, 3318u, 3434u, 3547u, 3762u, 3966u, 4159u, 4344u, 4522u, 4692u, 4857u,
    5016u, 5321u, 5608u, 5882u, 6144u, 6394u, 6636u, 6869u, 7094u, 7524u, 7931u, 8317u,
    8663u, 8973u, 9253u, 9509u, 9744u, 10165u, 10532u, 10859u, 11153u, 11420u, 11664u, 11890u,
    12100u, 12479u, 12814u, 13115u, 13388u, 13638u, 13868u, 14081u, 14280u, 14641u, 14963u, 15253u,
    15516u, 15758u, 15982u, 16189u, 16383u,
};
static const uint16_t k_pq[113] = {
    329u, 354u, 377u, 399u, 420u, 440u, 459u, 478u, 496u, 530u, 563u, 594u,
    623u, 651u, 678u, 704u, 730u, 777u, 822u, 864u, 904u, 943u, 979u, 1014u,
    1048u, 1112u, 1171u, 1227u, 1280u, 1330u, 1378u, 1424u, 1468u, 1551u, 1628u, 1700u,
    1768u, 1832u, 1893u, 1951u, 2006u, 2110u, 2207u, 2297u, 2381u, 2460u, 2535u, 2607u,
    2675u, 2802u, 2919u, 3028u, 3129u, 3225u, 3315u, 3400u, 3481u, 3632u, 3770u, 3898u,
    4017u, 4129u, 4233u, 4332u, 4426u, 4600u, 4759u, 4906u, 5041u, 5168u, 5287u, 5399u,
    5505u, 5701u, 5879u, 6042u, 6193u, 6334u, 6465u, 6588u, 6705u, 6920u, 7114u, 7292u,
    7456u, 7609u, 7751u, 7884u, 8009u, 8239u, 8448u, 8637u, 8812u, 8973u, 9123u, 9264u,
    9395u, 9638u, 9855u, 10053u, 10235u, 10403u, 10558u, 10704u, 10840u, 11089u, 11313u, 11516u,
    11702u, 11873u, 12031u, 12179u, 12317u,
};

/* The stock HLG curves use these segment widths (16 << w, sum 8192). */
static const u8 k_widths[10] = {1, 1, 2, 3, 4, 5, 6, 7, 7, 7};

static const i16 k_709_2020_q14[9] = {
    10279, 5395, 710, 1132, 15065, 187, 269, 1442, 14673 };
static const i16 k_2020_709_q12[9] = {
    6801, -2407, -298, -510, 4640, -34, -75, -412, 4583 };

/* a*b/c without 64-bit division. The quotient must fit 32 bits. */
static u32 muldiv(u32 a, u32 b, u32 c) {
    u64 p = (u64)a * b;
    u32 hi = (u32)(p >> 32), lo = (u32)p;
    if (!hi) return lo / c;
    for (u32 i = 0; i < 32; ++i) {
        u32 carry = hi >> 31;
        hi = (hi << 1) | (lo >> 31);
        lo <<= 1;
        if (carry || hi >= c) { hi -= c; lo |= 1; }
    }
    return lo;
}

/* Identity up to one/2, then a smooth roll-off that reaches `one` at `max`. */
static u32 shoulder(u32 v, u32 one, u32 max) {
    u32 k = one >> 1, b = one - k;
    if (v <= k || max <= one) return v < one ? v : one;
    if (v >= max) return one;
    u32 a = v - k;
    return k + muldiv(b, a, b + a - muldiv(a, b, max - k));
}

/* E in Q20 to a 14-bit code value. */
static u32 encode(u32 e, u32 pq) {
    const u16 *t = pq ? k_pq : k_hlg;
    if (e >= 1u << 20) return t[112];
    if (e < 64u) return t[0] * e / 64u;
    u32 top = 31u - (u32)__builtin_clz(e), sh = top - 3u;
    u32 i = (top - 6u) * 8u + ((e >> sh) & 7u);
    return t[i] + (((u32)(t[i + 1] - t[i]) * (e & ((1u << sh) - 1u))) >> sh);
}

static i32 clamp(i32 v, i32 lo, i32 hi) { return v < lo ? lo : v > hi ? hi : v; }
static void wr16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

/* Sensor RGB to linear BT.2020. DR gain goes into the tone curve instead,
 * so highlights are not clipped at the matrix. */
void pro_hdr_still_ccm(u8 *out, const i16 m[9]) {
    for (u32 r = 0; r < 3; ++r)
        for (u32 c = 0; c < 3; ++c) {
            i32 v = 0;
            for (u32 k = 0; k < 3; ++k) v += k_709_2020_q14[r * 3 + k] * m[k * 3 + c];
            wr16(out + 2 + (r * 3 + c) * 2, (u32)clamp((v + 8192) >> 14, -4096, 4095));
        }
    out[0] = 1;
}

/* Input 8192 is sensor white. 1.70 matches NATURAL REPRO exposure. Diffuse
 * white is E = 0.265: 75 % HLG, about 203 cd/m2 in PQ. */
static u32 tone_at(u32 x3, u32 pq, u32 gain, u32 max) {
    u32 e = (u32)(((u64)(x3 * gain) * 12597u) >> 16);
    return encode(max > 1u << 20 ? shoulder(e, 1u << 20, max) : e, pq);
}

void pro_hdr_still_tone(u8 *out, u32 pq, u32 gain) {
    u32 x = 0, max = (u32)(((u64)(24576u * gain) * 12597u) >> 16);
    i32 f0 = (i32)tone_at(0, pq, gain, max);
    for (u32 s = 0; s < 10; ++s) {
        u32 w = 16u << k_widths[s];
        i32 f1 = (i32)tone_at(x * 3 + w, pq, gain, max);
        i32 f2 = (i32)tone_at(x * 3 + 2 * w, pq, gain, max);
        x += w;
        i32 f3 = (i32)tone_at(x * 3, pq, gain, max);
        /* Cubic Bezier through the curve at 0, 1/3, 2/3 and 1. */
        i32 p[4] = { f0, (-5 * f0 + 18 * f1 - 9 * f2 + 2 * f3) / 6,
                     (2 * f0 - 9 * f1 + 18 * f2 - 5 * f3) / 6, f3 };
        for (u32 i = 0; i < 4; ++i)
            for (u32 c = 0; c < 3; ++c)
                wr16(out + c * 62 + (s * 3 + i) * 2, (u32)clamp(p[i], 0, 16383));
        f0 = f3;
        out[0xBA + s] = k_widths[s];
    }
}

/* ---- 10-bit 4:2:2 source ------------------------------------------------ */

/* Three 10-bit samples per word, 6 pixels in 4 words. The order is found by
 * comparing with the stock RGB output, never assumed. */
static const u8 k_shift[4][3] = { {0,10,20}, {20,10,0}, {22,12,2}, {2,12,22} };
typedef struct { const u8 *sh; u32 y_first, cr_first, bt709; } Layout;

/* c holds the chroma pairs in file order. */
static void unpack(const u32 *s, u32 groups, const Layout *l, u16 *y, u16 *c) {
    u16 *e = l->y_first ? y : c, *o = l->y_first ? c : y;
    u32 a = l->sh[0], b = l->sh[1], d = l->sh[2];
    while (groups--) {
        u32 w = s[0];
        e[0] = (w >> a) & 1023; o[0] = (w >> b) & 1023; e[1] = (w >> d) & 1023;
        w = s[1];
        o[1] = (w >> a) & 1023; e[2] = (w >> b) & 1023; o[2] = (w >> d) & 1023;
        w = s[2];
        e[3] = (w >> a) & 1023; o[3] = (w >> b) & 1023; e[4] = (w >> d) & 1023;
        w = s[3];
        o[4] = (w >> a) & 1023; e[5] = (w >> b) & 1023; o[5] = (w >> d) & 1023;
        s += 4; e += 6; o += 6;
    }
}

/* Q13: R = Y + a Cr, G = Y + b Cb + c Cr, B = Y + d Cb. */
static const i16 k_ycc_rgb[2][4] = { {11485, -2819, -5850, 14516}, {12901, -1535, -3835, 15201} };
/* Q14: dY from Cb, Cr, then Cb' from Cb, Cr and Cr' from Cb, Cr (BT.2020 NCL). */
static const i16 k_ycc_2020[2][6] = {
    {-2101, -1899, 16548, 1009, 1425, 16865}, {-278, 1578, 16307, -839, 189, 16427} };

static void ycc_rgb(i32 y, i32 cb, i32 cr, u32 bt709, i32 rgb[3]) {
    const i16 *k = k_ycc_rgb[bt709];
    rgb[0] = clamp(y + ((k[0] * cr + 4096) >> 13), 0, 1023);
    rgb[1] = clamp(y + ((k[1] * cb + k[2] * cr + 4096) >> 13), 0, 1023);
    rgb[2] = clamp(y + ((k[3] * cb + 4096) >> 13), 0, 1023);
}

typedef struct { const u8 *yc; u32 stride, w, h; Layout l; } Source;

/* Compare 1,024 pixels with the stock RGB16 image. rgb points at row y0. */
static u32 find_layout(Source *s, const u8 *rgb, u32 rgb_stride, u32 y0, u32 rows, u32 *matches) {
    u32 best = 0, pick = 0;
    for (u32 v = 0; v < 32; ++v) {
        Layout l = { k_shift[v >> 3], (v >> 1) & 1, v & 1, (v >> 2) & 1 };
        u32 hits = 0;
        for (u32 i = 0; i < 1024; ++i) {
            u32 g = (((i & 31) * 2 + 1) * (s->w / 6)) >> 6;
            u32 r = (((i >> 5) * 2 + 1) * rows) >> 6;
            u16 y[6], c[6]; i32 p[3];
            unpack((const u32 *)(const void *)(s->yc + (y0 + r) * s->stride + g * 16), 1, &l, y, c);
            ycc_rgb(y[2], c[2 + l.cr_first] - 512, c[3 - l.cr_first] - 512, l.bt709, p);
            const u8 *q = rgb + r * rgb_stride + (g * 6 + 2) * 6;
            u32 ok = 1;
            for (u32 k = 0; k < 3; ++k) {
                i32 d = p[k] - (i32)((q[k * 2] | (u32)q[k * 2 + 1] << 8) >> 6);
                if (d < -10 || d > 10) ok = 0;
            }
            hits += ok;
        }
        if (hits > best) { best = hits; pick = v; }
    }
    s->l = (Layout){ k_shift[pick >> 3], (pick >> 1) & 1, pick & 1, (pick >> 2) & 1 };
    *matches = best;
    return best >= 768 ? pick + 1 : 0;
}

typedef struct { u16 y[2][TILE_W + 12], c[2][TILE_W + 12]; } Rows;

/* One source row, columns x..x+n, edges repeated. Returns the first sample. */
static u32 read_row(const Source *s, u32 row, u32 x, u32 n, u16 *y, u16 *c) {
    u32 g = x / 6, skip = x - g * 6, last = (s->w - 1) / 6;
    u32 groups = (skip + n + 5) / 6;
    if (row >= s->h) row = s->h - 1;
    u32 have = groups < last - g + 1 ? groups : last - g + 1;
    unpack((const u32 *)(const void *)(s->yc + row * s->stride + g * 16), have, &s->l, y, c);
    u32 end = s->w - g * 6;
    for (u32 i = end; i < skip + n; i += 2) {
        y[i] = y[i + 1] = y[end - 1];
        c[i] = c[end - 2]; c[i + 1] = c[end - 1];
    }
    return skip;
}

/* One tile in the encoder's 10-bit 4:2:0 layout: a 64-bit word per 2x2 block,
 * Y0 Cb Y1 in the low half and Y2 Cr Y3 in the high half. */
static void pack_tile(const Source *s, u32 x, u32 y, Rows *b, u32 *out) {
    const i16 *k = k_ycc_2020[s->l.bt709];
    for (u32 row = 0; row < TILE_H; row += 2) {
        u32 at = read_row(s, y + row, x, TILE_W, b->y[0], b->c[0]);
        read_row(s, y + row + 1, x, TILE_W, b->y[1], b->c[1]);
        const u16 *y0 = b->y[0] + at, *y1 = b->y[1] + at;
        const u16 *c0 = b->c[0] + at, *c1 = b->c[1] + at;
        u32 *o = out;
        for (u32 i = 0; i < TILE_W; i += 2, o += 2) {
            i32 b0 = c0[i + s->l.cr_first] - 512, r0 = c0[i + 1 - s->l.cr_first] - 512;
            i32 b1 = c1[i + s->l.cr_first] - 512, r1 = c1[i + 1 - s->l.cr_first] - 512;
            i32 d0 = (k[0] * b0 + k[1] * r0 + 8192) >> 14;
            i32 d1 = (k[0] * b1 + k[1] * r1 + 8192) >> 14;
            b0 += b1; r0 += r1;
            i32 cb = 512 + ((k[2] * b0 + k[3] * r0 + 16384) >> 15);
            i32 cr = 512 + ((k[4] * b0 + k[5] * r0 + 16384) >> 15);
            o[0] = (u32)clamp(y0[i] + d0, 0, 1023) | (u32)clamp(cb, 0, 1023) << 10 |
                   (u32)clamp(y0[i + 1] + d0, 0, 1023) << 20;
            o[1] = (u32)clamp(y1[i] + d1, 0, 1023) | (u32)clamp(cr, 0, 1023) << 10 |
                   (u32)clamp(y1[i + 1] + d1, 0, 1023) << 20;
        }
        out += STRIDE;
    }
}

/* ---- HEVC stream -------------------------------------------------------- */

typedef struct { u8 data[3][128]; u32 len[3]; } ParamSets;

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void put32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static void copy(void *d, const void *s, u32 n) {
    u8 *a = d; const u8 *b = s;
    if (!(((uintptr_t)a | (uintptr_t)b) & 3))
        for (; n >= 4; n -= 4, a += 4, b += 4) *(u32 *)(void *)a = *(const u32 *)(const void *)b;
    while (n--) *a++ = *b++;
}
static void zero(void *d, u32 n) { u8 *a = d; while (n--) *a++ = 0; }
static int same(const u8 *a, const u8 *b, u32 n) { while (n--) if (*a++ != *b++) return 0; return 1; }

/* Next NAL unit. mode 0 and 1 are big- and little-endian lengths, 2 is Annex B. */
static const u8 *next_nal(u32 mode, const u8 **pos, const u8 *end, u32 *len) {
    const u8 *p = *pos;
    if (mode < 2) {
        if (end - p < 4) return 0;
        u32 n = mode ? (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24 : be32(p);
        p += 4;
        if (!n || n > (u32)(end - p)) return 0;
        *len = n; *pos = p + n;
        return p;
    }
    if (end - p < 4 || p[0] || p[1]) return 0;
    if (p[2] == 1) p += 3; else if (!p[2] && p[3] == 1) p += 4; else return 0;
    const u8 *q = p;
    while (end - q > 2 && (q[0] || q[1] || q[2] > 1)) q += end - q > 4 && q[2] > 1 ? 3 : 1;
    if (end - q <= 2) q = end;
    *pos = q;
    *len = (u32)(q - p);
    return p;
}

static int keep_set(ParamSets *s, const u8 *nal, u32 len) {
    u32 i = (u32)(nal[0] >> 1) - 32u;
    if (len < 3 || len > sizeof(s->data[0])) return 0;
    if (s->len[i]) return s->len[i] == len && same(s->data[i], nal, len);
    copy(s->data[i], nal, len);
    s->len[i] = len;
    return 1;
}

/* Take the picture out of an access unit and store it with big-endian lengths.
 * Returns the size, 0 for a bad stream, 1 for a picture that needs others. */
static u32 take_picture(const u8 *au, u32 size, ParamSets *sets, u8 *out, u32 cap) {
    for (u32 mode = 0; mode < 3; ++mode) {
        const u8 *p = au, *end = au + size, *n;
        u32 len, vcl = 0, inter = 0, bad = 0;
        while (p < end && (n = next_nal(mode, &p, end, &len))) {
            if (len < 3 || (n[0] & 0x81) || n[1] != 1) { bad = 1; break; }
            u32 t = n[0] >> 1;
            if (t < 16) inter = 1;
            if (t < 32) vcl += len + 4;
        }
        if (bad || p != end || !vcl) continue;
        if (inter) return 1;
        if (vcl > cap) return 0;
        u8 *o = out;
        for (p = au; p < end;) {
            n = next_nal(mode, &p, end, &len);
            u32 t = n[0] >> 1;
            if (t >= 32 && t <= 34 && !keep_set(sets, n, len)) return 0;
            if (t >= 32) continue;
            put32(o, len);
            copy(o + 4, n, len);
            o += len + 4;
        }
        return vcl;
    }
    return 0;
}

/* hvcC payload from the encoder's own parameter sets. */
static u32 build_config(const ParamSets *s, u8 *out, u32 cap) {
    u32 p = 23, zeros = 0, at = 1;
    if (!s->len[0] || !s->len[1] || !s->len[2] ||
        cap < 38 + s->len[0] + s->len[1] + s->len[2]) return 0;
    out[0] = 1;
    /* Profile, tier and level: 12 bytes after the first 3, unescaped. */
    for (u32 i = 3; at < 13 && i < s->len[1]; ++i) {
        u8 b = s->data[1][i];
        if (zeros == 2 && b == 3) { zeros = 0; continue; }
        zeros = b ? 0 : zeros + 1;
        out[at++] = b;
    }
    if (at != 13) return 0;
    static const u8 tail[10] = {0xF0, 0, 0xFC, 0xFD, 0xFA, 0xFA, 0, 0, 0x0F, 3};
    copy(out + 13, tail, 10);
    for (u32 i = 0; i < 3; ++i) {
        out[p++] = (u8)(0xA0 + i);
        out[p++] = 0; out[p++] = 1;
        out[p++] = (u8)(s->len[i] >> 8); out[p++] = (u8)s->len[i];
        copy(out + p, s->data[i], s->len[i]);
        p += s->len[i];
    }
    return p;
}

/* ---- Exif --------------------------------------------------------------- */

static u32 le16(const u8 *p) { return p[0] | (u32)p[1] << 8; }
static u32 le32(const u8 *p) { return le16(p) | le16(p + 2) << 16; }
static void wr32(u8 *p, u32 v) { wr16(p, v); wr16(p + 2, v >> 16); }

static const u8 *find_tag(const u8 *t, u32 n, u32 ifd, u32 tag) {
    if (ifd < 8 || ifd > n - 2) return 0;
    u32 count = le16(t + ifd);
    if (count > (n - ifd - 2) / 12) return 0;
    for (u32 i = 0; i < count; ++i) {
        const u8 *e = t + ifd + 2 + i * 12;
        if (le16(e) == tag) return e;
    }
    return 0;
}

/* A small Exif block with the shooting data of the stock TIFF header. Serial
 * numbers, maker notes and location are left out. */
static u32 build_exif(const u8 *t, u32 n, u8 *out, u32 cap, u32 *orientation) {
    static const u16 tags[2][13] = {
        {0x10F, 0x110, 0x112, 0x132, 0x8769, 0},
        {0x829A, 0x829D, 0x8822, 0x8827, 0x9003, 0x9004, 0x9204, 0x9207,
         0x920A, 0xA405, 0xA433, 0xA434, 0} };
    static const u8 bytes[13] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
    *orientation = 1;
    if (n < 64 || cap < 512 || le32(t) != 0x002A4949u) return 0;
    u32 ifd = le32(t + 4), at = 8;
    copy(out, t, 4);
    wr32(out + 4, 8);
    for (u32 d = 0; d < 2; ++d) {
        u32 count = 0, base = at, next = 0;
        for (u32 i = 0; tags[d][i]; ++i) if (find_tag(t, n, ifd, tags[d][i])) ++count;
        if (!count) return 0;
        at = base + 2 + count * 12 + 4;
        if (at > cap) return 0;
        wr16(out + base, count);
        u8 *o = out + base + 2;
        for (u32 i = 0; tags[d][i]; ++i) {
            const u8 *e = find_tag(t, n, ifd, tags[d][i]);
            if (!e) continue;
            u32 type = le16(e + 2), num = le32(e + 4);
            if (type > 12 || !bytes[type] || num > 128) return 0;
            u32 size = num * bytes[type], src = le32(e + 8);
            copy(o, e, 12);
            if (tags[d][i] == 0x8769) {
                next = src;
                wr32(o + 8, 0); /* set below */
            } else if (size > 4) {
                if (src > n || size > n - src || at + size + 1 > cap) return 0;
                copy(out + at, t + src, size);
                wr32(o + 8, at);
                at += size;
                if (at & 1) out[at++] = 0;
            } else if (tags[d][i] == 0x112) *orientation = src & 0xFFFF;
            o += 12;
        }
        wr32(o, 0);
        if (d) break;
        if (!next) return 0;
        for (o = out + base + 2; le16(o) != 0x8769; o += 12) {}
        wr32(o + 8, at);
        ifd = next;
    }
    return at;
}

/* ---- Container ---------------------------------------------------------- */

typedef struct { u8 *b; u32 p, cap; } Out;
static void w8(Out *o, u32 v) { if (o->p < o->cap) o->b[o->p] = (u8)v; ++o->p; }
static void w16(Out *o, u32 v) { w8(o, v >> 8); w8(o, v); }
static void w32(Out *o, u32 v) { w16(o, v >> 16); w16(o, v); }
static void wbytes(Out *o, const void *s, u32 n) { const u8 *b = s; while (n--) w8(o, *b++); }
static u32 box(Out *o, u32 type, u32 full) {
    u32 at = o->p;
    w32(o, 0); w32(o, type);
    if (full) w32(o, full - 1);
    return at;
}
static void end(Out *o, u32 at) { if (at + 4 <= o->cap) put32(o->b + at, o->p - at); }
#define FCC(a, b, c, d) ((u32)(a) << 24 | (u32)(b) << 16 | (u32)(c) << 8 | (u32)(d))

typedef struct {
    u32 w, h, count, pq, cfg_len, exif_len, orientation;
    const u8 *cfg, *exif;
    const u32 *tile_len;
} Meta;

/* Everything in front of the tile data. Its size is a multiple of 512, so the
 * card writer gets whole sectors. The tiles follow as a second fragment. */
static u32 build_meta(const Meta *m, u8 *buf, u32 cap) {
    u32 size = 0;
    if (m->count > MAX_TILES) return 0;
    for (u32 pass = 0; pass < 2; ++pass) {
        Out o = { buf, 0, cap };
        u32 n = m->count, ex = m->exif_len != 0, items = 1 + n + ex, a, b, c, tiles = 0;
        u32 rot = m->orientation == 6 ? 3 : m->orientation == 3 ? 2 : m->orientation == 8 ? 1 : 0;
        u32 tail = 8 + (ex ? 10 + m->exif_len : 0);
        for (u32 i = 0; i < n; ++i) tiles += m->tile_len[i];
        a = box(&o, FCC('f','t','y','p'), 0);
        wbytes(&o, "heix\0\0\0\0mif1heix", 16); end(&o, a);
        u32 meta = box(&o, FCC('m','e','t','a'), 1);
        a = box(&o, FCC('h','d','l','r'), 1);
        w32(&o, 0); wbytes(&o, "pict\0\0\0\0\0\0\0\0\0\0\0\0", 17); end(&o, a);
        a = box(&o, FCC('p','i','t','m'), 1); w16(&o, 1); end(&o, a);
        a = box(&o, FCC('i','i','n','f'), 1); w16(&o, items);
        for (u32 i = 1; i <= items; ++i) {
            u32 hidden = i > 1;
            b = box(&o, FCC('i','n','f','e'), 0x02000001u + hidden);
            w16(&o, i); w16(&o, 0);
            w32(&o, i == 1 ? FCC('g','r','i','d') : i <= n + 1 ? FCC('h','v','c','1') : FCC('E','x','i','f'));
            w8(&o, 0); end(&o, b);
        }
        end(&o, a);
        a = box(&o, FCC('i','r','e','f'), 1);
        b = box(&o, FCC('d','i','m','g'), 0); w16(&o, 1); w16(&o, n);
        for (u32 i = 0; i < n; ++i) w16(&o, i + 2);
        end(&o, b);
        if (ex) { b = box(&o, FCC('c','d','s','c'), 0); w16(&o, items); w16(&o, 1); w16(&o, 1); end(&o, b); }
        end(&o, a);
        a = box(&o, FCC('i','p','r','p'), 0);
        b = box(&o, FCC('i','p','c','o'), 0);
        c = box(&o, FCC('h','v','c','C'), 0); wbytes(&o, m->cfg, m->cfg_len); end(&o, c);       /* 1 */
        c = box(&o, FCC('i','s','p','e'), 1); w32(&o, m->w); w32(&o, m->h); end(&o, c);         /* 2 */
        c = box(&o, FCC('p','i','x','i'), 1); w32(&o, 0x030A0A0Au); end(&o, c);                 /* 3 */
        c = box(&o, FCC('c','o','l','r'), 0); w32(&o, FCC('n','c','l','x'));                    /* 4 */
        w16(&o, 9); w16(&o, m->pq ? 16 : 18); w16(&o, 9); w8(&o, 0x80); end(&o, c);
        c = box(&o, FCC('i','s','p','e'), 1); w32(&o, TILE_W); w32(&o, TILE_H); end(&o, c);     /* 5 */
        if (rot) { c = box(&o, FCC('i','r','o','t'), 0); w8(&o, rot); end(&o, c); }             /* 6 */
        end(&o, b);
        b = box(&o, FCC('i','p','m','a'), 1); w32(&o, n + 1);
        w16(&o, 1); w8(&o, rot ? 4 : 3); w8(&o, 2); w8(&o, 3); w8(&o, 0x84);
        if (rot) w8(&o, 0x86);
        for (u32 i = 0; i < n; ++i) { w16(&o, i + 2); w8(&o, 4); w32(&o, 0x81050384u); }
        end(&o, b); end(&o, a);
        a = box(&o, FCC('i','l','o','c'), 1); w16(&o, 0x4400); w16(&o, items);
        u32 off = size;
        for (u32 i = 1; i <= items; ++i) {
            u32 len = i == 1 ? 8 : i <= n + 1 ? m->tile_len[i - 2] : 10 + m->exif_len;
            u32 pos = i == 1 ? size - 8 : i <= n + 1 ? off : size - tail;
            if (i > 1 && i <= n + 1) off += len;
            w16(&o, i); w16(&o, 0); w16(&o, 1); w32(&o, pos); w32(&o, len);
        }
        end(&o, a); end(&o, meta);
        if (!pass) { size = (o.p + 8 + 8 + tail + 511) & ~511u; if (size > cap) return 0; }
        a = box(&o, FCC('f','r','e','e'), 0);
        while (o.p < size - tail - 8) w8(&o, 0);
        end(&o, a);
        w32(&o, 8 + tail + tiles); w32(&o, FCC('m','d','a','t'));
        if (ex) { w32(&o, 6); wbytes(&o, "Exif\0\0", 6); wbytes(&o, m->exif, m->exif_len); }
        u32 cols = (m->w + TILE_W - 1) / TILE_W;
        w16(&o, 0); w8(&o, n / cols - 1); w8(&o, cols - 1); w16(&o, m->w); w16(&o, m->h);
        if (o.p != size) return 0;
    }
    return size;
}

/* ---- SDR version -------------------------------------------------------- */

/* code: every step below 1/16, then every 16th with interpolation. */
typedef struct { u16 linear[1024], low[1024], high[1026]; } SdrTables;

static u16 sdr_code(u32 e) {
    u32 v = pro_natcolor_srgb_u12((i32)shoulder((e * 30913u) >> 12, 32768, 123652));
    return (u16)(v << 4 | v >> 8);
}

/* linear: 10-bit HLG or PQ code to E (Q14). code: linear BT.709 E to 16-bit
 * sRGB with diffuse white at E = 0.265 and a roll-off for highlights. */
static void build_sdr(SdrTables *t, u32 pq) {
    u32 e = 0;
    for (u32 c = 0; c < 1024; ++c) {
        u32 step = 1u << 19, want = (c * 16383u + 511u) / 1023u;
        for (e = 0; step; step >>= 1) if (encode(e + step, pq) <= want) e += step;
        t->linear[c] = (u16)((e + 32) >> 6);
    }
    for (u32 i = 0; i < 1024; ++i) t->low[i] = sdr_code(i);
    for (u32 i = 0; i < 1026; ++i) t->high[i] = sdr_code(i << 4);
}

static void sdr_pixel(const SdrTables *t, const i32 hdr[3], u32 out[3]) {
    i32 r = t->linear[hdr[0]], g = t->linear[hdr[1]], b = t->linear[hdr[2]];
    const i16 *k = k_2020_709_q12;
    for (u32 i = 0; i < 3; ++i, k += 3) {
        u32 v = (u32)clamp((k[0] * r + k[1] * g + k[2] * b + 2048) >> 12, 0, 16384);
        const u16 *h = t->high + (v >> 4);
        out[i] = v < 1024 ? t->low[v] : h[0] + (((u32)(h[1] - h[0]) * (v & 15)) >> 4);
    }
}

/* Baseline 4:2:0 JPEG, one Huffman table pair for all components. */
static const u8 k_zigzag[64] = {
     0, 1, 8,16, 9, 2, 3,10,17,24,32,25,18,11, 4, 5,12,19,26,33,40,48,41,34,27,20,13, 6, 7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };
/* Annex K tables at quality 92, natural order. */
static const u8 k_quant[2][64] = { {
     3, 2, 2, 3, 4, 6, 8,10, 2, 2, 2, 3, 4, 9,10, 9, 2, 2, 3, 4, 6, 9,11, 9, 2, 3, 4, 5, 8,14,13,10,
     3, 4, 6, 9,11,17,16,12, 4, 6, 9,10,13,17,18,15, 8,10,12,14,16,19,19,16,12,15,15,16,18,16,16,16 }, {
     3, 3, 4, 8,16,16,16,16, 3, 3, 4,11,16,16,16,16, 4, 4, 9,16,16,16,16,16, 8,11,16,16,16,16,16,16,
    16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16 } };
static const u8 k_huff[2][16] = { {0,1,5,1,1,1,1,1,1}, {0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125} };
static const u8 k_huff_ac[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa };

typedef struct {
    Out o;
    u32 bits, nbits;
    i32 dc[3];
    u32 code[2][256];       /* length << 16 | code */
    u32 recip[2][64], zero[2][64];  /* zigzag order; zero: largest value that rounds to nothing */
    i32 d[64];
} Jpeg;

/* Strips of 16 output rows, and the SDR colour step as two tables. Both have
 * room on each side, so no value needs a limit. They live in the work area. */
enum { LINE_MAX = 6016, LIN_AT = 1024, CODE_AT = 10880, CODE_END = 27328 };
typedef struct {
    i32 lin[3 * LIN_AT];
    u8 code[CODE_AT + CODE_END];
    u8 line[3][16][LINE_MAX];       /* Cb and Cr use 8 rows of half the length */
    u32 rg[LINE_MAX / 2], b[LINE_MAX / 2];
} Strips;

/* No bounds check here: make_jpeg keeps 1 MiB free before each row of blocks.
 * A row has at most 375 blocks of 384 coefficients, 27 bits each, every byte
 * doubled: under 1 MiB. */
static void jbits(Jpeg *j, u32 v, u32 n) {
    u8 *p = j->o.b + j->o.p;
    j->bits = j->bits << n | v;
    j->nbits += n;
    while (j->nbits >= 8) {
        u32 b = (j->bits >> (j->nbits -= 8)) & 255u;
        *p++ = (u8)b;
        if (b == 255) *p++ = 0;
    }
    j->o.p = (u32)(p - j->o.b);
}
static void jcode(Jpeg *j, u32 ac, u32 sym) { u32 c = j->code[ac][sym]; jbits(j, c & 0xFFFF, c >> 16); }
static void jvalue(Jpeg *j, u32 ac, u32 run, i32 v) {
    u32 a = (u32)(v < 0 ? -v : v), n = a ? 32u - (u32)__builtin_clz(a) : 0;
    u32 c = j->code[ac][run << 4 | n], len = c >> 16, bits = (u32)(v < 0 ? v - 1 : v) & ((1u << n) - 1);
    if (len + n <= 24) { jbits(j, (c & 0xFFFF) << n | bits, len + n); return; }
    jbits(j, c & 0xFFFF, len);
    if (n) jbits(j, bits, n);
}

/* Integer DCT, 13-bit constants. The two passes leave a scale of 8. */
static inline __attribute__((always_inline)) void dct8(i32 *d, u32 s, u32 col, i32 x0, i32 x1, i32 x2, i32 x3,
                                                       i32 x4, i32 x5, i32 x6, i32 x7) {
    i32 a0 = x0 + x7, a7 = x0 - x7, a1 = x1 + x6, a6 = x1 - x6;
    i32 a2 = x2 + x5, a5 = x2 - x5, a3 = x3 + x4, a4 = x3 - x4;
    i32 b0 = a0 + a3, b3 = a0 - a3, b1 = a1 + a2, b2 = a1 - a2;
    u32 sh = col ? 15 : 11;
    i32 r = 1 << (sh - 1);
    if (col) { d[0] = (b0 + b1 + 2) >> 2; d[4 * s] = (b0 - b1 + 2) >> 2; }
    else { d[0] = (b0 + b1) * 4 - 4096; d[4] = (b0 - b1) * 4; }      /* samples are 128 too high */
    i32 z = (b2 + b3) * 4433;
    d[2 * s] = (z + b3 * 6270 + r) >> sh;
    d[6 * s] = (z - b2 * 15137 + r) >> sh;
    i32 z1 = -(a4 + a7) * 7373, z2 = -(a5 + a6) * 20995, z3 = a4 + a6, z4 = a5 + a7;
    i32 z5 = (z3 + z4) * 9633;
    z3 = z5 - z3 * 16069; z4 = z5 - z4 * 3196;
    d[7 * s] = (a4 * 2446 + z1 + z3 + r) >> sh;
    d[5 * s] = (a5 * 16819 + z2 + z4 + r) >> sh;
    d[3 * s] = (a6 * 25172 + z2 + z3 + r) >> sh;
    d[s] = (a7 * 12299 + z1 + z4 + r) >> sh;
}

static void jblock(Jpeg *j, u32 comp, const u8 *s, u32 stride) {
    i32 *d = j->d;
    for (u32 i = 0; i < 8; ++i, d += 8, s += stride) dct8(d, 1, 0, s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7]);
    d = j->d;
    for (u32 i = 0; i < 8; ++i, ++d) dct8(d, 8, 1, d[0], d[8], d[16], d[24], d[32], d[40], d[48], d[56]);
    d = j->d;
    const u32 *q = j->recip[comp != 0], *none = j->zero[comp != 0];
    u32 last = 0;
    i32 m = (i32)(((u32)(d[0] < 0 ? -d[0] : d[0]) * q[0] + (1u << 17)) >> 18);   /* recip = 2^18 / (8 * quant) */
    if (d[0] < 0) m = -m;
    jvalue(j, 0, 0, m - j->dc[comp]);
    j->dc[comp] = m;
    for (u32 i = 1; i < 64; ++i) {
        i32 v = d[k_zigzag[i]];
        u32 z = none[i];
        if ((u32)v + z <= 2 * z) continue;
        m = (i32)(((u32)(v < 0 ? -v : v) * q[i] + (1u << 17)) >> 18);
        u32 run = i - last - 1;
        for (; run > 15; run -= 16) jcode(j, 1, 0xF0);
        jvalue(j, 1, run, v < 0 ? -m : m);
        last = i;
    }
    if (last != 63) jcode(j, 1, 0);
}

static void jpeg_start(Jpeg *j, u8 *out, u32 cap, u32 w, u32 h) {
    zero(j, sizeof(*j));
    j->o = (Out){ out, 0, cap };
    w16(&j->o, 0xFFD8);
    /* A comment block, replaced by Exif when the file is saved. */
    w16(&j->o, 0xFFFE); w16(&j->o, JPEG_EXIF - 2);
    while (j->o.p < JPEG_EXIF + 2) w8(&j->o, 0);
    for (u32 t = 0; t < 2; ++t) {
        w16(&j->o, 0xFFDB); w16(&j->o, 67); w8(&j->o, t);
        for (u32 i = 0; i < 64; ++i) {
            w8(&j->o, k_quant[t][k_zigzag[i]]);
            u32 k = k_quant[t][k_zigzag[i]];
            j->recip[t][i] = (32768u + k / 2) / k;
            j->zero[t][i] = ((1u << 17) - 1) / j->recip[t][i];
        }
    }
    w16(&j->o, 0xFFC0); w16(&j->o, 17); w8(&j->o, 8); w16(&j->o, h); w16(&j->o, w); w8(&j->o, 3);
    w8(&j->o, 1); w16(&j->o, 0x2200); w8(&j->o, 2); w16(&j->o, 0x1101); w8(&j->o, 3); w16(&j->o, 0x1101);
    for (u32 t = 0; t < 2; ++t) {
        u32 n = t ? 162 : 12, code = 0, at = 0;
        w16(&j->o, 0xFFC4); w16(&j->o, 19 + n); w8(&j->o, t << 4);
        wbytes(&j->o, k_huff[t], 16);
        for (u32 len = 1; len <= 16; ++len, code <<= 1)
            for (u32 i = 0; i < k_huff[t][len - 1]; ++i, ++at) {
                u32 sym = t ? k_huff_ac[at] : at;
                w8(&j->o, sym);
                j->code[t][sym] = len << 16 | code++;
            }
    }
    w16(&j->o, 0xFFDA); w16(&j->o, 12); w8(&j->o, 3);
    w16(&j->o, 0x0100); w16(&j->o, 0x0200); w16(&j->o, 0x0300);
    w8(&j->o, 0); w8(&j->o, 63); w8(&j->o, 0);
}

static void strips_start(Strips *f, const SdrTables *t) {
    for (i32 i = 0; i < 3 * LIN_AT; ++i) f->lin[i] = t->linear[clamp(i - LIN_AT, 0, 1023)];
    for (i32 i = 0; i < CODE_AT + CODE_END; ++i) {
        u32 v = (u32)clamp(i - CODE_AT, 0, 16384);
        const u16 *h = t->high + (v >> 4);
        f->code[i] = (u8)((v < 1024 ? t->low[v] : h[0] + (((u32)(h[1] - h[0]) * (v & 15)) >> 4)) >> 8);
    }
}

/* dual: a.low * b.low + a.high * b.high + c, signed halves. means: (lo + 1) / 2 and (hi + 1) / 2, packed. */
#if defined(__arm__)
static inline u32 means(u32 lo, u32 hi) {
    u32 r;
    __asm__("pkhbt %0,%1,%2,lsl #16\n uhadd16 %0,%0,%3" : "=&r"(r) : "r"(lo), "r"(hi), "r"(0x00010001u));
    return r;
}
static inline i32 dual(u32 a, u32 b, i32 c) { i32 r; __asm__("smlad %0,%1,%2,%3" : "=r"(r) : "r"(a), "r"(b), "r"(c)); return r; }
#else
static inline u32 means(u32 lo, u32 hi) { return (lo + 1) >> 1 | (hi + 1) >> 1 << 16; }
static inline i32 dual(u32 a, u32 b, i32 c) { return (i16)a * (i16)b + (i16)(a >> 16) * (i16)(b >> 16) + c; }
#endif
#define PAIR(lo, hi) ((u32)(lo) & 0xFFFFu | (u32)(hi) << 16)
typedef struct { u32 r, g, b; i32 r0, g0, b0; } Turn;
static Turn turn_of(u32 bt709) {
    const i16 *k = k_ycc_rgb[bt709];        /* cb and cr stay 0..1023, their centre goes into the sum */
    return (Turn){ PAIR(0, k[0]), PAIR(k[1], k[2]), PAIR(k[3], 0),
                   4096 - 512 * k[0], 4096 - 512 * (k[1] + k[2]), 4096 - 512 * k[3] };
}

/* y is 10 bits, c is Cb | Cr << 16. The rows of the BT.2020 to BT.709 matrix
 * (k_2020_709_q12) sum to 4096, so G goes outside and two products are left.
 * The sums collect R, G and B of a 2x2 block for the chroma. */
static inline __attribute__((always_inline)) void jpeg_pixel(const i32 *lin, const u8 *code, const Turn *k, i32 y, u32 c,
                                                             u8 *out, u32 *rg, u32 *bs) {
    i32 g = lin[y + (dual(c, k->g, k->g0) >> 13)];
    u32 d = PAIR(lin[y + (dual(c, k->r, k->r0) >> 13)] - g, lin[y + (dual(c, k->b, k->b0) >> 13)] - g);
    code += g;
    u32 u = code[dual(d, PAIR(6801, -298), 2048) >> 12], v = code[dual(d, PAIR(-510, -34), 2048) >> 12];
    u32 w = code[dual(d, PAIR(-75, 4583), 2048) >> 12], uv = u | v << 16;
    *out = (u8)(((u32)dual(uv, PAIR(19595, 38470 - 65536), (i32)(7471 * w + 32768)) + (v << 16)) >> 16);
    *rg += uv;
    *bs += w;
}

/* Two source rows to one output row, 12 source pixels in 8 words at a time.
 * The rows are added while still packed. */
static inline __attribute__((always_inline)) void sdr_run(Strips *f, const u32 *s, const u32 *s1, u32 runs, const Layout *l,
        u32 keep, u8 *out, u32 turned, u32 y_first, u32 cr_first) {
    const Turn turn = turn_of(l->bt709), *k = &turn;
    const i32 *lin = f->lin + LIN_AT;
    const u8 *code = f->code + CODE_AT;
    const u32 low = l->sh[1] - 10u, outer = 0x3FF003FFu, inner = 0x000FFC00u;
    for (u32 *rgs = f->rg, *bs = f->b; runs--; s += 8, s1 += 8, out += 6, rgs += 3, bs += 3) {
        i32 y[6];
        u32 c[6];
        for (u32 g = 0; g < 2; ++g) {
            u32 t[12];
            for (u32 i = 0; i < 4; ++i) {
                u32 a = s[g * 4 + i] >> low, b = s1[g * 4 + i] >> low;
                u32 o = (a & outer) + (b & outer), m = (a & inner) + (b & inner);
                t[i * 3] = turned ? o >> 20 : o & 0xFFFFu;
                t[i * 3 + 1] = m >> 10;
                t[i * 3 + 2] = turned ? o & 0xFFFFu : o >> 20;
            }
            for (u32 i = 0; i < 3; ++i) {
                const u32 *q = t + i * 4;
                y[g * 3 + i] = (i32)((q[!y_first] + q[2 + !y_first] + 2) >> 2);
                c[g * 3 + i] = means(q[y_first + 2 * cr_first], q[y_first + 2 * !cr_first]);
            }
        }
        for (u32 i = 0; i < 3; ++i) {
            u32 rg = rgs[i] & keep, b = bs[i] & keep;
            jpeg_pixel(lin, code, k, y[i * 2], c[i * 2], out + i * 2, &rg, &b);
            jpeg_pixel(lin, code, k, y[i * 2 + 1], c[i * 2 + 1], out + i * 2 + 1, &rg, &b);
            rgs[i] = rg; bs[i] = b;
        }
    }
}

/* One output row of len pixels, len a multiple of 16. Edges are repeated. */
static void sdr_row(Strips *f, const Source *s, u32 row, u32 keep, u32 len, u8 *out) {
    const Layout *l = &s->l;
    u32 r0 = row * 2 < s->h ? row * 2 : s->h - 1, r1 = row * 2 + 1 < s->h ? row * 2 + 1 : s->h - 1;
    const u32 *a = (const u32 *)(const void *)(s->yc + r0 * s->stride), *b = (const u32 *)(const void *)(s->yc + r1 * s->stride);
    const Turn turn = turn_of(l->bt709);
    u32 runs = s->w / 12;
#define RUN(t, y, c) case (t) << 2 | (y) << 1 | (c): sdr_run(f, a, b, runs, l, keep, out, t, y, c); break
    switch ((u32)(l->sh[0] > l->sh[2]) << 2 | l->y_first << 1 | l->cr_first) {
        RUN(0, 0, 0); RUN(0, 0, 1); RUN(0, 1, 0); RUN(0, 1, 1); RUN(1, 0, 0); RUN(1, 0, 1); RUN(1, 1, 0); RUN(1, 1, 1);
    }
#undef RUN
    for (u32 x = runs * 6; x < len; ++x) {
        u32 at = x * 2 < s->w ? x * 2 : s->w - 1, p = at % 6, c = p & ~1u;      /* past the edge both samples are the last */
        u16 y0[6], y1[6], c0[6], c1[6];
        unpack(a + at / 6 * 4, 1, l, y0, c0); unpack(b + at / 6 * 4, 1, l, y1, c1);
        u32 n = p | 1u, cb = (c0[c + l->cr_first] + c1[c + l->cr_first] + 1u) >> 1;
        u32 cr = (c0[c + 1 - l->cr_first] + c1[c + 1 - l->cr_first] + 1u) >> 1;
        if (!(x & 1)) { f->rg[x / 2] &= keep; f->b[x / 2] &= keep; }
        jpeg_pixel(f->lin + LIN_AT, f->code + CODE_AT, &turn, (i32)((u32)(y0[p] + y0[n] + y1[p] + y1[n] + 2) >> 2),
                   cb | cr << 16, out + x, &f->rg[x / 2], &f->b[x / 2]);
    }
}

/* Stock is switching the camera off: the mode it is in or goes to next is 13 to 15. Read only. The work
 * here then ends early and nothing is saved. The RAF is untouched, so no photo is lost. */
#if defined(__arm__)
static int going_down(void) {
    return *(const volatile u8 *)0x01CBFC98u - 13u <= 2u || *(const volatile u8 *)0x01CBFC9Bu - 13u <= 2u;
}
#else
static int going_down(void) { return 0; }
#endif

/* Half size per axis: every output pixel has its own chroma sample. */
static u32 make_jpeg(const Source *s, const SdrTables *t, Jpeg *j, Strips *f, u8 *out, u32 cap,
                     const ProLimit *all) {
    u32 w = s->w / 2, h = s->h / 2, len = (w + 15) & ~15u;
    if (len > LINE_MAX) return 0;
    jpeg_start(j, out, cap, w, h);
    strips_start(f, t);
    for (u32 my = 0; my < h; my += 16) {
        if (j->o.p > cap - 0x100000u || going_down()) return 0;
        if (!(my & 127)) {      /* seconds of CPU work: let other tasks run */
            if (pro_limit_over(all)) return 0;
            pro_pause();
        }
        for (u32 y = 0; y < 16; ++y) {
            sdr_row(f, s, my + y, y & 1 ? ~0u : 0u, len, f->line[0][y]);
            if (y & 1) for (u32 x = 0; x < len / 2; ++x) {
                i32 r = (i32)(f->rg[x] & 0xFFFFu), g = (i32)(f->rg[x] >> 16), b = (i32)f->b[x], half = (128 << 18) + (1 << 17);
                f->line[1][y >> 1][x] = (u8)clamp((half - 11059 * r - 21709 * g + 32768 * b) >> 18, 0, 255);
                f->line[2][y >> 1][x] = (u8)clamp((half + 32768 * r - 27439 * g - 5329 * b) >> 18, 0, 255);
            }
        }
        for (u32 mx = 0; mx < len; mx += 16) {
            jblock(j, 0, &f->line[0][0][mx], LINE_MAX); jblock(j, 0, &f->line[0][0][mx + 8], LINE_MAX);
            jblock(j, 0, &f->line[0][8][mx], LINE_MAX); jblock(j, 0, &f->line[0][8][mx + 8], LINE_MAX);
            jblock(j, 1, &f->line[1][0][mx / 2], LINE_MAX); jblock(j, 2, &f->line[2][0][mx / 2], LINE_MAX);
        }
    }
    if (j->nbits) jbits(j, (1u << (8 - j->nbits)) - 1, 8 - j->nbits);
    w16(&j->o, 0xFFD9);
    return j->o.p;
}

#if defined(__arm__)
/* ---- Stock services ----------------------------------------------------- */

#define stock_rgb       STOCK(0x0229AB18, int, u8 *, u8 *, u8 *, u32)
#define stock_isp_cfg   STOCK(0x021A67CC, int, u8 *, void *)
#define stock_strcpy_n  STOCK(0x012B9FBC, void, char *, const char *, u32)
#define stock_save      STOCK(0x0229951C, int, u8 *, u32, const u32 *, u8 *)
#define stock_map       STOCK(0x02312F18, int, u32, u32, u64, u32, u32, u32 *, u32 *)
#define stock_unmap     STOCK(0x02313520, int, u32, u32 *)
#define venc_uncached   STOCK(0x012B93F4, void, u32, u32, u32)
#define venc_init       STOCK(0x01201E6C, int, u32, const void *, void (*)(int))
#define venc_param      STOCK(0x01202138, int, const void *, void (*)(int))
#define venc_frame      STOCK(0x01202154, int, const void *, void (*)(int, FrameDone))
#define venc_stop       STOCK(0x012021A8, int, void (*)(int))
#define venc_deinit     STOCK(0x012021C4, int, void (*)(int))
#define venc_clock      STOCK(0x011F7820, int, u32, u32)    /* has a lock of its own */
#define venc_clear      STOCK(0x012022A4, void, void)

/* Work area inside the RGB buffer, from its first 16 MiB boundary that stock
 * does not map one to one. */
enum { AT_JPEG = 0x00100000, JPEG_CAP = 0x01F00000, AT_FRAMES = 0x02000000, FRAME_SIZE = 0x00900000,
       AT_TILES = 0x04000000, TILES_CAP = 0x0B000000, CPU_SIZE = 0x0F000000,
       AT_STREAM = 0x0F000000, STREAM_SIZE = 0x03200000, STREAMS = 4,
       AT_REF = 0x1B800000, REF_SIZE = 0x01400000, AT_VPU = 0x1E000000, VPU_SIZE = 0x00500000,
       AT_VPU2 = 0x1E500000, VPU2_SIZE = 0x04800000, WORK_SIZE = 0x22D00000,
       RGB_POOL = 0x24642000, FRAMES = 3, IDENTITY_END = 0x86000000 };

typedef struct {
    u8 meta[META_MAX];          /* first, so it starts on a 16 MiB boundary */
    u8 exif[1024];
    u8 cfg[512];
    u32 cfg_len, w, h, count, pq;
    u32 tile_len[MAX_TILES];
    ParamSets sets;
    Rows rows;
    Jpeg jpeg;
    Strips strips;
} Work;
_Static_assert(__builtin_offsetof(Work, exif) == META_MAX, "the save writes meta and exif back in one go");
_Static_assert(sizeof(Work) <= AT_JPEG, "work area");

typedef struct __attribute__((aligned(8))) {
    u32 id, pad;
    u64 addr;
    u32 size, offset;
    u64 nal[3];
    u32 nal_size[3], nals;
} FrameDone;
_Static_assert(sizeof(FrameDone) == 64, "encoder callback ABI");

static SdrTables s_sdr;

/* The encoder task writes these, so they stay in always-mapped memory. */
static struct {
    volatile u32 replied, closed, frames, open;        /* open: the driver has taken our settings */
    volatile int reply, close_reply, status[8];
    volatile FrameDone done[8];
    u32 init[99], param[15];
    struct { u32 id, pad; u64 phys; } frame[FRAMES];
} s_enc;

static void on_reply(int status) { s_enc.reply = status; s_enc.replied = 1; }
/* Its own mark: a late reply to a start that was given up must not look like the end of the closing. */
static void on_closed(int status) { s_enc.close_reply = status; s_enc.closed = 1; }
static void on_frame(int status, FrameDone d) {
    u32 i = s_enc.frames & 7;
    s_enc.done[i] = d;
    s_enc.status[i] = status;
    __asm__ volatile("dmb sy" ::: "memory");
    s_enc.frames++;
}

/* Stock itself waits for the driver without a limit. 5 s is an estimate: three
 * pictures should take well under 1 s. wait_picture and wait_reply show the
 * real times. ALL_MS leaves room for the last waits, so a conversion that
 * fails is given up within 60 s. */
enum { REPLY_MS = 5000, PICTURE_MS = 5000, HELD_MS = 500, HELD_AGAIN_MS = 50, WINDOW_MS = 4000, ALL_MS = 45000 };
static void longest(volatile u32 *max, u32 since) { u32 n = pro_steps() - since; if (n > *max) *max = n; }

/* The unit has other users. The recorder (0x0233B2C0) and Playback (0x0434FAC8, 0x04376D5C) first ask for its clock with
 * 0x012021E0, which sets a flag, and then open the driver (0x01201E6C). The driver takes that also while a session of
 * ours is open, and from then on a close would end theirs. So our own clock calls leave the flag alone. A flag that is set
 * means: no new picture, and the clock stays on. The driver is ours until it holds another's settings. */
static int enc_wanted(void) { return *(volatile u8 *)0x01878171u; }
static int enc_ours(void) {
    u32 state = *(volatile u32 *)0x01878E34u;
    return !enc_wanted() && (!state || state == 7u);    /* outside a session. 7: the driver has not answered our close */
}
/* Opening copies the caller's buffers to 0x01B08E38 (0x01204650), after it has set state 1. */
static int enc_mine(void) {
    const volatile u32 *now = (const volatile u32 *)0x01B08E28u;
    if (s_enc.open && *(volatile u32 *)0x01878E34u == 1u) return 0;
    for (u32 i = 4; i < 36u; ++i) if (now[i] != s_enc.init[i]) return 0;
    return 1;
}
/* What stock passes, 0: done. It takes FAST for 4K above 30 fps. So that one if we switch the clock on again for others. */
enum { CLOCK_ON = 0x00380003, CLOCK_FAST = 0x00380001, CLOCK_OFF = 0x00380000 };

/* Between our opening and the settings the driver refuses the next user, who then switches the clock off (0x0233B3B4).
 * So ask for it again before anything that needs it. */
static int enc_clock(void) { return !enc_wanted() && !venc_clock(0, CLOCK_ON); }

/* A driver request plus its reply. Only a start is given up when the camera is switched off. A close is given up only
 * when the next user has opened the driver, because then nothing answers it any more. */
#define ENC_START(call) (s_enc.replied = 0, (call) >= 0 && enc_wait(&s_enc.replied, &s_enc.reply, 1, 1))
#define ENC_STOP(call) (s_enc.closed = 0, (call) >= 0 && enc_wait(&s_enc.closed, &s_enc.close_reply, 0, 1))
#define ENC_END(call) (s_enc.closed = 0, (call) >= 0 && enc_wait(&s_enc.closed, &s_enc.close_reply, 0, 0))
static int enc_wait(const volatile u32 *done, const volatile int *reply, int starting, int yields) {
    ProLimit limit = pro_limit(REPLY_MS);
    while (!*done && !pro_limit_over(&limit) && !(starting && going_down()) && !(yields ? enc_wanted() : !enc_mine())) pro_pause();
    longest(&g_pro_hdr_still.wait_reply, limit.start);
    return *done && *reply == 0;
}

static void set64(u32 *w, u32 byte, u64 v) { w[byte / 4] = (u32)v; w[byte / 4 + 1] = (u32)(v >> 32); }

static int enc_open(u64 work, u32 pq) {
    u32 *w = s_enc.init;
    zero(w, sizeof(s_enc.init));
    w[0] = TILE_H; w[1] = TILE_W; w[2] = STRIDE; w[3] = 1;
    set64(w, 0x10, 0x00CA0000);
    set64(w, 0x18, work + AT_VPU);  w[0x20 / 4] = VPU_SIZE;
    set64(w, 0x28, work + AT_VPU2); w[0x30 / 4] = VPU2_SIZE;
    set64(w, 0x38, work + AT_REF);
    set64(w, 0x40, work + AT_REF + REF_SIZE); w[0x48 / 4] = REF_SIZE;
    for (u32 i = 0; i < STREAMS; ++i) set64(w, 0x50 + i * 8, work + AT_STREAM + i * STREAM_SIZE);
    w[0x70 / 4] = STREAM_SIZE;
    for (u32 i = 0; i < FRAMES; ++i) set64(w, 0x78 + i * 8, work + AT_FRAMES + i * FRAME_SIZE);
    w[0x178 / 4] = FRAME_SIZE;
    set64(w, 0x180, 0x028F1000);
    /* All intra, 23.98 fps, 400 Mbit/s: about 2 MB or 4 bits per pixel a tile. */
    static const u32 param[15] = {0, 16, 0x17FAE1, 1, 400000u * 1024u, 1, 0, 0, 2, 9, 18, 9, 1, 0, 51};
    copy(s_enc.param, param, sizeof(param));
    if (pq) s_enc.param[10] = 16;
    s_enc.frames = s_enc.open = 0;
    venc_uncached(0x00CA0000, 0x39000, 9);
    venc_clear();
    if (!ENC_START(venc_init(0, w, on_reply)) || !enc_clock()) return 0;
    /* The driver can turn the settings down and stay in state 1 (0x01204994). Then the session is still ours to close. */
    s_enc.replied = 0;
    if (venc_param(s_enc.param, on_reply) < 0) return 0;
    s_enc.open = 1;
    return enc_wait(&s_enc.replied, &s_enc.reply, 1, 1);
}


/* The unit's job: +0x20C is set until it is asked to end, after that +0x218 falls to 0 at the end. Only while the driver
 * is ours, because then the clock is on. */
static int enc_idle(void) {
    u32 unit = *(volatile u32 *)0x01B08FD0u, session = *(volatile u32 *)0x01C7C008u;
    if (!unit || !session) return 1;
    volatile u32 *job = (volatile u32 *)(uintptr_t)(unit + *(volatile u32 *)(uintptr_t)session * 64u + 0x20Cu);
    return !job[0] && !job[3];
}

/* When it closes, stock's driver ends the unit's job, looks 1,200 times whether it has ended, and ignores the
 * result (0x01207640). Wait up to 100 ms more, then reset the unit as stock does (0x01207480), so that the clock
 * is not switched off in the middle of a job. Playback uses the same unit. Whoever opens it next resets it (0x01203148).
 * 1: the unit writes no more. */
static int enc_ended(void) {
    if (enc_idle()) return 1;
    ++g_pro_hdr_still.late_close;
    for (u32 n = 0; n < 10u; ++n) {
        pro_pause();
        if (!enc_mine()) return 0;
        if (enc_idle()) return 1;
    }
    ++g_pro_hdr_still.reset_close;
    volatile u32 *unit = *(volatile u32 *volatile *)0x01B08FD0u;
    unit[0x50 / 4] = 1u;
    for (u32 n = 0; n < 10u && enc_mine(); ++n) {
        if (unit[0x10 / 4] == 0xFFFFu) return 1;
        pro_pause();
    }
    return 0;
}

/* The next user has opened the driver. Its task empties the session's table, resets the unit, fills the table
 * (0x01203148, 0x01206624) and answers. Two looks, because the task takes the request just before it empties the table. */
static int enc_passed_on(void) {
    ProLimit limit = pro_limit(REPLY_MS);
    for (u32 seen = 0; !pro_limit_over(&limit); pro_pause()) {
        u32 state = *(volatile u32 *)0x01878E34u, table = *(volatile u32 *)0x01A3D20Cu;
        if (state != 1u) return 1;      /* it goes on only after the answer */
        seen = !*(volatile u32 *)0x01878E1Cu && table && *(volatile u32 *)(uintptr_t)(table + 0x1CCu) ? seen + 1u : 0u;
        if (seen > 1u) return 1;
    }
    return 0;
}

/* The driver takes a close at any time, also with pictures inside. Stock's movie code switches the clock off
 * before that after its time-out (0x0233D86C). Here it stays on until the unit has ended.
 * The memory of this session belongs to stock's job, so it goes back as soon as we return. So first there must be a
 * proof that the unit writes no more: its job has ended, it has confirmed our reset, or the next user's opening has reset it. */
static int enc_close(int ok, u32 inside) {
    int closed = 0, quiet = 0;
    if (enc_mine()) (void)enc_clock();
    if (ok && !inside && !enc_wanted() && enc_mine()) ok = ENC_STOP(venc_stop(on_closed));
    if (enc_mine()) {
        closed = ENC_END(venc_deinit(on_closed));
        s_enc.open = 0;
        if (enc_mine()) quiet = enc_ended();
    }
    if (!enc_mine()) quiet = enc_passed_on();
    /* Stock switches the clock on (0x01202220) and sets the flag a few instructions later (0x01202238). Whoever was
     * interrupted in between gets on during this pause, with the clock still on. */
    if (!enc_wanted()) pro_pause();
    if (!enc_wanted()) {
        (void)venc_clock(0, CLOCK_OFF);         /* no proof: the next clock on would let an old job go on */
        /* If they were between the two just now, their flag follows at once: look without a pause, about 1 ms. */
        for (u32 n = 0; n < 100000u && !enc_wanted(); ++n) {}
        if (!enc_wanted()) pro_pause();         /* or they were interrupted there just now */
        if (enc_wanted()) (void)venc_clock(0, CLOCK_FAST);
    }
    s_enc.open = 0;
    if (!quiet) ++g_pro_hdr_still.stuck;
    return ok && closed;
}

typedef struct { u32 va, handle, used; } Window;

/* Physical memory from 0x86000000 up needs a window from the stock mapper.
 * The 0 asks it to fail, not wait, when its 85 windows of 16 MiB are in use. */
static u8 *map_window(Window *m, u64 phys, u32 size) {
    u32 skip = (u32)phys & 0xFFFFFFu;
    m->used = 0;
    if (phys + size <= IDENTITY_END) return (u8 *)(u32)phys;
    if (stock_map(19, 0, phys - skip, size + skip, 0, &m->va, &m->handle)) return 0;
    m->used = 1;
    return (u8 *)(m->va + skip);
}
static void unmap_window(Window *m) {
    if (m->used) stock_unmap(m->handle, 0);
    m->used = 0;
}

/* For steps with no other way out: wait up to 4 s for windows, then give up. */
static u8 *map_window_wait(Window *m, u64 phys, u32 size) {
    for (ProLimit limit = pro_limit(WINDOW_MS);;) {
        u32 last = pro_limit_over(&limit) || going_down();
        u8 *va = map_window(m, phys, size);
        if (va || last) return va;
        sleep_ms(10);
    }
}

/* Encode every tile. Up to three are in flight, so packing overlaps encoding.
 * Returns the tile data size. The first picture that does not come ends it. */
static u32 encode_tiles(const Source *s, Work *w, u64 work, const ProLimit *all, u32 *error) {
    u32 cols = (s->w + TILE_W - 1) / TILE_W, total = 0, have = 0, alone = 0, keeps = 0;
    u8 *base = (u8 *)w, *out = base + AT_TILES;
    while (have < w->count) {
        u32 first = have, sent = have, got = 0, extra = 0, limit = alone ? have + 1 : w->count;
        *error = PRO_HDR_ERR_TIME;
        if (going_down()) return 0;
        *error = PRO_HDR_ERR_BUSY;
        if (!enc_ours() || !enc_clock() || enc_wanted()) return 0;
        int ok = enc_open(work, w->pq);
        *error = PRO_HDR_ERR_INIT;
        while (ok && have < limit) {
            if (enc_wanted()) { ok = 0; break; }
            if (pro_limit_over(all) || going_down()) { *error = PRO_HDR_ERR_TIME; ok = 0; break; }
            if (sent < limit && sent - have < FRAMES) {
                u32 slot = (sent - first) % FRAMES;
                u8 *dst = base + AT_FRAMES + slot * FRAME_SIZE;
                *error = PRO_HDR_ERR_FRAME;
                pack_tile(s, sent % cols * TILE_W, sent / cols * TILE_H, &w->rows, (u32 *)(void *)dst);
                pro_hwlut_dcache_clean_range(dst, STRIDE * TILE_H * 2, 0);
                s_enc.frame[slot].id = sent - first;
                s_enc.frame[slot].pad = 0;
                s_enc.frame[slot].phys = work + AT_FRAMES + slot * FRAME_SIZE;
                if (venc_frame(&s_enc.frame[slot], on_frame) < 0) { ok = 0; break; }
                ++sent;
                if (s_enc.frames == got) continue;
            }
            /* Stock ends a recording only when every picture is back (0x02333B28).
             * After a stop request the driver passes on no more pictures. So if the
             * encoder does keep the last ones, push them out with pictures that
             * nobody looks at. That is harmless if it was only slow. */
            int push = sent == limit && sent + extra - have < FRAMES;
            ProLimit wait = pro_limit(!push ? PICTURE_MS : keeps ? HELD_AGAIN_MS : HELD_MS);
            while (s_enc.frames == got && !pro_limit_over(&wait) && !going_down() && !enc_wanted()) pro_pause();
            longest(&g_pro_hdr_still.wait_picture, wait.start);
            if (s_enc.frames == got) {
                if (!push || going_down() || enc_wanted()) { ok = 0; break; }
                u32 slot = (sent + extra - first) % FRAMES;
                s_enc.frame[slot].id = sent + extra - first;
                s_enc.frame[slot].pad = 0;
                s_enc.frame[slot].phys = work + AT_FRAMES + slot * FRAME_SIZE;
                if (venc_frame(&s_enc.frame[slot], on_frame) < 0) { ok = 0; break; }
                ++extra;
                keeps = 1;
                continue;
            }
            __asm__ volatile("dmb sy" ::: "memory");
            FrameDone d = s_enc.done[got & 7];
            int status = s_enc.status[got & 7];
            ++got;
            *error = PRO_HDR_ERR_STREAM;
            u64 off = d.addr + d.offset - (work + AT_STREAM);
            if (status || d.id != have - first || d.addr < work + AT_STREAM || d.size < 8 ||
                off >= (u32)(STREAMS * STREAM_SIZE) || d.size > (u32)(STREAMS * STREAM_SIZE) - (u32)off) { ok = 0; break; }
            Window m;
            u8 *au = map_window(&m, d.addr + d.offset, d.size);
            if (!au) { *error = PRO_HDR_ERR_MAP; ok = 0; break; }
            pro_hwlut_dcache_inv_range(au, d.size, 0);
            for (u32 i = 0; i < d.nals && i < 3; ++i) {
                u32 n = d.nal_size[i], at = 0;
                const u8 *p = (const u8 *)(u32)d.nal[i];
                if (d.nal[i] < 0x028F1000u || d.nal[i] + n > 0x028F2000u || n < 7 || n > 132) continue;  /* one page, stock variables follow */
                pro_hwlut_dcache_inv_range((void *)(uintptr_t)p, n, 0);
                if (!p[0] && !p[1]) at = p[2] == 1 ? 3 : 4;
                else if (p[1] == 0 && p[2] == 0 && p[3] == 0) at = 4;
                if (p[at] >= 64 && p[at] <= 68 && !(p[at] & 1)) (void)keep_set(&w->sets, p + at, n - at);
            }
            u32 n = take_picture(au, d.size, &w->sets, out + total, TILES_CAP - total);
            unmap_window(&m);
            if (n == 1 && !alone) { alone = 1; break; }   /* restart, one session per tile */
            if (n < 2) { ok = 0; break; }
            w->tile_len[have++] = n;
            g_pro_hdr_still.tiles = have;
            total += n;
        }
        int closed = enc_close(ok, sent + extra - first - s_enc.frames);
        /* The driver can answer the close while the unit goes on. Then this memory is not ours to use or to give back. */
        if (g_pro_hdr_still.stuck) { *error = PRO_HDR_ERR_TIME; return 0; }
        if (!closed) {
            if (!enc_wanted()) return 0;
            *error = PRO_HDR_ERR_BUSY;
            if (have < w->count) return 0;      /* with every tile here the photo is complete */
        }
    }
    return total;
}

enum { RGB_16BIT = 6 };     /* what stock passes at 0x022F59AC for a 16-bit TIFF. 8 bit is 5 */
enum { JOB_RGB = 1016, JOB_FILE_TYPE = 0xCF5, JOB_TIFF16 = 6, JOB_NAME_LIST = 0x958, JOB_ERROR_DRIVE = 0x4196,
       JOB_INDEX = 624, JOB_CPU = 0x41A8, JOB_PARTS = 0x41B0, JOB_RESULT = 0x5E35, JOB_CLARITY = 0x5E6A };

/* The pool that holds the 16-bit RGB image has two possible places. */
static u64 work_base(u64 rgb) {
    return rgb == 0xC2000000u ? rgb : rgb == 0x85000000u ? IDENTITY_END : 0;
}

static u32 make_hif(u8 *job, const u8 *yc, const u8 *rgb, u32 mode) {
    ProHdrStillState *g = &g_pro_hdr_still;
    u64 yc_phys = le32(yc + 8) | (u64)le32(yc + 12) << 32;
    u64 rgb_phys = le32(rgb + 8) | (u64)le32(rgb + 12) << 32, work = work_base(rgb_phys);
    Source s = { 0, le32(yc + 0x1C), le32(rgb + 0x20) / 2, le32(rgb + 0x24), {0, 0, 0, 0} };
    u32 stride = le32(rgb + 0x1C), error;
    const ProLimit all = pro_limit(ALL_MS);
    Window src, dst, m;
    if (!work || !yc_phys || (yc_phys & 63) || s.w < 256 || s.h < 256 || s.w > 12000 || s.h > 9000 ||
        ((s.w | s.h) & 1) || (s.stride & 63) || s.stride < (s.w + 5) / 6 * 16 || stride != s.w * 6 ||
        stride * s.h > RGB_POOL) return PRO_HDR_ERR_FORMAT;
    /* Stock can pick an 8-bit source for this step. That is not an HDR image. */
    if (!STOCK(0x0229A5B0, int, u8 *)(job) && *(signed char *)(job + JOB_CLARITY)) return PRO_HDR_ERR_FORMAT;
    if (!(s.yc = map_window(&src, yc_phys, s.stride * s.h))) return PRO_HDR_ERR_MAP;
    u8 *base = map_window(&dst, work, CPU_SIZE);
    if (!base) { unmap_window(&src); return PRO_HDR_ERR_MAP; }
    pro_hwlut_dcache_inv_range((void *)(uintptr_t)s.yc, s.stride * s.h, 0);
    pro_hwlut_dcache_inv_range(base, CPU_SIZE, 0);

    u32 skip = (u32)(work - rgb_phys), y0 = (skip + stride - 1) / stride, y1 = (skip + CPU_SIZE) / stride;
    if (y1 > s.h) y1 = s.h;
    g->layout = y1 > y0 + 64 ? find_layout(&s, base + (y0 * stride - skip), stride, y0, y1 - y0, &g->matches) : 0;
    error = PRO_HDR_ERR_LAYOUT;
    if (!g->layout) goto out;
    error = PRO_HDR_ERR_BUSY;
    if (g->stuck || !enc_ours()) goto out;

    /* From here on the RGB image is gone. No dirty CPU line may land on the
     * encoder's output later. */
    error = PRO_HDR_ERR_MAP;
    for (u32 i = 0; i < STREAMS; ++i) {
        u8 *p = map_window(&m, work + AT_STREAM + i * STREAM_SIZE, STREAM_SIZE);
        if (!p) goto out;
        pro_hwlut_dcache_clean_inv_range(p, STREAM_SIZE, 0);
        unmap_window(&m);
    }
    Work *w = (Work *)(void *)base;
    zero(w, __builtin_offsetof(Work, strips));
    u32 count = (s.w + TILE_W - 1) / TILE_W * ((s.h + TILE_H - 1) / TILE_H);
    w->w = s.w; w->h = s.h; w->count = count; w->pq = !(mode & 1);
    g->tile_bytes = encode_tiles(&s, w, work, &all, &error);
    if (!g->tile_bytes) goto out;
    error = PRO_HDR_ERR_CONFIG;
    w->cfg_len = build_config(&w->sets, w->cfg, sizeof(w->cfg));
    if (gfx_heif_check_config(w->cfg, w->cfg_len, TILE_W, TILE_H, w->pq ? 16 : 18) != 4) goto out;
    error = PRO_HDR_ERR_STREAM;
    for (u32 i = 0, at = 0; i < count; at += w->tile_len[i++])
        if (!gfx_heif_check_picture(4, base + AT_TILES + at, w->tile_len[i])) goto out;
    if (mode >= PRO_HDR_STILL_HLG_JPG) {
        build_sdr(&s_sdr, w->pq);
        g->jpeg_bytes = make_jpeg(&s, &s_sdr, &w->jpeg, &w->strips, base + AT_JPEG, JPEG_CAP, &all);
        error = pro_limit_over(&all) ? PRO_HDR_ERR_TIME : PRO_HDR_ERR_SPACE;
        if (!g->jpeg_bytes) goto out;
    }
    /* A complete header now, so saving still works if a later mapping fails. */
    Meta h = { w->w, w->h, count, w->pq, w->cfg_len, 0, 1, w->cfg, 0, w->tile_len };
    g->meta_bytes = build_meta(&h, w->meta, META_MAX);
    error = g->meta_bytes ? PRO_HDR_ERR_NONE : PRO_HDR_ERR_META;
    g->tiles = count;
    g->work_lo = (u32)work;
    g->work_hi = (u32)(work >> 32);
out:
    pro_hwlut_dcache_clean_inv_range(base, CPU_SIZE, 0);
    unmap_window(&dst);
    unmap_window(&src);
    return error;
}

/* The image was rendered for HDR. Give the fallback TIFF normal SDR tones.
 * Returns 0 if a part could not be reached. */
static int repair_tiff(const u8 *rgb, u32 pq) {
    u64 phys = le32(rgb + 8) | (u64)le32(rgb + 12) << 32;
    u32 stride = le32(rgb + 0x1C), h = le32(rgb + 0x24), rows;
    build_sdr(&s_sdr, pq);
    for (u32 y = 0; y < h; y += rows) {
        Window m;
        if (going_down()) return 0;
        rows = h - y < 512 ? h - y : 512;
        u8 *va = map_window_wait(&m, phys + (u64)y * stride, rows * stride);
        if (!va) return 0;
        pro_hwlut_dcache_inv_range(va, rows * stride, 0);
        u16 *p = (u16 *)(void *)va;
        u32 r = 0;
        for (; r < rows && !going_down(); ++r) for (u16 *e = p + stride / 2; p < e; p += 3) {
            i32 a[3] = { p[0] >> 6, p[1] >> 6, p[2] >> 6 };
            u32 b[3];
            sdr_pixel(&s_sdr, a, b);
            p[0] = (u16)b[0]; p[1] = (u16)b[1]; p[2] = (u16)b[2];
        }
        pro_hwlut_dcache_clean_inv_range(va, rows * stride, 0);
        unmap_window(&m);
        if (r < rows) return 0;     /* unfinished, also if the switch-off is taken back now */
        sleep_ms(1);
    }
    return 1;
}

/* ---- Hooks -------------------------------------------------------------- */

/* The HDR HEIF choice if this job is a 16-bit TIFF conversion, else 0. */
static u32 hdr_wanted(const u8 *job) {
    u32 mode = gfx_pro_native_menus_get_val(PRO_MENU_HDR_HEIF);
    return mode <= PRO_HDR_STILL_PQ_JPG && job[JOB_FILE_TYPE] == JOB_TIFF16 && *(volatile u8 *)0x02D83A78u == 6u ? mode : 0;
}

/* Only for Playback's own menu. It waits for its answer 0x0432947C, and until then no key does anything. USB and the
 * shooting side convert with the same code, and there nobody has checked who else may want the video unit. */
enum { PLAYBACK_DONE = 0x0432947C, DEVELOP_CALL = 0x02304BE4 };

/* Stock copies the chosen conversion settings into the job. With CLARITY on, it
 * then renders 8-bit images (0x023048CC), and those cannot become a HIF. So
 * this job gets CLARITY 0. The setting, the RAF and other jobs keep theirs. */
/* frame: of stock's 0x02323FEC. The answer's address is not stored yet, but it is in the frame of its caller 0x02304968. */
__attribute__((used)) void gfx_pro_hdr_still_convert(u8 *job, const u32 *frame) {
    if (!gfx_pro_native_menus_get_val(PRO_MENU_HDR_HEIF) || job[JOB_FILE_TYPE] != JOB_TIFF16) return;
    if (!hdr_wanted(job) || frame[0] != DEVELOP_CALL || *(const u32 *)(uintptr_t)(frame[-1] - 0x44u) != PLAYBACK_DONE)
        ++g_pro_hdr_still.elsewhere;
    else job[JOB_CLARITY] = 0;
}
__attribute__((naked)) void gfx_pro_tramp_hdr_still_convert(void) {
    __asm__ volatile("strb r3, [r4, #0xCF5]\n push {r0-r3, r12, lr}\n mov r0, r4\n mov r1, r11\n bl gfx_pro_hdr_still_convert\n"
                     "pop {r0-r3, r12, lr}\n ldr pc, [pc, #-4]\n .word 0x0232417C\n");
}

__attribute__((used)) int gfx_pro_hdr_still_mark(u8 *cfg, void *params, u8 *job) {
    ProHdrStillState *g = &g_pro_hdr_still;
    int result = stock_isp_cfg(cfg, params);
    u32 mode = *(volatile u32 *)0x02D83CBCu == PLAYBACK_DONE ? hdr_wanted(job) : 0;
    /* A new conversion of this job: forget the last one. */
    if (g->marked == (u32)job) g->marked = 0;
    if (g->job == (u32)job) g->job = 0;
    if (mode && !cfg[0x142]) {
        cfg[0x142] = (u8)(PRO_HDR_STILL_MARK | (mode & 1 ? 1 : 2));
        g->marked = (u32)job;
        g->mode = mode;
    }
    return result;
}

/* The stock call site keeps job + 0x1B40 in r5 at this point. */
__attribute__((naked)) void gfx_pro_tramp_hdr_still_mark(void) {
    __asm__ volatile("sub r2, r5, #0x1B40\n b gfx_pro_hdr_still_mark\n");
}

int gfx_pro_hdr_still_rgb(u8 *job, u8 *yc, u8 *rgb, u32 fmt) {
    ProHdrStillState *g = &g_pro_hdr_still;
    int result = stock_rgb(job, yc, rgb, fmt);
    /* This call site also makes the small preview, in another buffer. */
    if (rgb != job + JOB_RGB) return result;
    /* Any new image in this buffer ends the life of the last HIF. */
    g->job = 0;
    if (fmt != RGB_16BIT || g->marked != (u32)job) return result;
    g->marked = 0;
    g->tiles = g->tile_bytes = g->jpeg_bytes = g->meta_bytes = g->wait_picture = g->wait_reply = 0;
    g->job = (u32)job;
    g->error = PRO_HDR_ERR_NO_IMAGE;    /* until there is a HIF or an SDR image */
    if (!yc || going_down()) return result;
    u32 stuck = g->stuck, error = make_hif(job, yc, rgb, g->mode);
    if (error) {
        ++g->skipped;
        if (g->stuck != stuck) return result;       /* the unit may still write into this memory: no image, stock's save error */
        if (going_down() || stock_rgb(job, yc, rgb, fmt) || !repair_tiff(rgb, !(g->mode & 1))) return result;
    }
    g->error = error;
    return result;
}

enum { SAVE_NOTHING = 255 };

/* Replaces the copy of ".TIF" inside the stock save routine. Returns 0 to go
 * on, SAVE_NOTHING when there is no good image, or the stock status of a
 * failed JPEG write (1 = card full). */
__attribute__((used)) int gfx_pro_hdr_still_save(char *dst, const char *ext, const u32 *media, u8 *job) {
    ProHdrStillState *g = &g_pro_hdr_still;
    u32 none = g->job == (u32)job ? g->error : g->marked == (u32)job ? PRO_HDR_ERR_NO_IMAGE : PRO_HDR_ERR_FORMAT;
    if (none == PRO_HDR_ERR_NO_IMAGE) return SAVE_NOTHING;
    if (none) { stock_strcpy_n(dst, ext, 5); return 0; }
    u64 work = g->work_lo | (u64)g->work_hi << 32;
    u8 *tif = job + 3 * JOB_INDEX, *jpg = job + JOB_INDEX;
    u32 *part = (u32 *)(void *)(tif + JOB_PARTS);
    Window m;
    u8 *base = map_window_wait(&m, work, AT_FRAMES);
    if (!base) return SAVE_NOTHING;
    if (part[0] != g->work_lo) {
        /* First save of this job: take the shooting data from the TIFF header. */
        Work *w = (Work *)(void *)base;
        const u8 *head = (const u8 *)le32(tif + JOB_CPU);
        u32 turn = 1, n = head && part[2] < 0x01000000u ?
            build_exif(head, part[2], w->exif, 1000, &turn) : 0;
        Meta h = { w->w, w->h, w->count, w->pq, w->cfg_len, n, n ? turn : 1, w->cfg, w->exif, w->tile_len };
        u32 size = build_meta(&h, w->meta, META_MAX);
        if (size) g->meta_bytes = size;
        pro_hwlut_dcache_clean_range(w->meta, META_MAX + sizeof w->exif, 0);   /* exif follows meta: leave no unwritten line for the next photo */
        if (n && g->jpeg_bytes) {
            u8 *j = base + AT_JPEG;
            j[3] = 0xE1;
            copy(j + 6, "Exif\0\0", 6);
            copy(j + 12, w->exif, n);
            pro_hwlut_dcache_clean_range(j, JPEG_EXIF + 64, 0);
        }
    }
    zero(part, 3 * 24);
    part[0] = g->work_lo; part[1] = g->work_hi; part[2] = g->meta_bytes;
    set64(part, 24, work + AT_TILES); part[8] = g->tile_bytes;

    /* The SDR file first, through the same stock routine, name and card route.
     * Stock hangs on a missing name list, so skip that kind of job. */
    if (g->jpeg_bytes && job[JOB_NAME_LIST] != 1) {
        u32 *p = (u32 *)(void *)(jpg + JOB_PARTS), old[13], wait[2] = { 0, media[1] };
        u8 drive = job[JOB_ERROR_DRIVE], status = 0;
        copy(old, jpg + JOB_CPU, sizeof(old));
        *(u32 *)(void *)(jpg + JOB_CPU) = (u32)base + AT_JPEG;
        zero(p, 48);
        set64(p, 0, work + AT_JPEG); p[2] = g->jpeg_bytes;
        stock_save(job, 1, wait, &status);
        copy(jpg + JOB_CPU, old, sizeof(old));
        if (status) { unmap_window(&m); return status; }    /* stock keeps the failed drive */
        ++g->files;
        job[JOB_ERROR_DRIVE] = drive;
        job[JOB_RESULT] = 4;
        *(volatile u16 *)0x02FE0DE0u = 0;
    }
    unmap_window(&m);
    ++g->files;
    stock_strcpy_n(dst, ".HIF", 5);
    return 0;
}

/* r8 = card settings, r4 = job. r2 was the length 5. Both other ways out are
 * stock exits, which restore the stack from r11. 0x022997CC is the one for "no
 * file name": status 2, result 0, no file. 0x022997DC returns r0 = 1 with the
 * status set, as after a failed write. */
__attribute__((naked)) void gfx_pro_tramp_hdr_still_save(void) {
    __asm__ volatile("mov r2, r8\n mov r3, r4\n push {r4, lr}\n bl gfx_pro_hdr_still_save\n"
                     "cmp r0, #0\n pop {r4, lr}\n bxeq lr\n"
                     "movw r12, #0x97CC\n movt r12, #0x0229\n cmp r0, #255\n bxeq r12\n"
                     "ldr r1, [r11, #-0xCC]\n strb r0, [r1]\n mov r0, #1\n add r12, r12, #0x10\n bx r12\n");
}
#endif

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

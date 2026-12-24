/* SPDX-License-Identifier: GPL-2.0-only
 * Integer only, Cortex-A7 without NEON. Arithmetic and parameter layout are those of
 * the project's bird finder (birdnet.c, GPL-2.0-only, SHA-256 2e9a0437...b4afb71), so its
 * parameters give the same answers.
 *
 * Maps hold unsigned bytes on one shared scale (6/255). A sliding window of a few input
 * rows, widened to halfword pairs with a zero rim, feeds the depthwise step. Its output
 * row holds two neighbouring positions side by side, so one weight pair serves both. */
#include "pro_subject_nn.h"
#define INL static inline __attribute__((always_inline))
#if defined(__arm__) && defined(__ARM_FEATURE_DSP)
#include <arm_acle.h>
#define SNN_ARM 1
INL int32_t dot(uint32_t a, uint32_t b, int32_t c) { return __smlad((int32_t)a, (int32_t)b, c); }
INL int32_t round_high(int32_t a, int32_t m) { int32_t r; __asm__("smmulr %0, %1, %2" : "=r"(r) : "r"(a), "r"(m)); return r; }
INL uint32_t byte_sat(int32_t a) { return __usat(a, 8); }
INL uint32_t add_sat(uint32_t a, uint32_t b) { return __uqadd8(a, b); }
#else
INL int32_t dot(uint32_t a, uint32_t b, int32_t c) {
    return c + (int16_t)a*(int16_t)b + (int16_t)(a >> 16)*(int16_t)(b >> 16);
}
INL int32_t round_high(int32_t a, int32_t m) { return (int32_t)(((int64_t)a*m + (1LL << 31)) >> 32); }
INL uint32_t byte_sat(int32_t a) { return a < 0 ? 0 : a > 255 ? 255 : (uint32_t)a; }
INL uint32_t add_sat(uint32_t a, uint32_t b) {
    uint32_t o = 0;
    for (int i = 0; i < 32; i += 8) { uint32_t s = (a >> i & 255) + (b >> i & 255); o |= (s > 255 ? 255 : s) << i; }
    return o;
}
#endif
#define HEAD(f) ((const SnnHeader *)(f))

static int check(const void *file, uint32_t bytes, uint32_t eye) {
    static const uint32_t nibble[16] = {
        0x00000000,0x1DB71064,0x3B6E20C8,0x26D930AC,0x76DC4190,0x6B6B51F4,0x4DB26158,0x5005713C,
        0xEDB88320,0xF00F9344,0xD6D6A3E8,0xCB61B38C,0x9B64C2B0,0x86D3D2D4,0xA00AE278,0xBDBDF21C};
    const SnnHeader *h = HEAD(file);
    if (!file || ((uintptr_t)file & 3) || bytes <= SNN_HEADER || bytes > SNN_FILE_MAX || (bytes & 3)) return 0;
    if (h->magic != 0x32435347u || h->version != 2 || h->bytes != bytes || h->width != (eye ? SNN_EYE_W : SNN_W) || h->height != (eye ? SNN_EYE_W : SNN_H)) return 0;
    if (!h->stem || h->stem > 32 || h->stem & 3 || !h->blocks || h->blocks > SNN_BLOCKS || !h->classes || h->classes > SNN_CLASSES ||
        (h->outputs != h->classes + 2 && h->outputs != h->classes + 4)) return 0;
    for (unsigned i = 0; i < SNN_CLASSES; ++i)
        if (h->kind[i] && (eye ? h->kind[i] < SNN_KIND_FACE || h->kind[i] > SNN_KIND_EYE : h->kind[i] < 2 || h->kind[i] > 5)) return 0;
    /* Walk the layers: every buffer use and the parameter length must fit exactly. */
    uint32_t w = h->width/4u, ht = h->height/4u, c = h->stem, words = 2*c + 18*c;
    for (unsigned i = 0; i < h->blocks; ++i) {
        uint32_t o = h->layer[i][0], k = h->layer[i][1], s = h->layer[i][2];
        if (!o || o & 3 || (k != 3 && k != 5) || (s != 1 && s != 2) || (!i && s != 2 && (!eye || o == c)) || (w*s & 1)) return 0;   /* the first block has no stored input to add */
        if (4*(w + 4)*(c/2)*k > SNN_WINDOW) return 0;
        w /= s; ht /= s;
        if ((w & 1) || w*ht*o > SNN_MAP || 2*w*c > SNN_ROW) return 0;
        words += (c/2)*(4 + k*k) + 2*o + o*c/2;
        c = o;
    }
    if (eye ? (w != 8 && w != 16) || ht != w || w*ht*h->classes > SNN_CLASSES*SNN_CELLS : w != SNN_COLS || ht != SNN_ROWS) return 0;
    if (SNN_HEADER + 4*(words + h->outputs*(2 + c/2)) != bytes) return 0;
    uint32_t crc = ~0u;
    const uint8_t *b = (const uint8_t *)file;
    for (uint32_t i = 16; i < bytes; ++i) {
        crc ^= b[i];
        crc = (crc >> 4) ^ nibble[crc & 15];
        crc = (crc >> 4) ^ nibble[crc & 15];
    }
    return ~crc == h->crc;
}
int gfx_snn_check(const void *file, uint32_t bytes) { return check(file, bytes, 0); }
int gfx_snn_check_eye(const void *file, uint32_t bytes) { return check(file, bytes, 1); }

/* Four filters on two neighbouring positions. n is the number of halfword pairs, even. */
INL void dense4(const uint32_t *r, const uint32_t *wt, uint32_t n, const int32_t *bias, int32_t acc[8]) {
    int32_t a = bias[0], b = bias[1], c = bias[2], d = bias[3], e = a, f = b, g = c, h = d;
#ifdef SNN_ARM
    uint32_t v0, v1, q;
    __asm__ volatile(
        "1:\n.rept 2\n"
        "ldr %[v0], [%[r]], #4\n ldr %[v1], [%[r]], #4\n"
        "ldr %[q], [%[wt]], #4\n smlad %[a], %[v0], %[q], %[a]\n smlad %[e], %[v1], %[q], %[e]\n"
        "ldr %[q], [%[wt]], #4\n smlad %[b], %[v0], %[q], %[b]\n smlad %[f], %[v1], %[q], %[f]\n"
        "ldr %[q], [%[wt]], #4\n smlad %[c], %[v0], %[q], %[c]\n smlad %[g], %[v1], %[q], %[g]\n"
        "ldr %[q], [%[wt]], #4\n smlad %[d], %[v0], %[q], %[d]\n smlad %[h], %[v1], %[q], %[h]\n"
        ".endr\n subs %[n], %[n], #2\n bne 1b\n"
        : [a]"+&r"(a), [b]"+&r"(b), [c]"+&r"(c), [d]"+&r"(d), [e]"+&r"(e), [f]"+&r"(f), [g]"+&r"(g), [h]"+&r"(h),
          [r]"+&r"(r), [wt]"+&r"(wt), [n]"+&r"(n), [v0]"=&r"(v0), [v1]"=&r"(v1), [q]"=&r"(q)
        : : "cc", "memory");
#else
    for (; n; --n, r += 2, wt += 4) {
        a = dot(r[0], wt[0], a); b = dot(r[0], wt[1], b); c = dot(r[0], wt[2], c); d = dot(r[0], wt[3], d);
        e = dot(r[1], wt[0], e); f = dot(r[1], wt[1], f); g = dot(r[1], wt[2], g); h = dot(r[1], wt[3], h);
    }
#endif
    acc[0] = a; acc[1] = b; acc[2] = c; acc[3] = d; acc[4] = e; acc[5] = f; acc[6] = g; acc[7] = h;
}
INL uint32_t four(const int32_t *a, const int32_t *m) {
    return byte_sat(round_high(a[0], m[0])) | byte_sat(round_high(a[1], m[1])) << 8 |
           byte_sat(round_high(a[2], m[2])) << 16 | byte_sat(round_high(a[3], m[3])) << 24;
}

/* row: w/2 groups, each with ci/2 entries of {this position, next position}. */
static __attribute__((noinline)) void pointwise(const uint32_t *row, uint32_t *out, const uint32_t *res,
                                                const int32_t *p, uint32_t w, uint32_t ci, uint32_t co) {
    const int32_t *mult = p + co;
    for (uint32_t x = 0; x < w; x += 2, row += ci, out += co/2) {
        const uint32_t *wt = (const uint32_t *)(mult + co);
        for (uint32_t o = 0; o < co; o += 4, wt += 2*ci) {
            int32_t acc[8];
            dense4(row, wt, ci/2, p + o, acc);
            uint32_t a = four(acc, mult + o), b = four(acc + 4, mult + o);
            if (res) { a = add_sat(a, res[o/4]); b = add_sat(b, res[co/4 + o/4]); }
            out[o/4] = a; out[co/4 + o/4] = b;
        }
        if (res) res += co/2;
    }
}

INL void depth(const uint32_t *in, uint32_t pitch, uint32_t *row, const int32_t *p, uint32_t w, uint32_t cp, uint32_t k, uint32_t s) {
    for (uint32_t j = 0; j < cp; ++j, p += 4 + k*k) {
        const int32_t b0 = p[0], b1 = p[1], m0 = p[2], m1 = p[3];
        const uint32_t *at = in + j;
        for (uint32_t x = 0; x < w; ++x, at += s*cp) {
            int32_t lo = b0, hi = b1;
            const uint32_t *t = (const uint32_t *)(p + 4), *r = at;
            #pragma clang loop unroll(full)
            for (uint32_t y = 0; y < k; ++y, r += pitch) {
                const uint32_t *v = r;
                #pragma clang loop unroll(full)
                for (uint32_t i = 0; i < k; ++i, v += cp) {
                    uint32_t q = *t++, u = *v;
                    lo += (int16_t)u*(int16_t)q;
                    hi += (int16_t)(u >> 16)*(int16_t)(q >> 16);
                }
            }
            row[(x >> 1)*2*cp + 2*j + (x & 1)] = byte_sat(round_high(lo, m0)) | byte_sat(round_high(hi, m1)) << 16;
        }
    }
}
static __attribute__((noinline)) void depth3(const uint32_t *in, uint32_t pitch, uint32_t *row, const int32_t *p, uint32_t w, uint32_t cp, uint32_t s) {
    depth(in, pitch, row, p, w, cp, 3, s);
}
static __attribute__((noinline)) void depth5(const uint32_t *in, uint32_t pitch, uint32_t *row, const int32_t *p, uint32_t w, uint32_t cp, uint32_t s) {
    depth(in, pitch, row, p, w, cp, 5, s);
}

/* First layer: 2x2 pixels become 4 channels, 3x3 taps, stride 2. Writes one widened row. */
static __attribute__((noinline)) void stem_row(SnnWork *w, const int32_t *p, uint32_t y, uint32_t co, uint32_t *out) {
    const uint32_t wide = 4u*w->w, PITCH = wide + 8;      /* called in the first block only: w->w is a quarter of the picture */
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t *d = w->lines + i*PITCH, line = 2*y + i - 1;
        if (line >= 2u*w->h) { for (uint32_t x = 0; x < PITCH; ++x) d[x] = 128u | 128u << 16; continue; }
        const uint8_t *u = w->luma + 2*wide*line, *v = u + wide;
        for (uint32_t x = 0; x < 4; ++x) d[x] = d[PITCH - 1 - x] = 128u | 128u << 16;
        d += 4;
        for (uint32_t x = 0; x < wide/2; ++x, u += 2, v += 2, d += 2) {
            d[0] = u[0] | (uint32_t)u[1] << 16;
            d[1] = v[0] | (uint32_t)v[1] << 16;
        }
    }
    const int32_t *mult = p + co;
    const uint32_t *in = w->lines + 2;
    for (uint32_t x = 0; x < wide/4; x += 2, in += 8, out += co) {
        uint32_t tap[36], *t = tap;                      /* the 18 pairs of both positions, side by side */
        for (uint32_t i = 0; i < 3; ++i)
            for (uint32_t j = 0; j < 6; ++j) { *t++ = in[i*PITCH + j]; *t++ = in[i*PITCH + j + 4]; }
        const uint32_t *wt = (const uint32_t *)(mult + co);
        for (uint32_t o = 0; o < co; o += 4, wt += 72) {
            int32_t acc[8];
            dense4(tap, wt, 18, p + o, acc);
            for (uint32_t i = 0; i < 8; i += 2)
                out[(i >> 2)*(co/2) + o/2 + (i >> 1 & 1)] =
                    byte_sat(round_high(acc[i], mult[o + (i & 3)])) | byte_sat(round_high(acc[i+1], mult[o + (i & 3) + 1])) << 16;
        }
    }
}

typedef struct { uint32_t v[8]; } Chunk;
static void copy(uint32_t *d, const uint32_t *s, uint32_t words) {
    for (; words >= 8; words -= 8, d += 8, s += 8) *(Chunk *)(void *)d = *(const Chunk *)(const void *)s;
    while (words--) *d++ = *s++;
}

static inline uint8_t *map(const SnnWork *w, uint32_t odd) { return (uint8_t *)w->luma + SNN_W*SNN_H - SNN_MAP + (odd & 1u)*SNN_MAP; }
void gfx_snn_begin(const void *file, SnnWork *w) {
    w->p = (const int32_t *)((const uint8_t *)file + SNN_HEADER);
    w->block = w->y = w->ready = 0;
    w->w = (uint8_t)(HEAD(file)->width/4u); w->h = (uint8_t)(HEAD(file)->height/4u); w->ci = HEAD(file)->stem;
}

int gfx_snn_step(const void *file, SnnWork *w) {
    const SnnHeader *h = HEAD(file);
    if (w->block > h->blocks) return 1;
    const uint8_t *in8 = map(w, w->block);
    if (w->block == h->blocks) {                         /* scores of every cell */
        const uint32_t cp = w->ci/2, cls = h->classes, outs = h->outputs, cells = (uint32_t)w->w*w->h;
        const int32_t *p = w->p;
        for (uint32_t c = 0; c < cells; ++c, in8 += 2*cp)
            for (uint32_t k = 0; k < cls; ++k) {
                int32_t s = p[k];
                const uint32_t *wt = (const uint32_t *)(p + 2*outs) + k*cp;
                for (uint32_t j = 0; j < cp; ++j) s = dot(in8[2*j] | (uint32_t)in8[2*j + 1] << 16, wt[j], s);
                ((int32_t *)(void *)w->raw)[k*cells + c] = s;
            }
        w->block++;
        return 1;
    }
    const uint32_t co = h->layer[w->block][0], k = h->layer[w->block][1], s = h->layer[w->block][2];
    const uint32_t ci = w->ci, cp = ci/2, half = k/2, pitch = (w->w + 2*half)*cp, ow = w->w/s, oh = w->h/s;
    const int32_t *stem = (const int32_t *)((const uint8_t *)file + SNN_HEADER);
    const int32_t *p = w->block ? w->p : stem + 2*ci + 18*ci, *q = p + cp*(4 + k*k);
    /* Slide the window. Its first row is input row y*s - half. */
    uint32_t keep = w->y ? k - s : 0;
    for (uint32_t i = 0; i < keep; ++i) copy(w->window + i*pitch, w->window + (i + s)*pitch, pitch);
    for (uint32_t i = keep; i < k; ++i) {
        uint32_t *d = w->window + i*pitch, line = w->y*s + i - half;
        if (line >= w->h) { for (uint32_t x = 0; x < pitch; ++x) d[x] = 0; continue; }
        for (uint32_t x = 0; x < half*cp; ++x) d[x] = d[pitch - 1 - x] = 0;
        d += half*cp;
        if (!w->block) { stem_row(w, stem, line, ci, d); continue; }
        const uint32_t *v = (const uint32_t *)(const void *)(in8 + line*w->w*ci);
        for (uint32_t n = w->w*ci/4; n--; d += 2) {
            uint32_t a = *v++, lo = a & 0x00ff00ffu, hi = a >> 8 & 0x00ff00ffu;
            d[0] = (lo & 0xffffu) | hi << 16; d[1] = lo >> 16 | (hi & 0xffff0000u);
        }
    }
    (k == 3 ? depth3 : depth5)(w->window, pitch, w->row, p, ow, cp, s);
    const uint32_t *res = ci == co && s == 1 ? (const uint32_t *)(const void *)(in8 + w->y*w->w*ci) : 0;
    pointwise(w->row, (uint32_t *)(void *)(map(w, w->block + 1u) + w->y*ow*co), res, q, ow, ci, co);
    if (++w->y == oh) {
        w->p = q + 2*co + ci*co/2;
        w->block++; w->y = 0; w->w = (uint8_t)ow; w->h = (uint8_t)oh; w->ci = (uint8_t)co;
    }
    return 0;
}

static int32_t extra(const SnnHeader *h, const SnnWork *w, uint32_t cell, uint32_t out) {
    const uint32_t cp = w->ci/2;
    const uint8_t *v = map(w, h->blocks) + cell*2*cp;
    const uint32_t *wt = (const uint32_t *)(w->p + 2*h->outputs) + out*cp;
    int32_t s = w->p[out];
    for (uint32_t j = 0; j < cp; ++j) s = dot(v[2*j] | (uint32_t)v[2*j + 1] << 16, wt[j], s);
    return round_high(s, w->p[h->outputs + out]);
}
static int32_t clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

void gfx_snn_point(const void *file, const SnnWork *w, unsigned cls, int32_t *out) {
    const SnnHeader *h = HEAD(file);
    uint32_t cell = 0;
    for (uint32_t c = 1; c < SNN_CELLS; ++c) if (w->raw[cls][c] > w->raw[cls][cell]) cell = c;
    out[0] = round_high(w->raw[cls][cell], w->p[h->outputs + cls]);
    out[1] = clamp((int32_t)(cell%16)*16384 + 8192 + extra(h, w, cell, h->classes), 0, 262143);
    out[2] = clamp((int32_t)(cell/16)*16384 + 8192 + extra(h, w, cell, h->classes + 1u), 0, 147455);
    out[3] = (int32_t)cell;
}

#ifdef PRO_SECOND_LOOK
int32_t gfx_snn_inside(const void *file, const SnnWork *w, unsigned cls, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    const SnnHeader *h = HEAD(file);
    int32_t top = SNN_LOW;
    for (uint32_t c = 0; c < SNN_CELLS; ++c) {
        const int32_t s = round_high(w->raw[cls][c], w->p[h->outputs + cls]);
        if (s <= top) continue;                    /* the place is only worked out for a better score */
        const int32_t x = clamp((int32_t)(c%16)*16384 + 8192 + extra(h, w, c, h->classes), 0, 262143);
        const int32_t y = clamp((int32_t)(c/16)*16384 + 8192 + extra(h, w, c, h->classes + 1u), 0, 147455);
        if (x*3 >= x0*512 && x*3 <= x1*512 && y >= y0*96 && y <= y1*96) top = s;
    }
    return top;
}
#endif

/* 2^(v/256) cells of 16 pixels, as 1/16 pixel units. Straight lines between powers of two. */
static uint32_t length(int32_t v) {
    v = clamp(v, -512, 1279);
    uint32_t e = (uint32_t)(v + 512) >> 8, f = (uint32_t)(v + 512) & 255u;
    return (64u << e) + (((64u << e)*f) >> 8);
}
static int same_place(const SnnBox *a, const SnnBox *b) {  /* 45 % of the smaller box, or centre inside */
    int32_t l = a->x > b->x ? a->x : b->x, t = a->y > b->y ? a->y : b->y;
    int32_t r = a->x + a->w < b->x + b->w ? a->x + a->w : b->x + b->w, d = a->y + a->h < b->y + b->h ? a->y + a->h : b->y + b->h;
    if (r <= l || d <= t) return 0;
    uint32_t aa = (uint32_t)(a->w*a->h), bb = (uint32_t)(b->w*b->h), least = aa < bb ? aa : bb;
    return (uint32_t)((r - l)*(d - t))*20u > least*9u;
}

uint32_t gfx_snn_boxes(const void *file, SnnWork *w, uint32_t kinds, int32_t slack, SnnBox *out, uint32_t max) {
    const SnnHeader *h = HEAD(file);
    uint32_t count = 0;
    for (uint32_t tries = 0; tries < 32 && count < max; ++tries) {
        int32_t top = -slack;
        uint32_t at = SNN_CELLS, cls = 0;
        for (uint32_t k = 0; k < h->classes; ++k) {
            if (!(kinds >> h->kind[k] & 1u) || !h->kind[k]) continue;
            uint32_t c = 0;
            for (uint32_t i = 1; i < SNN_CELLS; ++i) if (w->raw[k][i] > w->raw[k][c]) c = i;
            if (w->raw[k][c] == INT32_MIN) continue;
            int32_t s = round_high(w->raw[k][c], w->p[h->outputs + k]) - h->cutoff[k];
            if (s > top) { top = s; at = c; cls = k; }
        }
        if (at == SNN_CELLS) break;
        w->raw[cls][at] = INT32_MIN;
        /* centre and size in 1/16 pixel */
        int32_t cx = (int32_t)(at%16)*256 + 128 + (extra(h, w, at, h->classes) + 32)/64;
        int32_t cy = (int32_t)(at/16)*256 + 128 + (extra(h, w, at, h->classes + 1u) + 32)/64;
        int32_t bw = 512, bh = 512;                    /* a point-only model gets a 32 pixel box */
        if (h->outputs == h->classes + 4) {
            bw = (int32_t)length(extra(h, w, at, h->classes + 2u));
            bh = (int32_t)length(extra(h, w, at, h->classes + 3u));
        }
        int32_t x0 = clamp(cx - bw/2, 0, 4096), x1 = clamp(cx + bw/2, 0, 4096);
        int32_t y0 = clamp(cy - bh/2, 0, 2304), y1 = clamp(cy + bh/2, 0, 2304);
        x0 = x0*3/8; x1 = x1*3/8; y0 = y0*2/3; y1 = y1*2/3;   /* to 1536ths of the frame */
        if (x1 - x0 < 16 || y1 - y0 < 16) continue;
        SnnBox b = {(int16_t)x0, (int16_t)y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0), (int16_t)clamp(top, -32767, 32767), h->kind[cls], (uint8_t)at};
        uint32_t i = 0;
        while (i < count && !same_place(out + i, &b)) ++i;
        if (i == count) out[count++] = b;
    }
    return count;
}

static uint32_t best(const int32_t *raw, uint32_t cells) {
    uint32_t c = 0;
    for (uint32_t i = 1; i < cells; ++i) if (raw[i] > raw[c]) c = i;
    return c;
}
static int32_t slot(const SnnHeader *h, uint32_t kind) {
    for (int32_t k = 0; k < h->classes; ++k) if (h->kind[k] == kind) return k;
    return -1;
}
int32_t gfx_snn_top(const void *file, const SnnWork *w, uint32_t kind) {
    const SnnHeader *h = HEAD(file);
    const uint32_t cells = (uint32_t)w->w*w->h;
    const int32_t k = slot(h, kind);
    if (k < 0) return -32767;
    const int32_t *raw = (const int32_t *)(const void *)w->raw + (uint32_t)k*cells;
    return clamp(round_high(raw[best(raw, cells)], w->p[h->outputs + k]) - h->cutoff[k], -32767, 32767);
}
uint32_t gfx_snn_eyes(const void *file, const SnnWork *w, int32_t slack, SnnEye out[2]) {
    const SnnHeader *h = HEAD(file);
    const uint32_t cols = w->w, cells = cols*w->h;
    const uint32_t sh = cols == 16 ? 4 : 3;              /* 1/16384 cells to 1/256 pixel */
    const int32_t k = slot(h, SNN_KIND_EYE);
    int32_t x0 = 0, y0 = 0;
    uint32_t n = 0;
    if (k < 0) return 0;
    const int32_t *raw = (const int32_t *)(const void *)w->raw + (uint32_t)k*cells;
    for (; n < 2; ++n) {
        uint32_t at = cells;
        int32_t x = 0, y = 0;
        if (!n) at = best(raw, cells);
        for (uint32_t i = 0; i < cells; ++i) {
            if (!n ? i != at : at != cells && raw[i] <= raw[at]) continue;
            const int32_t px = ((int32_t)(i & (cols - 1))*16384 + 8192 + extra(h, w, i, h->classes)) >> sh;
            const int32_t py = ((int32_t)(i >> sh)*16384 + 8192 + extra(h, w, i, h->classes + 1u)) >> sh;
            const int32_t dx = clamp(px - x0, -SNN_EYE_GAP, SNN_EYE_GAP), dy = clamp(py - y0, -SNN_EYE_GAP, SNN_EYE_GAP);
            if (n && dx*dx + dy*dy < SNN_EYE_GAP*SNN_EYE_GAP) continue;                 /* still the first eye */
            at = i; x = px; y = py;
        }
        if (at == cells) break;
        const int32_t s = round_high(raw[at], w->p[h->outputs + k]) - h->cutoff[k];
        if (s <= -slack) break;
        x0 = x; y0 = y;
        out[n] = (SnnEye){(int16_t)clamp(x, 0, 64*256 - 1), (int16_t)clamp(y, 0, 64*256 - 1), (int16_t)clamp(s, -32767, 32767)};
    }
    return n;
}

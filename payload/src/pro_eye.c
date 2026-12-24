/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_eye.h"

typedef struct { int32_t from; uint32_t first, count; } Span;       /* source pixels of one output pixel, clipped to the picture */
typedef struct { uint32_t first, count, head, tail; } Column;

static Span span(int32_t start, uint32_t i, uint32_t side, uint32_t wide, uint32_t size) {
    const int32_t from = start + (int32_t)((2*i + 1)*side/128u) - (int32_t)(wide/2u), to = from + (int32_t)wide, end = (int32_t)(size*256u);
    const int32_t a = from < 0 ? 0 : from, b = to > end ? end : to;
    if (b <= a) return (Span){from, 0, 0};
    return (Span){from, (uint32_t)a >> 8, ((uint32_t)(b + 255) >> 8) - ((uint32_t)a >> 8)};
}
/* How much of source pixel k lies inside, 0 to 256. */
static uint32_t part(const Span *s, uint32_t wide, uint32_t k) {
    const int32_t l = (int32_t)(k << 8), a = s->from > l ? s->from : l, e = s->from + (int32_t)wide, b = e < l + 256 ? e : l + 256;
    return (uint32_t)(b - a);
}

int gfx_eye_crop(const EyePicture *p, const SnnBox *face, uint8_t *out, uint32_t work[SNN_EYE_WORK], EyeCrop *c) {
    const uint32_t w = p->w, h = p->h;
    if (face->w <= 0 || face->h <= 0 || !w || !h || w > 2048u || h > 2048u) return 0;
    const uint32_t a = (uint32_t)face->w*w, b = (uint32_t)face->h*h, side = (a > b ? a : b)/4u;     /* 1.5 x longer side */
    if (side < 8u*256u) return 0;
    c->w = w; c->h = h; c->side = (int32_t)side;
    c->x = (2*face->x + face->w)*(int32_t)w/12 - (int32_t)(side/2u);
    c->y = (2*face->y + face->h)*(int32_t)h/12 - (int32_t)(side/2u);
    const uint32_t wide = side/64u > 256u ? side/64u : 256u, inv = (1u << 24)/wide;                /* never finer than the preview */
    Column *col = (Column *)(void *)work;
    uint32_t *sum = work + 4*SNN_EYE_W, cleaned = 0;
    for (uint32_t x = 0; x < SNN_EYE_W; ++x) {
        const Span u = span(c->x, x, side, wide, w);
        col[x] = (Column){u.first, u.count, u.count ? part(&u, wide, u.first) : 0, u.count > 1u ? part(&u, wide, u.first + u.count - 1u) : 0};
    }
    for (uint32_t i = 0; i < SNN_EYE_W; ++i, out += SNN_EYE_W) {
        const Span v = span(c->y, i, side, wide, h);
        for (uint32_t x = 0; x < SNN_EYE_W; ++x) sum[x] = 0;
        for (uint32_t r = v.first; r < v.first + v.count; ++r) {
            const uint8_t *row = p->image + r*2u*w;
            const uint32_t weight = part(&v, wide, r);
            if (p->fresh && r >= cleaned) { p->fresh(row, 2u*w); cleaned = r + 1u; }
            for (uint32_t x = 0; x < SNN_EYE_W; ++x) {
                const uint32_t n = col[x].count, first = col[x].first, last = first + n - 1u;
                if (!n) continue;
                uint32_t t = col[x].head*row[first + (first & ~1u)];
                if (n > 1u) {
                    uint32_t mid = 0;
                    for (uint32_t k = first + 1u; k < last; ++k) mid += row[k + (k & ~1u)];
                    t += 256u*mid + col[x].tail*row[last + (last & ~1u)];
                }
                sum[x] += weight*(t*inv >> 16);                       /* 8.8 bits */
            }
        }
        for (uint32_t x = 0; x < SNN_EYE_W; ++x) {
            const uint32_t q = (uint32_t)(((uint64_t)sum[x]*inv + (1u << 31)) >> 32);
            out[x] = (uint8_t)(q > 255u ? 255u : q);
        }
    }
    return 1;
}

void gfx_eye_place(const EyeCrop *c, const SnnEye *e, int32_t *x, int32_t *y) {
    const int32_t px = c->x + (int32_t)((int64_t)e->x*c->side >> 14), py = c->y + (int32_t)((int64_t)e->y*c->side >> 14);
    const int32_t ux = px*6/(int32_t)c->w, uy = py*6/(int32_t)c->h;
    *x = ux < 0 ? 0 : ux > SNN_UNIT ? SNN_UNIT : ux;
    *y = uy < 0 ? 0 : uy > SNN_UNIT ? SNN_UNIT : uy;
}

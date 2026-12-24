/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_extended_iq.h"

static uint32_t maximum(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t m = a > b ? a : b;
    return m > c ? m : c;
}

uint32_t pro_iq_lift_3ev(uint16_t *rgb, uint32_t samples, int32_t capture_ev100) {
    if (!rgb || ((uintptr_t)rgb & 1u) || samples % 3u || capture_ev100 != -300 ||
        samples > (UINTPTR_MAX - (uintptr_t)rgb) / sizeof(*rgb)) return 0;
    for (uint32_t i = 0; i < samples; i += 3) {
        uint32_t peak = maximum(rgb[i], rgb[i+1], rgb[i+2]);
        if (!peak) continue;
        /* y=8x/(1+7x), normalized to white. The complementary form avoids
         * 64-bit division. A common scale preserves RGB ratios at the knee. */
        uint32_t mapped = 65535u - (65535u-peak)*65535u / (65535u+7u*peak);
        for (unsigned c = 0; c < 3; ++c)
            rgb[i+c] = (uint16_t)((rgb[i+c]*mapped + peak/2u) / peak);
    }
    return samples/3u;
}

static int overlap(const void *a, uint32_t n, const void *b, uint32_t m) {
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return n > UINTPTR_MAX-x || m > UINTPTR_MAX-y || (x < y+m && y < x+n);
}

static void measure(const ProIqFrame *f, uint32_t strength, ProIqGrid *g) {
    /* At 16384 square the largest tile sum is below 357 million. */
    for (unsigned v = 0; v < 12; ++v) {
        uint32_t top = v*f->height/12, bottom = (v+1)*f->height/12;
        for (unsigned u = 0; u < 16; ++u) {
            uint32_t left = u*f->width/16, right = (u+1)*f->width/16;
            uint32_t sum = 0;
            for (uint32_t y = top; y < bottom; ++y) {
                const uint8_t *p = f->src + y*f->pitch + left*3;
                for (uint32_t x = left; x < right; ++x, p += 3)
                    sum += (77u*p[0] + 150u*p[1] + 29u*p[2] + 128u) >> 8;
            }
            uint32_t mean = sum / ((right-left)*(bottom-top));
            g->lift[v][u] = mean < 128 ? ((128-mean)*strength + 64u)/128u : 0;
        }
    }
}

static uint32_t mix(uint32_t a, uint32_t b, uint32_t f) {
    return (a*(256-f) + b*f + 128u) >> 8;
}

/* Q8 tile coordinates measured from tile centers, clamped at both edges. */
static uint32_t coord(uint32_t x, uint32_t size, uint32_t tiles) {
    uint32_t p = (2*x+1)*128*tiles/size;
    if (p <= 128) return 0;
    p -= 128;
    return p < (tiles-1)*256 ? p : (tiles-1)*256;
}

/* Horizontal interpolation is identical across each vertical tile band.
 * Keep two short strips instead of recomputing both mixes for every pixel.
 * Preserve the two rounding steps, including at clamped right/bottom edges. */
static void horizontal(const uint8_t *row, unsigned left, unsigned count,
                       unsigned width, uint8_t *out) {
    for (unsigned k = 0; k < count; ++k) {
        unsigned u = coord(left+k,width,16), i = u>>8;
        out[k] = mix(row[i],row[i < 15 ? i+1 : i],u&255);
    }
}

static void soften(const ProIqFrame *f, uint32_t x, uint32_t y, uint8_t *out) {
    const uint8_t *p = f->src + y*f->pitch + 3*x;
    unsigned center = f->skin[y*f->width+x];
    unsigned sum[3] = {p[0]*center, p[1]*center, p[2]*center}, weight = center;
    for (unsigned j = y-1; j <= y+1; ++j) {
        for (unsigned i = x-1; i <= x+1; ++i) {
            const uint8_t *q = f->src + j*f->pitch + i*3;
            unsigned w = f->skin[j*f->width + i];
            if (!w || q == p || (unsigned)(p[0]-q[0]+24) > 48 ||
                (unsigned)(p[1]-q[1]+24) > 48 || (unsigned)(p[2]-q[2]+24) > 48)
                continue;
            weight += w;
            for (unsigned c = 0; c < 3; ++c) sum[c] += q[c]*w;
        }
    }
    /* The center has positive weight by construction. */
    for (unsigned c = 0; c < 3; ++c)
        out[c] = mix(p[c], (sum[c]+weight/2)/weight, center);
}

uint32_t pro_iq_render_rgb8(const ProIqFrame *frame, uint8_t lift, ProIqGrid *grid) {
    if (!frame) return 0;
    const ProIqFrame f = *frame;
    uint32_t w = f.width, h = f.height;
    if (!f.src || !f.dst || w < 16 || h < 12 || w > 16384 || h > 16384 ||
        f.pitch < 3*w || f.pitch > UINT32_MAX/h) return 0;
    uint32_t n = (h-1)*f.pitch + 3*w;
    if (f.src_bytes < n || f.dst_bytes < n || overlap(f.src,n,f.dst,n) ||
        (f.skin && (f.skin_bytes < w*h || overlap(f.skin,w*h,f.dst,n)))) return 0;
    if (lift) {
        if (!grid || overlap(grid,sizeof(*grid),f.src,n) || overlap(grid,sizeof(*grid),f.dst,n) ||
            (f.skin && overlap(grid,sizeof(*grid),f.skin,w*h))) return 0;
        measure(&f, lift, grid);
    }
    if (!lift && !f.skin) {
        for (unsigned y = 0; y < h; ++y) {
            unsigned start = y*f.pitch;
            for (unsigned i = 0; i < 3*w; ++i) f.dst[start+i] = f.src[start+i];
        }
        return w*h;
    }
    enum { STRIP = 128 };
    uint8_t a[STRIP], b[STRIP];
    for (unsigned left = 0; left < w; left += STRIP) {
        unsigned count = w-left < STRIP ? w-left : STRIP;
        uint8_t *top = a, *bottom = b;
        unsigned prior = 12;
        for (unsigned y = 0; y < h; ++y) {
            unsigned v = lift ? coord(y,h,12) : 0;
            if (lift && prior != v>>8) {
                unsigned j = v>>8;
                if (j == prior+1) {
                    uint8_t *tmp = top;
                    top = bottom;
                    bottom = tmp;
                } else {
                    horizontal(grid->lift[j], left, count, w, top);
                }
                horizontal(grid->lift[j < 11 ? j+1 : j], left, count, w, bottom);
                prior = j;
            }
            for (unsigned k = 0; k < count; ++k) {
                unsigned x = left+k, off = y*f.pitch + 3*x;
                uint8_t *p = f.dst + off;
                if (f.skin && x && y && x+1 < w && y+1 < h && f.skin[y*w+x])
                    soften(&f,x,y,p);
                else
                    for (unsigned c = 0; c < 3; ++c) p[c] = f.src[off+c];
                if (lift) {
                    unsigned g = mix(top[k],bottom[k],v&255);
                    unsigned headroom = 255 - maximum(p[0],p[1],p[2]);
                    for (unsigned c = 0; c < 3; ++c)
                        p[c] += (p[c]*headroom*g + 32768u) >> 16;
                }
            }
        }
    }
    return w*h;
}

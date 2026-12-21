/* SPDX-License-Identifier: GPL-3.0-only
 * Fixed 80x80 context head for offline benchmarking. The packer supplies
 * trusted parameters in layer order. No model loading from the camera.
 */
#include <stdint.h>

static inline int dot2(unsigned x, unsigned w, int a) {
#if defined(__arm__) && defined(__ARM_FEATURE_DSP)
    return __builtin_arm_smlad(x, w, a);
#else
    return a + (int16_t)x * (int16_t)w + (int16_t)(x>>16) * (int16_t)(w>>16);
#endif
}

static inline uint8_t quant(int sum, int multiplier, int zero) {
    int64_t prod = (int64_t)sum * multiplier;
    int v = (int)((prod + (1LL<<30) - 1 + ((prod >> 31)&1)) >> 31) + zero;
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

static inline __attribute__((always_inline)) const int32_t *conv(const uint8_t *src, uint8_t *dst, const int32_t *params,
                           int n, int height, int ci, int co, int kernel, int stride, int zero) {
    int width = (ci*kernel*kernel+1)&~1;
    int groups = (co+3)/4;
    const int32_t *bias = params, *mult = params+co;
    const uint32_t *weights = (const uint32_t *)(params+2*co);
    int pad = ci == 3 ? 128 : 0;
    uint32_t patch[144];
    for (int y = 0; y < height; y += stride) {
        for (int x = 0; x < n; x += stride) {
            uint16_t samples[288];
            int p = 0;
            for (int i = 0; i < kernel; ++i) {
                int r = y+i-kernel/2;
                for (int j = 0; j < kernel; ++j) {
                    int c = x+j-kernel/2;
                    if ((unsigned)r < (unsigned)height && (unsigned)c < (unsigned)n) {
                        const uint8_t *line = src+(r*n+c)*ci;
                        for (int k = 0; k < ci; ++k) samples[p++] = line[k];
                    } else {
                        for (int k = 0; k < ci; ++k) samples[p++] = pad;
                    }
                }
            }
            if (p < width) samples[p] = 0;
            for (int k = 0; k < width/2; ++k)
                patch[k] = samples[2*k] | ((uint32_t)samples[2*k+1]<<16);
            const uint32_t *w = weights;
            for (int out = 0; out < co; out += 4) {
                int a = bias[out], b = bias[out+1], c = 0, d = 0;
                if (co > 2) { c = bias[out+2]; d = bias[out+3]; }
                #pragma clang loop unroll_count(4)
                for (int k = 0; k < width/2; ++k) {
#ifdef SCALAR
                    int u = samples[2*k], v = samples[2*k+1];
                    #define PAIR(t) (u*(int16_t)w[t] + v*(int16_t)(w[t]>>16))
                    a += PAIR(0); b += PAIR(1); c += PAIR(2); d += PAIR(3);
                    #undef PAIR
#else
                    unsigned v = patch[k];
                    a = dot2(v, w[0], a); b = dot2(v, w[1], b);
                    c = dot2(v, w[2], c); d = dot2(v, w[3], d);
#endif
                    w += 4;
                }
                *dst++ = quant(a, mult[out], zero);
                *dst++ = quant(b, mult[out+1], zero);
                if (co > 2) {
                    *dst++ = quant(c, mult[out+2], zero);
                    *dst++ = quant(d, mult[out+3], zero);
                }
            }
        }
    }
    return params+2*co+2*width*groups;
}

#ifdef FLIGHT_WIDTH
/* Luma and two signed differences encoded with offset 128. Output is
 * 36x64x8 (last three lanes ignored), scale 1/16 and zero point 128.
 * Scratch holds one half-width and one quarter-width feature map. */
void flight_run(const uint8_t *in, uint8_t *arena, const int32_t *p, uint8_t *out) {
    enum { W = FLIGHT_WIDTH };
    uint8_t *a = arena, *b = arena+128*72*(W/2);
    p = conv(in, a, p, 256, 144, 3, W/2, 3, 2, 0);
    p = conv(a, b, p, 128, 72, W/2, W, 3, 2, 0);
    p = conv(b, a, p, 64, 36, W, W, 3, 1, 0);
    p = conv(a, b, p, 64, 36, W, W, 3, 1, 0);
    p = conv(b, a, p, 64, 36, W, W, 3, 1, 0);
    conv(a, out, p, 64, 36, W, 8, 1, 1, 128);
}
#else
/* Input 19,200 bytes HWC RGB UINT8. Output 800 bytes HWC with zero 128 and scale 1/8.
 * Arena 48,000 bytes, naturally aligned. Branch data and scratch do not overlap. */
void eye_run(const uint8_t *in, uint8_t *arena, const int32_t *p, uint8_t *out) {
    uint8_t *a = arena, *b = a+19200, *fine = b+19200;
    p = conv(in, a, p, 80, 80, 3, 12, 3, 2, 0);
    p = conv(a, b, p, 40, 40, 12, 20, 3, 2, 0);
    p = conv(b, a, p, 20, 20, 20, 24, 3, 1, 0);
    p = conv(a, fine, p, 20, 20, 24, 24, 3, 1, 0);
    p = conv(fine, a, p, 20, 20, 24, 32, 3, 2, 0);
    p = conv(a, b, p, 10, 10, 32, 32, 3, 1, 0);
    p = conv(b, a, p, 10, 10, 32, 32, 3, 1, 0);
    p = conv(a, b, p, 10, 10, 32, 24, 1, 1, 0);
    const uint8_t *parity = (const uint8_t *)p;
    p += 1024;
    for (int y = 0; y < 20; ++y)
        for (int x = 0; x < 20; ++x)
            for (int c = 0; c < 24; ++c) {
                int u = (y*20+x)*24+c;
                int v = fine[u], w = b[((y/2)*10+x/2)*24+c];
                int sum = v+w;
                /* Odd sums sit on the rounding boundary. Match FP32 rescaling
                 * with one precomputed bit for each possible odd pair. */
                int bit = (v<<7) + (w>>1);
                a[u] = (uint8_t)((sum>>1)+((sum&1) & (parity[bit>>3]>>(bit&7))));
            }
    p = conv(a, b, p, 20, 20, 24, 24, 3, 1, 0);
    conv(b, out, p, 20, 20, 24, 2, 1, 1, 128);
}
#endif

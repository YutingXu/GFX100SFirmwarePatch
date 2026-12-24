/* SPDX-License-Identifier: GPL-2.0-only
 * Host oracle for the private FR10 and single-strip DNG trials. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pro_trial.h"
#include "pro_trial_codec.h"
#include "pro_video_modes_accel.h"

static unsigned little32(const uint8_t *p) {
    return p[0] + 256u*p[1] + 65536u*p[2] + 16777216u*p[3];
}

/* A bit cursor independent of the codec's shift register. A prefix is a
 * run of ones terminated by zero, except that exactly 12 ones announce
 * an 11-bit literal with no terminator. There is no row alignment. */
typedef struct {
    const uint8_t *p;
    unsigned index, bound;
} Cursor;

static unsigned bit(Cursor *c) {
    assert(c->index < c->bound);
    unsigned i = c->index++;
    return (c->p[i/8] & (128u >> (i%8))) != 0;
}

static void compare_bits(Cursor *c, unsigned value, unsigned n) {
    while (n) assert(bit(c) == ((value >> --n) & 1u));
}

/* Independently encode each residual to bits and compare against every
 * bit of the supplied stream. The prior pixel at x-2 is the same Bayer
 * phase. Both scale estimates start over at the left edge of every row. */
static unsigned reference(const uint8_t *bytes, unsigned n,
                          const uint16_t *src, unsigned w, unsigned h) {
    assert(n > 16 && !memcmp(bytes,"FR10",4));
    assert(little32(bytes+4) == w + 65536u*h);
    assert(little32(bytes+8) == n-16 && little32(bytes+12) == 0);
    Cursor c = {bytes+16,0,8*(n-16)};
    unsigned escaped = 0;
    for (unsigned y = 0; y < h; ++y) {
        unsigned scale[2] = {32,32};
        const uint16_t *row = src + y*w;
        for (unsigned x = 0; x < w; ++x) {
            unsigned *a = scale + x%2;
            unsigned k = 0;
            while (k < 8 && *a >= (16u << k)) ++k;
            int change = row[x] - (x < 2 ? 512 : row[x-2]);
            unsigned residual = 2u*(unsigned)abs(change) - (change < 0);
            unsigned divisor = 1u << k, quotient = residual/divisor;
            unsigned literal = quotient >= 12;
            for (unsigned j = 0; j < (literal ? 12 : quotient); ++j)
                assert(bit(&c) == 1);
            if (literal) {
                ++escaped;
                compare_bits(&c,residual,11);
            } else {
                assert(!bit(&c));
                compare_bits(&c,residual%divisor,k);
            }
            *a = (7u*(*a)+7)/8 + residual;
        }
    }
    assert(c.bound-c.index < 8);
    while (c.index < c.bound) assert(!bit(&c));
    return escaped;
}

static unsigned round_trip(const uint16_t *pixels, unsigned w, unsigned h,
                           unsigned *escapes) {
    unsigned count = w*h, cap = 16 + (23*count+7)/8;
    uint8_t *guard = malloc(cap+2);
    uint16_t *out = malloc((count+2)*sizeof *out);
    assert(guard && out);
    guard[0] = guard[cap+1] = 0xa5;
    out[0] = out[count+1] = 0xbeef;
    uint8_t *data = guard+1;
    unsigned n = pro_raw10_dpcm_rice_compress(pixels,w,h,data,cap);
    assert(n > 16 && n <= cap && guard[0] == 0xa5 && guard[cap+1] == 0xa5);
    *escapes = reference(data,n,pixels,w,h);
    unsigned rw = 0, rh = 0;
    assert(pro_raw10_dpcm_rice_decompress(data,n,out+1,count,&rw,&rh) == count);
    assert(rw == w && rh == h && out[0] == 0xbeef && out[count+1] == 0xbeef);
    assert(!memcmp(out+1,pixels,count*sizeof *pixels));
    free(out);
    free(guard);
    return n;
}

static void complete_frame(unsigned w, unsigned h, int noise) {
    unsigned count = w*h, state = 0xc40e7b35u;
    uint16_t *pixels = malloc(count*sizeof *pixels);
    assert(pixels);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            /* Distinct phases. One track slopes slowly and the other has
             * frequent discontinuities. The noisy control changes both. */
            unsigned v = (x&1) ? 997-((5*y + 77*(x/23))%700) : (x/2+y)%300;
            pixels[y*w+x] = noise ? (state >> 22) : v;
        }
    }
    unsigned escapes, bytes = round_trip(pixels,w,h,&escapes);
    unsigned packed = count*10/8;
    if (noise) assert(bytes-16 > packed);
    else assert(bytes-16 < packed);
    printf("FR10 %ux%u %s, %u pixels, %u bytes with header, %u packed10 bytes, "
           "%u escapes, %.3f payload bits/pixel, zero mismatches\n",
           w,h,noise ? "noise":"pattern",count,bytes,packed,escapes,8.0*(bytes-16)/count);
    free(pixels);
}

static void quantization(void) {
    /* An explicit reduction outside FR10. The 10-bit codec rejects a
     * larger sample instead of silently discarding its two low bits. */
    uint16_t reduced[4096];
    unsigned lost = 0, worst = 0;
    for (unsigned i = 0; i < 4096; ++i) {
        reduced[i] = i/4;
        unsigned delta = i - 4*reduced[i];
        lost += delta != 0;
        if (delta > worst) worst = delta;
    }
    assert(lost == 3072 && worst == 3);
    unsigned escapes;
    round_trip(reduced,256,16,&escapes);
    printf("12 to 10 bit truncation changed %u/4096 integer codes, maximum error %u. "
           "FR10 preserved all reduced samples.\n",lost,worst);
}

static void malformed(void) {
    static const uint8_t zero[17] = {'F','R','1','0',2,0,1,0,1,0,0,0,0,0,0,0,0};
    uint8_t bytes[40];
    uint16_t decoded[4] = {0}, pair[] = {512,512};
    uint16_t boundary[] = {534,488,536,487}; /* Folded 44,47 then 48,49. */
    unsigned escapes;
    assert(round_trip(boundary,2,2,&escapes) == 26 && escapes == 2);
    assert(pro_raw10_dpcm_rice_compress(pair,2,1,bytes,17) == sizeof zero);
    assert(!memcmp(bytes,zero,sizeof zero));
    assert(pro_raw10_dpcm_rice_decompress(zero,17,decoded,2,NULL,NULL) == 2);
    assert(!memcmp(decoded,pair,sizeof pair));
    /* A changed residual can still be a legal code. The layout has no
     * per-frame integrity field, so length validation alone cannot catch it. */
    bytes[16] = 0x40;
    assert(pro_raw10_dpcm_rice_decompress(bytes,17,decoded,2,NULL,NULL) == 2);
    assert(decoded[0] == 513 && decoded[1] == 512);
    puts("A valid FR10 residual substitution changed one sample without a syntax error");
    assert(!pro_raw10_dpcm_rice_decompress(NULL,17,decoded,2,NULL,NULL));
    assert(!pro_raw10_dpcm_rice_decompress(zero,17,NULL,2,NULL,NULL));
    assert(!pro_raw10_dpcm_rice_decompress(zero,17,decoded,1,NULL,NULL));
    assert(!pro_raw10_dpcm_rice_compress(NULL,2,1,bytes,17));
    assert(!pro_raw10_dpcm_rice_compress(pair,2,1,NULL,17));
    assert(!pro_raw10_dpcm_rice_compress(pair,2,1,bytes,16));
    assert(!pro_raw10_dpcm_rice_compress(pair,0,1,bytes,17));
    assert(!pro_raw10_dpcm_rice_compress(pair,1,2,bytes,17));
    assert(!pro_raw10_dpcm_rice_compress(pair,2,0,bytes,17));
    assert(!pro_raw10_dpcm_rice_compress(pair,8194,1,bytes,17));
    assert(!pro_raw10_dpcm_rice_compress(pair,2,8193,bytes,17));
    pair[1] = 1024;
    assert(!pro_raw10_dpcm_rice_compress(pair,2,1,bytes,17));
    assert(little32(bytes) != PRO_RAW10_MAGIC);
    for (unsigned i = 0; i < sizeof zero; ++i) {
        memcpy(bytes,zero,sizeof zero);
        bytes[i] ^= 1;
        uint32_t w = 997, h = 991;
        assert(!pro_raw10_dpcm_rice_decompress(bytes,17,decoded,2,&w,&h));
        assert(w == 997 && h == 991);
    }
    memset(bytes,0,sizeof bytes);
    memcpy(bytes,zero,17);
    bytes[8] = 2;
    assert(!pro_raw10_dpcm_rice_decompress(bytes,18,decoded,2,NULL,NULL));
    bytes[8] = 1;
    bytes[16] = 0xff;
    assert(!pro_raw10_dpcm_rice_decompress(bytes,17,decoded,2,NULL,NULL));
    bytes[8] = 4;
    bytes[17] = 0xf0; /* Noncanonical escape for residual zero. */
    assert(!pro_raw10_dpcm_rice_decompress(bytes,20,decoded,2,NULL,NULL));
    bytes[17] = 0xf8; /* Delta +512 would reconstruct sample 1024. */
    assert(!pro_raw10_dpcm_rice_decompress(bytes,20,decoded,2,NULL,NULL));
    unsigned n = pro_raw10_dpcm_rice_compress(boundary,2,2,bytes,sizeof bytes);
    assert(n == 26);
    for (unsigned len = 0; len < n; ++len) {
        assert(!pro_raw10_dpcm_rice_decompress(bytes,len,decoded,4,NULL,NULL));
        uint8_t short_buffer[40];
        memset(short_buffer,0xcc,sizeof short_buffer);
        assert(!pro_raw10_dpcm_rice_compress(boundary,2,2,short_buffer,len));
        assert(short_buffer[len] == 0xcc);
        if (len > 16) {
            bytes[8] = len-16;
            assert(!pro_raw10_dpcm_rice_decompress(bytes,len,decoded,4,NULL,NULL));
            bytes[8] = n-16;
        }
    }
}

typedef struct {
    uint8_t buffer[416];
    unsigned n, calls, reject;
} Header;

static int collect(void *ctx, const void *block, unsigned n) {
    Header *h = ctx;
    if (++h->calls == h->reject) return 0;
    assert(h->n+n <= sizeof h->buffer);
    memcpy(h->buffer+h->n,block,n);
    h->n += n;
    return 1;
}

static void dng_header(void) {
    Header h = {0};
    assert(!pro_dng12_header(3,4,collect,&h));
    assert(!pro_dng12_header(4,3,collect,&h));
    assert(!pro_dng12_header(4,0,collect,&h));
    assert(!pro_dng12_header(0,4,collect,&h));
    assert(!pro_dng12_header(65536,65536,collect,&h));
    assert(!pro_dng12_header(4,4,NULL,NULL));
    assert(!h.calls && pro_dng12_header(3840,2160,collect,&h) == 416 && h.n == 416);
    assert(!memcmp(h.buffer,"II*\0",4) && little32(h.buffer+4) == 8);
    const unsigned tags[][2] = {
        {256,3840},{257,2160},{258,12},{259,1},{262,32803},{273,416},
        {279,12441600},{33422,0x02010100},{50714,0},{50717,4095}
    };
    for (unsigned t = 0; t < sizeof tags/sizeof tags[0]; ++t) {
        unsigned hits = 0;
        for (unsigned j = 0; j < 24; ++j) {
            uint8_t *e = h.buffer+10+j*12;
            if ((little32(e)&65535) == tags[t][0]) {
                assert(little32(e+8) == tags[t][1]);
                ++hits;
            }
        }
        assert(hits == 1);
    }
    for (unsigned i = 1; i <= h.calls; ++i) {
        Header failure = {.reject=i};
        assert(!pro_dng12_header(3840,2160,collect,&failure));
        assert(failure.calls == i && failure.n < sizeof failure.buffer);
    }
    printf("DNG12 header validated and all %u sink failures propagated\n",h.calls);
}

int main(void) {
    static const uint32_t expected[8][8] = {
        {32,0,64,32,1}, {32,0,24,32,1}, {1,464,32,5282424,0,0,555,5315235},
        {3,1392,96,5282424,5347602,5420194,1662,15873454},
        {1920,60,3853,1920,60}, {3840,24,7711,3840,120},
        {32,0,64,1,1,1}, {32,0,64,1,1,1}
    };
    uint32_t d[10];
    assert(!pro_trial_codec(1,NULL) && !pro_trial_codec(0,d) && !pro_trial_codec(9,d));
    for (unsigned i = 1; i <= 8; ++i) {
        memset(d,0,sizeof d);
        d[0] = d[9] = 0xdede;
        assert(pro_trial_codec(i,d+1) == 1);
        assert(d[0] == 0xdede && d[9] == d[0]);
        assert(!memcmp(d+1,expected[i-1],sizeof expected[0]));
        printf("codec %u",i);
        for (unsigned j = 1; j <= 8; ++j) printf(" %08x",d[j]);
        putchar('\n');
    }
    dng_header();
    malformed();
    quantization();
    complete_frame(1920,1080,0);
    complete_frame(1920,1080,1);
    complete_frame(3840,2160,0);
    complete_frame(3840,2160,1);
}

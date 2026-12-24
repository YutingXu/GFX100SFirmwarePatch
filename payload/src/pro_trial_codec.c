/* SPDX-License-Identifier: GPL-2.0-only
 * Scalar FR10 compatible with the project's two-phase Rice format.
 * No cache maintenance or recorder globals. All buffers are disjoint.
 * A zero result invalidates the entire output including any written prefix. */
#include "pro_trial_codec.h"
#include "pro_video_modes_accel.h"
#include "pro_trial.h"

static unsigned get32(const uint8_t *p) {
    return p[0] | ((unsigned)p[1]<<8) | ((unsigned)p[2]<<16) | ((unsigned)p[3]<<24);
}
static void put32(uint8_t *p, unsigned v) {
    for (unsigned i=0;i<4;++i) p[i]=(uint8_t)(v>>(i*8));
}
static unsigned order(unsigned acc) {
    unsigned k=31u-__builtin_clz((acc>>3)|1u);
    return k>8 ? 8 : k;
}
static int valid(unsigned w,unsigned h) {
    return w && h && !(w&1u) && w<=8192 && h<=8192;
}

uint32_t pro_raw10_dpcm_rice_compress(const uint16_t *src, uint32_t w, uint32_t h,
                                       uint8_t *out, uint32_t cap) {
    if (!src || !out || !valid(w,h) || cap<=16) return 0;
    unsigned used=16,bits=0,n=0;
    put32(out,0);
    for (unsigned y=0;y<h;++y) {
        int prev[2]={512,512};
        unsigned acc[2]={32,32};
        for (unsigned x=0;x<w;++x) {
            int sample=*src++;
            if (sample>1023) return 0;
            unsigned i=x&1, k=order(acc[i]);
            int delta=sample-prev[i];
            unsigned u=(unsigned)(delta<0 ? -2*delta-1 : 2*delta);
            acc[i]+=u-(acc[i]>>3);
            prev[i]=sample;
            unsigned q=u>>k, len, code;
            if (q<12) {
                len=q+1+k;
                code=(((1u<<q)-1)<<(k+1)) | (u&((1u<<k)-1));
            } else {
                len=23;
                code=(4095u<<11)|u;
            }
            bits=(bits<<len)|code;
            n+=len;
            while (n>=8) {
                if (used>=cap) return 0;
                n-=8;
                out[used++]=(uint8_t)(bits>>n);
            }
        }
    }
    if (n) {
        if (used>=cap) return 0;
        out[used++]=(uint8_t)(bits<<(8-n));
    }
    put32(out,PRO_RAW10_MAGIC);
    put32(out+4,w|(h<<16));
    put32(out+8,used-16);
    put32(out+12,0);
    return used;
}

uint32_t pro_raw10_dpcm_rice_decompress(const uint8_t *src, uint32_t n,
        uint16_t *dst, uint32_t cap, uint32_t *width, uint32_t *height) {
    if (!src || n<=16 || !dst || get32(src)!=PRO_RAW10_MAGIC ||
        get32(src+8)!=n-16 || get32(src+12)) return 0;
    unsigned wh=get32(src+4), w=wh&65535u,h=wh>>16;
    if (!valid(w,h) || w*h>cap) return 0;
    unsigned off=16, bits=0, left=0;
    for (unsigned y=0;y<h;++y) {
        int prev[2]={512,512};
        unsigned acc[2]={32,32};
        for (unsigned x=0;x<w;++x) {
            unsigned i=x&1, k=order(acc[i]);
            while (left<23 && off<n) {
                bits=(bits<<8)|src[off++];
                left+=8;
            }
            unsigned q=0;
            while (q<12) {
                if (!left) return 0;
                if (!((bits>>--left)&1)) break;
                ++q;
            }
            unsigned len=q==12?11:k;
            if (left<len) return 0;
            left-=len;
            unsigned u=(bits>>left)&((1u<<len)-1);
            if (q<12) u+=q<<k;
            else if ((u>>k)<12) return 0;
            prev[i]+=(u&1) ? -(int)(u/2)-1 : (int)(u/2);
            if ((unsigned)prev[i]>1023) return 0;
            acc[i]+=u-(acc[i]>>3);
            *dst++=(uint16_t)prev[i];
        }
    }
    if (off!=n || left>=8 || (bits&((1u<<left)-1))) return 0;
    if (width) *width=w;
    if (height) *height=h;
    return w*h;
}

static int feed(void *ctx,const void *block,unsigned n) {
    unsigned *d=ctx;
    const uint8_t *p=block;
    while (n--) d[1]+=++d[0] * *p++;
    return 1;
}
static __attribute__((noinline)) unsigned dng(unsigned count,unsigned *d) {
    uint16_t tile[32], restored[8];
    uint8_t packed[12];
    for (unsigned f=0;f<count;++f) {
        unsigned ck[2]={0,0};
        if (pro_dng12_header(8,4,feed,ck)!=416) return 0;
        for (unsigned y=0;y<4;++y) {
            uint16_t *row=tile+8*y;
            for (unsigned x=0;x<8;++x) row[x]=(x*585+y*997+f*311)&4095;
            if (pro_raw12_pack_row(row,8,packed,12)!=12 ||
                pro_raw12_unpack_row(packed,12,restored,8)!=8) return 0;
            for (unsigned x=0;x<8;++x) if (row[x]!=restored[x]) return 0;
            feed(ck,packed,12);
        }
        if (ck[0]!=464 || !ck[1] || (f && ck[1]==d[f+2])) return 0;
        d[0]++;
        d[1]+=ck[0];
        d[2]+=32;
        d[3+f]=ck[1];
        /* Stage a second representation with a 12-bit SOF3 strip.
         * Backfill the TIFF header after the byte count becomes known. */
        static const unsigned golden[]={5315235,5312993,5245226};
        ck[0]=ck[1]=0;
        unsigned n=pro_ljpeg12_strip(tile,32,8,4,8,feed,ck);
        if (n!=139-f || pro_ljpeg12_header(8,4,n,feed,ck)!=416 ||
            ck[0]!=416+n || ck[1]!=golden[f]) return 0;
        d[6]+=ck[0];
        d[7]+=ck[1];
    }
    return 1;
}

/* Limit the interactive workload to 32-sample packets. The host test
 * uses continuous predictors across each complete 1920 or 3840 row. */
uint32_t pro_trial_codec(uint32_t opt,uint32_t *d) {
    if (!d || !opt || opt>8) return 0;
    if (opt==3 || opt==4) return dng(opt==3 ? 1 : 3,d);
    uint16_t px[32];
    uint8_t payload[108];
    unsigned pixels=opt==5 ? 1920 : opt==6 ? 3840 : 32;
    d[0]=pixels;
    d[1]=opt==5?60:opt==6?24:0;
    for (unsigned off=0;off<pixels;off+=32) {
        for (unsigned x=0;x<32;++x)
            px[x]=opt==2 ? 512 : ((x+off)*37+((x&2)?1023:0))&1023;
        unsigned used=pro_raw10_dpcm_rice_compress(px,16,2,payload,sizeof payload);
        if (used<=16 || used>sizeof payload || get32(payload+8)!=used-16) return 0;
        d[2]+=used;
        if (opt==7) {
            d[3]=!pro_raw10_dpcm_rice_decompress(payload,used-1,px,32,0,0);
            put32(payload+8,used-17);
            d[4]=!pro_raw10_dpcm_rice_decompress(payload,used-1,px,32,0,0);
            d[5]=!pro_raw10_dpcm_rice_compress(px,16,2,payload,17);
            return d[3] && d[4] && d[5];
        }
        if (opt==8) {
            d[3]=!pro_raw10_dpcm_rice_decompress(payload,used,px,31,0,0);
            px[31]=1024;
            d[4]=!pro_raw10_dpcm_rice_compress(px,16,2,payload,sizeof payload);
            d[5]=!pro_raw10_dpcm_rice_compress(px,15,2,payload,sizeof payload);
            return d[3] && d[4] && d[5];
        }
        if (opt==2) {
            /* A zero residual stream has no set payload bits. */
            for (unsigned i=16;i<used;++i) if (payload[i]) return 0;
        }
        for (unsigned x=0;x<32;++x) px[x]=65535;
        unsigned w,h;
        if (pro_raw10_dpcm_rice_decompress(payload,used,px,32,&w,&h)!=32 || w!=16 || h!=2) return 0;
        for (unsigned x=0;x<32;++x) {
            unsigned expect=opt==2 ? 512 : ((x+off)*37+((x&2)?1023:0))&1023;
            if (px[x]!=expect) return 0;
            d[3]++;
        }
        d[4]++;
    }
    return d[3]==pixels;
}

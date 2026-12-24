/* SPDX-License-Identifier: GPL-2.0-only
 * ISO/IEC 10918-1 lossless sequential (SOF3), predictor 1. Each pair of
 * adjacent Bayer samples forms a two-component pixel. The previous pair
 * supplies the left neighbours, preserving phase away from the first pair.
 * No downshift, point transform, adaptive training or restart markers. */
#include "pro_trial_codec.h"

typedef struct {
    uint8_t data[96];
    unsigned used, total, bits, count;
    ProStackSink write;
    void *ctx;
} Entropy;

static int byte(Entropy *e, uint8_t value) {
    e->data[e->used++]=value;
    if (e->used==sizeof e->data) {
        if (!e->write(e->ctx,e->data,e->used)) return 0;
        e->total+=e->used;
        e->used=0;
    }
    return 1;
}
static int emit(Entropy *e, unsigned value, unsigned n) {
    e->bits=(e->bits<<n)|value;
    e->count+=n;
    while (e->count>=8) {
        e->count-=8;
        uint8_t b=(uint8_t)(e->bits>>e->count);
        if (!byte(e,b) || (b==255 && !byte(e,0))) return 0;
    }
    return 1;
}
unsigned pro_ljpeg12_strip(const uint16_t *raw, unsigned available, unsigned w,
                         unsigned h, unsigned stride, ProStackSink write, void *ctx) {
    /* Static canonical DC codebook, categories 0..12. Spare all-ones
     * code permits padding. Decoder sees the table before the scan. */
    static const uint8_t dht[]={
        0xff,0xd8, 0xff,0xc4,0,32,0,
        0,0,6,2,3,0,2,0,0,0,0,0,0,0,0,0,
        3,4,5,6,7,8,2,9,0,1,10,11,12
    };
    static const uint8_t codes[]={28,29,12,0,1,2,3,4,5,13,30,124,125};
    static const uint8_t sizes[]={ 5, 5, 4,3,3,3,3,3,3, 4, 5,  7,  7};
    if (!raw || !write || !w || !h || ((w|h)&1) || w>8192 || h>8192 ||
        stride<w || stride>available/h || stride>0x7fffffffu/h) return 0;
    const uint8_t frame[]={
        0xff,0xc3,0,14,12,(uint8_t)(h>>8),(uint8_t)h,(uint8_t)(w>>9),(uint8_t)(w/2),
        2,1,0x11,0,2,0x11,0,
        0xff,0xda,0,10,2,1,0,2,0,1,0,0
    };
    if (!write(ctx,dht,sizeof dht) || !write(ctx,frame,sizeof frame)) return 0;
    Entropy e;
    e.used=e.total=e.bits=e.count=0;
    e.write=write;
    e.ctx=ctx;
    for (unsigned y=0;y<h;++y) {
        const uint16_t *row=raw+y*stride;
        for (unsigned x=0;x<w;++x) {
            if (row[x]>4095) return 0;
            int pred=x>=2 ? row[x-2] : y ? (row-stride)[x] : 2048;
            int diff=(int)row[x]-pred;
            unsigned magnitude=(unsigned)(diff<0 ? -diff : diff);
            unsigned k=magnitude ? 32u-__builtin_clz(magnitude) : 0;
            unsigned extra=diff<0 ? (1u<<k)-1-magnitude : magnitude;
            if (!emit(&e,((unsigned)codes[k]<<k)|extra,sizes[k]+k)) return 0;
        }
    }
    if (e.count && !emit(&e,(1u<<(8-e.count))-1,8-e.count)) return 0;
    if (!byte(&e,255) || !byte(&e,0xd9) || (e.used && !write(ctx,e.data,e.used))) return 0;
    return sizeof dht+sizeof frame+e.total+e.used;
}

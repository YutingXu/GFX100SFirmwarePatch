/* SPDX-License-Identifier: GPL-2.0-only
 * GFX100S 2.13. Passive, test builds only. The stock movie task publishes
 * a 48-byte descriptor at a fixed address. Copy metadata, never pixels.
 * No pointer, including the candidate CPU mapping, is dereferenced.
 * The observed menu setting cannot establish negotiation or sample depth. */
#include <stdint.h>
typedef uint32_t word;
typedef struct {
    word samples, changes, slots, unmatched;
    word width, height, fps100, request;
    word source_va, start_lo, start_hi, base_lo, base_hi;
    word span, pitch, row_bytes, rows, tag, notice_pitch, notice_span;
} RawBucket;
typedef struct {
    word seq, version, invalid, unstable;
    RawBucket mode[3];  /* Indexed by eModeHdmiRawOut. */
    word last_route[3]; /* eFlogOut, meaningful only for a nonempty bucket. */
} RawWatch;
_Static_assert(sizeof(RawBucket)==80 && sizeof(RawWatch)==268,"desktop raw_watch v3 ABI");
RawWatch g_pro_raw_watch_v3;

#define RAM8(a) (*(volatile const uint8_t *)(uintptr_t)(a))
#define RAM32(a) (*(volatile const word *)(uintptr_t)(a))
enum { REC=0x02f3bdec, SESSION=0x02fa30c8, POOL=0x02fecd64,
       INPUT=0x01c9843c, RAW=0x02a1d1e0, CFG=0x02f3c88c,
       REQUEST=0x035059e4, NOTICE=0x02f3cdc8 };
static int recording(void) {
    return RAM32(REC)==0x02f3bdf0 && RAM8(POOL)==6 && RAM32(SESSION)==0x78fc6000;
}
static word settings(void) {
    /* 0x01161a24 stores eFlogOut, 0x01161aa8 stores eModeHdmiRawOut.
     * Read both in one aligned load and recheck after the metadata copy. */
    return *(volatile const uint16_t *)(uintptr_t)INPUT;
}
void pro_raw_observe(void) {
    if (!recording()) return;
    RawWatch *s=&g_pro_raw_watch_v3;
    word seq=__atomic_load_n(&s->seq,__ATOMIC_RELAXED);
    if ((seq&1u) || !__atomic_compare_exchange_n(&s->seq,&seq,seq+1,0,
            __ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) return;
    s->version=3;
    word setting=settings(), route=setting&255u, mode=setting>>8;
    /* The eleven 2.13 routes use 0..4 with HDMI RAW off and 5..7
     * with either RAW output setting. Ignore intermediate combinations. */
    if (mode>2 || (mode ? route<5 || route>7 : route>4)) {
        ++s->invalid;
        goto done;
    }
    word a[11], wh=RAM32(CFG), fps=RAM32(CFG+4)&65535, req=RAM8(REQUEST);
    for (word i=0;i<11;++i) a[i]=RAM32(RAW+4*i);
    word mask=0, pitch=0, span=0;
    if (a[2] || a[3]) {
        for (word i=0;i<10;++i) {
            /* Only the ten fixed notice records are sampled. */
            word p=NOTICE+i*0x7fe0;
            if (RAM32(p)!=i || RAM32(p+8)!=a[2] || RAM32(p+12)!=a[3]) continue;
            pitch=RAM32(p+24);
            span=RAM32(p+28);
            if (RAM32(p+8)!=a[2] || RAM32(p+12)!=a[3] ||
                RAM32(p+24)!=pitch || RAM32(p+28)!=span) goto torn;
            mask=1u<<i;
            break;
        }
    }
    for (word i=0;i<11;++i) if (a[i]!=RAM32(RAW+4*i)) goto torn;
    if (!recording() || setting!=settings() || wh!=RAM32(CFG) ||
        fps!=(RAM32(CFG+4)&65535) || req!=RAM8(REQUEST)) goto torn;
    s->last_route[mode]=route;
    RawBucket *b=&s->mode[mode];
    if (b->samples && (b->start_lo!=a[2] || b->start_hi!=a[3])) ++b->changes;
    ++b->samples;
    b->slots|=mask;
    if (!mask) ++b->unmatched;
    b->width=wh&65535;
    b->height=wh>>16;
    b->fps100=fps;
    b->request=req;
    b->source_va=a[1];
    b->start_lo=a[2]; b->start_hi=a[3];
    b->base_lo=a[4]; b->base_hi=a[5];
    b->span=a[6]; b->pitch=a[7]; b->row_bytes=a[8]; b->rows=a[9]; b->tag=a[10];
    b->notice_pitch=pitch; b->notice_span=span;
    goto done;
torn:
    ++s->unstable;
done:
    __atomic_store_n(&s->seq,seq+2,__ATOMIC_RELEASE);
}

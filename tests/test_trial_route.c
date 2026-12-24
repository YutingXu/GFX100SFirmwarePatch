/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pro_raw_route.h"

uint32_t pro_trial_route(uint32_t option, uint32_t *detail);

typedef struct {
    uint8_t *stage;
    uint32_t dest, id, cap, pos, count, commits, discards, short_writes;
    uint32_t revoke, refuse, block, overshoot, discard_failure;
    ProRawRoute *nested;
    uint32_t *generation;
} TestSink;

static uint32_t push(void *ctx, uint32_t dest, uint32_t id, uint32_t off,
                     const uint8_t *src, uint32_t n) {
    TestSink *t = ctx;
    assert(dest == t->dest && id == t->id && off == t->pos);
    assert(n && off < t->cap && n <= t->cap-off && n <= 4093);
    if (t->nested) {
        assert(pro_raw_route(t->nested,NULL,NULL) == PRO_ROUTE_BUSY);
        t->nested = NULL;
    }
    if (t->overshoot) return n+1;
    if (t->block && off) return 0;
    if (t->revoke) __atomic_add_fetch(t->generation,1,__ATOMIC_RELEASE);
    if (t->count++ % 5 == 0 && n > 1) {
        ++t->short_writes;
        n = n/2;
    }
    memcpy(t->stage + off, src, n);
    t->pos += n;
    return n;
}

static uint32_t close_frame(void *ctx, uint32_t id, uint32_t n) {
    TestSink *t = ctx;
    assert(id == t->id);
    if (n) {
        assert(t->pos == n && n == t->cap);
        if (t->refuse) return 0;
        ++t->commits;
    } else {
        if (t->discard_failure) return 0;
        ++t->discards;
    }
    t->pos = 0;
    return 1;
}

static void frames(uint16_t width, uint16_t height) {
    unsigned row = 3u*(width/2), size = row*height;
    unsigned pstride = row+11, ustride = 2*width+17;
    uint8_t *ref = malloc(size), *packed = malloc(pstride*height);
    uint8_t *unpacked = malloc(ustride*height), *output = malloc(size+2);
    assert(ref && packed && unpacked && output);
    memset(packed,0x5a,pstride*height);
    memset(unpacked,0xa5,ustride*height);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned i = 0; i < width/2u; ++i) {
            unsigned pattern = (0x91347u*(i+y*width/2u) ^ (y*3511u)) & 0xffffffu;
            unsigned px[] = {pattern >> 12, pattern & 4095};
            for (unsigned k = 0; k < 2; ++k) {
                unpacked[y*ustride+4*i+2*k] = px[k];
                unpacked[y*ustride+4*i+2*k+1] = px[k] >> 8;
            }
            for (unsigned k = 0; k < 3; ++k)
                ref[y*row+3*i+k] = (uint8_t)(pattern >> (16-8*k));
        }
        memcpy(packed+y*pstride,ref+y*row,row);
    }
    for (unsigned dest = 1; dest <= 3; ++dest) {
        ProRawRoute r = {.next=UINT32_MAX};
        uint32_t gen = 23;
        TestSink t = {.stage=output+1,.dest=dest,.cap=size,.nested=&r,.generation=&gen};
        ProRouteSink s = {&t,push,close_frame,dest,size,4093};
        for (uint8_t kind = 1; kind <= 2; ++kind) {
            unsigned stride = kind == 1 ? pstride : ustride;
            t.id = r.next;
            ProRouteFrame f = {kind == 1 ? packed : unpacked,&gen,gen,t.id,
                               stride,stride*height,width,height,kind};
            memset(output,0xcc,size+2);
            unsigned shorts = t.short_writes;
            assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_OK);
            assert(!r.busy && !r.fault && !r.failed && !t.pos && !t.discards);
            assert(t.commits == kind && r.frames == kind && r.next == kind-1u);
            assert(r.progress == size && r.bytes == kind*size && t.short_writes > shorts);
            assert(output[0] == 0xcc && output[size+1] == 0xcc);
            assert(!memcmp(output+1,ref,size));
            assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_ORDER && !r.calls);
            assert(r.bytes == kind*size && r.next == kind-1u && r.failed == 1);
            r.failed = 0;
            ++gen;
        }
        printf("%ux%u route %u verified %llu bytes over %u frames with %u short writes\n",
               width,height,dest,(unsigned long long)r.bytes,r.frames,t.short_writes);
    }
    free(ref);
    free(packed);
    free(unpacked);
    free(output);
}

static void failures(void) {
    uint32_t gen = 1;
    uint8_t pixels[16] = {0}, out[12];
    TestSink t = {.stage=out,.dest=1,.cap=12,.generation=&gen};
    ProRouteSink s = {&t,push,close_frame,1,12,4};
    ProRouteFrame f = {pixels,&gen,gen,0,8,16,4,2,PRO_ROUTE_LE16};
    ProRawRoute r = {0};
    assert(pro_raw_route(NULL,&f,&s) == PRO_ROUTE_BAD);
    assert(pro_raw_route(&r,NULL,&s) == PRO_ROUTE_BAD);
    assert(pro_raw_route(&r,&f,NULL) == PRO_ROUTE_BAD);
    ProRouteFrame q = f;
#define BAD_FRAME(field,v) do { q=f; q.field=(v); assert(pro_raw_route(&r,&q,&s)==PRO_ROUTE_BAD); } while(0)
    BAD_FRAME(data,NULL);
    BAD_FRAME(generation,NULL);
    BAD_FRAME(width,3);
    BAD_FRAME(height,1);
    BAD_FRAME(stride,7);
    BAD_FRAME(bytes,15);
    BAD_FRAME(bytes,17);
    BAD_FRAME(packing,3);
    BAD_FRAME(stride,UINT32_MAX);
#undef BAD_FRAME
    s.max_chunk = 0;
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_LIMIT);
    s.max_chunk = 4;
    r.bytes = UINT64_MAX-11;
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_LIMIT);
    r.bytes = 0;
    assert(!r.calls && !t.count && !t.discards);
    t.overshoot = 1;
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_IO && t.discards == 1);
    t.overshoot = 0;
    t.refuse = 1;
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_IO && t.discards == 2 && r.progress == 12);
    t.refuse = 0;
    t.revoke = 1;
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_LOST && t.discards == 3);
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_LOST && t.discards == 3 && !r.calls);
    t.revoke = 0;
    f.token = gen;
    t.block = 1;
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_BLOCKED && t.discards == 4);
    t.discard_failure = 1;
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_FAULT && r.fault);
    assert(pro_raw_route(&r,&f,&s) == PRO_ROUTE_FAULT && !r.calls);
    assert(!r.bytes && !r.next && !r.frames && !t.commits);
}

static void rates(void) {
    assert(!pro_route_payload(65534,65534));
    assert(!pro_route_rate(4096,2160,60000,0));
    assert(!pro_route_rate(4096,2160,0,1001));
    assert(!pro_route_rate(4096,2160,65535,1));
    const unsigned widths[] = {2,2880,3840,4096,11648,65534};
    for (unsigned i = 0; i < 6; ++i) {
        for (unsigned den = 1; den <= 65535; den += 163) {
            uint64_t rate = (3ull*widths[i]*2160/2*65535+den-1)/den;
            assert(pro_route_rate(widths[i],2160,65535,den) == (rate>UINT32_MAX ? 0 : rate));
        }
    }
}

int main(void) {
    uint32_t detail[10];
    assert(!pro_trial_route(1,NULL) && !pro_trial_route(0,detail) && !pro_trial_route(9,detail));
    for (unsigned i = 1; i <= 8; ++i) {
        memset(detail,0xa5,sizeof detail);
        assert(pro_trial_route(i,detail+1) == 1);
        assert(detail[0] == 0xa5a5a5a5 && detail[9] == detail[0]);
        printf("route %u",i);
        for (unsigned j = 1; j <= 8; ++j) printf(" %08x",detail[j]);
        putchar('\n');
    }
    failures();
    rates();
    frames(34,6);
    frames(3840,2160);
    frames(4096,2160);
    puts("RAW12 stream bytes, transaction boundaries, ownership and rate limits passed");
}

/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "pro_live_nd_owner.h"

enum { N=16*9 };
typedef struct {
    uint32_t prefix[14];
    ProRawBufDesc input;
    uint8_t rest[0xe91];
} Job;
_Static_assert(offsetof(Job,input)==0x38, "descriptor");
static Job job;
static ProNdOwner owner;
static uint16_t raw[N];
static uint32_t scratch[N], serial, released, pins, cleaned, terminal, returned, consumer_ok;
static ProNdCapture frame;

static uint32_t reserve(uint32_t count, ProLiveNdLease *lease, void *user) {
    assert(user==&job && !pins && serial==released);
    *lease=(ProLiveNdLease){scratch,gfx_pro_live_nd_scratch_words(32,9,count),32,9};
    terminal=cleaned=0;
    return ++serial;
}
static void flush(const void *p, uint32_t bytes, void *user) {
    assert(user==&job && p==raw && bytes==sizeof raw && pins==1 && !cleaned);
    ++cleaned;
}
static void release(uint32_t id, uint32_t reason, void *user) {
    assert(user==&job && id==serial && !pins && !terminal && released+1==serial);
    terminal=reason;
    ++released;
}
static void unpin(uint32_t id, uint32_t generation, uint32_t ok, void *user) {
    assert(id==serial && user==&job && pins && generation==frame.generation && ok==consumer_ok);
    ++returned;
    --pins;
}
static const ProNdAllocator allocator={{reserve,release,flush,&job},unpin};

static void prepare(unsigned count, unsigned i, uint32_t generation) {
    if (!i) assert(gfx_pro_lnd_dgo_arm_live_nd(count)==count);
    job.prefix[11]=1;
    job.input=(ProRawBufDesc){.meta0=1,.meta1=(uint32_t)(uintptr_t)raw,.pa_lo=0x89193980,
                              .pitch=32,.width_bytes=32,.height=9};
    ((uint8_t *)&job)[PRO_JOB_DEPTH_OFF]=0x7f;
    frame=(ProNdCapture){{&job,raw,N,0x89193980,0,serial,i,count,123,0,256,1},0,generation,1,1};
    for (unsigned k=0;k<N;k++) raw[k]=(uint16_t)(i+k*521);
}
static unsigned submit(void) {
    unsigned accepted=pro_nd_owner_handoff(&owner,&frame,&job,sizeof job);
    pins+=accepted;
    return accepted;
}
static void process(void) {
    assert(!gfx_pro_hook_recbf_compress_raw(&job,1,&job.input));
    assert(!pro_nd_owner_collect(&owner) && pins==1 && !terminal);
}
static void finish(unsigned good) {
    consumer_ok=good;
    memset(&job.input,0xcc,sizeof job.input); /* Stock replaced the descriptor. */
    assert(!pro_nd_owner_return(&owner,&job,frame.generation+1,good));
    assert(!pro_nd_owner_return(&owner,&owner,frame.generation,good));
    assert(pins && !terminal);
    assert(pro_nd_owner_return(&owner,&job,frame.generation,good));
    assert(!pro_nd_owner_return(&owner,&job,frame.generation,good) && !pins);
}

int main(void) {
    gfx_pro_lnd_dgo_init();
    assert(!pro_nd_owner_bind(&owner,NULL));
    assert(pro_nd_owner_bind(&owner,&allocator));
    assert(!pro_nd_owner_bind(&owner,&allocator));
    uint32_t generation=0xfffffffc;
    for (unsigned count=2;count<=64;count*=2) {
        uint32_t sum[N]={0};
        for (unsigned i=0;i<count;i++) {
            if (!++generation) ++generation;
            prepare(count,i,generation);
            for (unsigned k=0;k<N;k++) sum[k]+=raw[k];
            assert(submit());
            process();
            for (unsigned k=0;k<N;k++)
                assert(raw[k]==(i+1==count ? (sum[k]+count/2)/count : (uint16_t)(i+k*521)));
            finish(1);
        }
        assert(cleaned==1 && terminal==PRO_ND_COMPLETE && serial==released);
    }
    assert(returned==126);
    for (unsigned i=0;i<14;i++) {
        prepare(2,0,++generation);
        switch (i) {
        case 0: frame.generation=owner.generation; break;
        case 1: frame.generation=0; break;
        case 2: job.input.meta1=0; break;
        case 3: frame.ticket.index=1; break;
        case 4: frame.tag=2; break;
        case 5: frame.descriptor_class=2; break;
        case 6: frame.ticket.pa_lo+=2; break;
        case 7: frame.ticket.is_16b=0; break;
        case 8: frame.ticket.raw_samples=N-1; break;
        case 9: frame.ticket.sequence_id--; break;
        case 10: frame.ticket.gain_q8=257; break;
        case 11: frame.ticket.exposure_id=0; break;
        case 12: frame.generation=owner.generation+0x80000000u; break;
        case 13: job.input.width_bytes-=2; break;
        }
        assert(!submit() && !pins);
        assert(pro_nd_owner_collect(&owner)==PRO_ND_CANCELLED && !cleaned);
    }
    prepare(2,0,++generation);
    assert(!pro_nd_owner_handoff(&owner,&frame,&job,PRO_JOB_DEPTH_OFF));
    assert(pro_nd_owner_collect(&owner)==PRO_ND_CANCELLED);
    prepare(2,0,++generation);
    assert(submit() && !submit());
    finish(1);
    assert(terminal==PRO_ND_CANCELLED);
    prepare(2,0,++generation);
    assert(submit());
    finish(1); /* Missing processing, stock still consumed RAW. */
    assert(terminal==PRO_ND_CANCELLED);
    for (unsigned position=0;position<2;position++) {
        for (unsigned i=0;i<=position;i++) {
            prepare(2,i,++generation);
            assert(submit());
            process();
            finish(i!=position);
        }
        assert(terminal==PRO_ND_CANCELLED && cleaned==position);
    }
    prepare(2,0,++generation);
    assert(submit());
    gfx_pro_lnd_dgo_cancel_sequence();
    assert(!pro_nd_owner_collect(&owner) && pins);
    finish(1);
    assert(terminal==PRO_ND_CANCELLED);
    prepare(2,0,++generation);
    assert(submit() && gfx_pro_lnd_dgo_try_set_ops(NULL));
    assert(!pro_nd_owner_collect(&owner));
    finish(1);
    assert(serial==released && !pins && terminal==PRO_ND_CANCELLED);
    printf("ND2..64, %u RAW returns, %u burst releases, cancellation and stock failures passed\n",
           returned,released);
}

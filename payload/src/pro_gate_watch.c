/* SPDX-License-Identifier: GPL-2.0-only
 * Opt-in HIL measurements at the two existing task 32 service calls.
 * No acquisition, allocation, logging or waits. No writes outside the slot,
 * except the 4:3 movie table, which loads here while no pool is open.
 */
#include "pro_gate_watch.h"
#include "pro_gate_table.h"
#include <stddef.h>

#define R32(a) (*(const volatile uint32_t *)(uintptr_t)(a))
#define R16(a) (*(const volatile uint16_t *)(uintptr_t)(a))
#define R8(a) (*(const volatile uint8_t *)(uintptr_t)(a))
enum {
    OWNER=0x02a449f8, TRANSITION=0x02d6a7b4, PENDING=0x02d6a770,
    CONTEXT=0x02f3bdf0, MODE=0x02fecd64
};
ProGateWatch g_pro_gate_watch[2];
ProGateOccupancy g_pro_gate_occupancy[2];
_Static_assert(sizeof(ProGateWatch)==124 && offsetof(ProGateWatch,held)==56,
               "task 32 trace ABI");
_Static_assert(sizeof(ProGateOccupancy)==136, "task 32 occupancy ABI");

/* The 33 records at 0x78b06000 end inside page 7. In movie mode 2.13
 * splits a section using 0x58204 and optionally 0x582fc. Accept only
 * identity mappings with the stock memory types. Its 512 aligned coarse
 * tables at 0xa0000..0x11ffff are bounded at 0x582c0..0x582ec. */
static uint32_t mapped(void) {
    if (R32(0x5b624)!=0x120000) return 0;
    unsigned e=R32(0x121e2c);
    if ((e&~4u)==0x78056c12) {
        for (unsigned i=0; i<16; ++i) if (R32(0x121e00+4*i)!=e) return 0;
    } else {
        if (e-0xa0001u>=0x80000u || (e&1023u)!=1) return 0;
        unsigned table=e-1, p=R32(table+24);
        if ((p&~4u)==0x78b0e431) {
            for (unsigned i=0; i<16; ++i) if (R32(table+4*i)!=p) return 0;
        } else if ((p&~4u)!=0x78b065b3 || R32(table+28)!=p+4096u) return 0;
    }
    return R32(0x121e2c)==e && R32(0x5b624)==0x120000;
}

static uint32_t rings(ProGateWatch *s) {
    if (!mapped()) return PRO_GATE_NO_MAPPING;
    for (unsigned i=0; i<33; ++i)
        if (R32(0x02d88a6c+4*i)!=0x78b06000+180*i) return PRO_GATE_BAD_POINTER;
    for (unsigned i=0; i<33; ++i) {
        const unsigned base=0x78b06000+180*i;
        unsigned used=R32(base+12), n=R32(base+16);
        if (n>160 || used>n) return PRO_GATE_BAD_COUNT;
        s->held[i]=used;
        s->capacity[i]=n;
    }
    return PRO_GATE_SEEN;
}

static __attribute__((noinline)) void observe(unsigned index) {
    ProGateWatch *s=&g_pro_gate_watch[index];
    /* Both sites run inside the same stock transition lock. */
    uint32_t seq=__atomic_load_n(&s->sequence,__ATOMIC_RELAXED);
    __atomic_store_n(&s->sequence,seq+1u,__ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    s->owner=R8(OWNER);
    s->standby=R8(OWNER+3);
    s->recorder=R8(OWNER+4);
    s->transition=R8(TRANSITION);
    s->selector=R8(TRANSITION+1);
    s->mode=R8(MODE);
    s->pending=R16(PENDING);
    s->context=R32(CONTEXT-4);
    s->waiters=R32(MODE+0x168);
    s->standby_mask=R32(0x0354c414);
    s->standby_count=R32(0x0354af68);
    s->record_mask=s->context==CONTEXT ? R32(CONTEXT+0xefc) : 0;
    static const uint16_t offsets[]={0xae8,0xaec,0xaf0,0xaf4,0xfcc};
    for (unsigned i=0; i<5; ++i)
        s->outstanding[i]=s->context==CONTEXT ? R32(CONTEXT+offsets[i]) : 0;
    s->status=rings(s);
    /* Copy only verified stock records. Keep the original watch as
     * the publication barrier for both observations. Never follow a
     * pointer from an allocator record or touch its image storage. */
    ProGateOccupancy *o=&g_pro_gate_occupancy[index];
    if (s->status==PRO_GATE_SEEN && s->capacity[25]==10 &&
        s->capacity[27]==8 && s->capacity[28]==22 && mapped()) {
        static const uint8_t types[]={25,27,28};
        for (unsigned i=0;i<3;i++)
            for (unsigned j=0;j<11;j++)
                o->row[i][j]=R32(0x78b06000u+180u*types[i]+4u*j);
        o->sequence=seq+2u;
    } else o->sequence=0;
    __atomic_store_n(&s->sequence,seq+2u,__ATOMIC_RELEASE);
}

uint32_t pro_gate_watch_enter(uint32_t a, uint32_t b) {
    typedef uint32_t (*Prepare)(uint32_t,uint32_t);
    uint32_t result=((Prepare)(uintptr_t)0x021e94e0)(a,b);
    if (R16(PENDING)==0x1268 && R8(TRANSITION)==2) observe(0);
    return result;
}

uint32_t pro_gate_watch_restore(uint32_t mode) {
    typedef uint32_t (*Reset)(uint32_t);
    if (mode==6 && R8(TRANSITION)==3 && R16(PENDING)==0x1288) observe(1);
    /* The transition still names the old state. 3 is a finished recording,
     * whose pools are open. */
    if (R8(TRANSITION)!=3) (void)pro_gate_table_set(pro_gate_for_pool(mode));
    return ((Reset)(uintptr_t)0x02294b78)(mode);
}

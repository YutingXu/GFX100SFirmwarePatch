/* SPDX-License-Identifier: GPL-2.0-only
 * Offline only. Replay a task 32 control path with modeled mailboxes.
 * No host transport, mapped image planes, physical drivers or firmware writes. */
#include <stdlib.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreturn-type"
#define main unused_movie_pools_main
#include "trace_movie_pools.c"
#undef main
#pragma clang diagnostic pop
#include "../payload/src/pro_gate_lifetime.h"
#include "../payload/src/pro_gate_watch.h"
#include <stddef.h>

enum {
    TASK32 = 0x02340638, RECEIVE = 0x012b6ee8, MSG = 0x02d6a730,
    PENDING = MSG+64, TRANSITION = MSG+0x84, OWNER = 0x02a449f8,
    STANDBY = OWNER+3, RECORD = OWNER+4, CONTEXT = 0x02f3bdf0,
    STANDBY_MASK = 0x0354c414, STANDBY_COUNT = 0x0354af68,
    RECORD_MASK = CONTEXT+0xefc, SET_MODE = 0x02294b78,
    SWITCH = 0x0232cc1c, WAITERS = MODE+0x168, CALLBACK = 0x042e0400,
    LIMIT = 0x02fdcfd8
};

enum { ENTER_BL=0x232ce38, RESTORE_BL=0x232cd94, PREPARE=0x21e94e0,
       PREPARE_SERVICE=0x21e90e8, L1=0x5b624, SECTIONS=0x121e00 };
_Static_assert(sizeof(ProGateWatch)==124 && offsetof(ProGateWatch,held)==56,
               "watch snapshot ABI");
static struct {
    unsigned base,length,entry[2],record,patch[2];
} kit;
static unsigned occupancy, closed_bl;
static ProGateOccupancy supplements[3][2];
static const unsigned types[]={25,27,28};
typedef struct {
    unsigned active, site, sp, args[2], saved[8], index, matched, expected, entered;
    unsigned depth, ops, writes, reads, forwarded;
    ProGateWatch prior[2];
    ProGateOccupancy extra[2];
    ProGateLifetime state;
} WatchCall;
static WatchCall watch;
static unsigned probe, probe_status, serviced, measured[2], probes;
static unsigned movie[18];
static ProGateWatch observed[3][2]; /* baseline, after entry, after restore */
static const int saved_regs[]={UC_ARM_REG_R4,UC_ARM_REG_R5,UC_ARM_REG_R6,UC_ARM_REG_R7,
                               UC_ARM_REG_R8,UC_ARM_REG_R9,UC_ARM_REG_R10,UC_ARM_REG_R11};

static unsigned byte_at(unsigned p) { return word(p)&255; }
static void put_byte(unsigned p, uint8_t value) {
    check(uc_mem_write(cpu,p,&value,1));
}
static const unsigned counts32[] = {0xae8,0xaec,0xaf0,0xaf4,0xfcc};
static const unsigned drain[] = {0x2332f44,0x2330588,0x2330360,0x232fce0};
static unsigned envelope[16], sent, starts, resets, locked, drained, events;
static unsigned alloc_lock, callbacks, held_at_reset, wait_at_reset;
static unsigned start_window, restore_window;
static unsigned off_probe, calls[2], gates[2];
_Static_assert(sizeof(ProGateLifetime)==576,"lifetime snapshot ABI");
static ProGateLifetime windows[2];
static unsigned cold_start, link_writes;

/* Watch only stock stores to the recorder link, after the entry observer
 * and before the next start. The guest never writes a substitute pointer. */
static void record_link(uc_engine *machine, uc_mem_type type, uint64_t address,
                        int size, int64_t value, void *unused) {
    (void)unused;
    static const unsigned pc[]={0x12ba19c,0x232f0d8,0x232d378,0x232d43c};
    static const unsigned after[]={0,UINT32_MAX,CONTEXT,UINT32_MAX};
    assert(machine==cpu && type==UC_MEM_WRITE && size==4 && address==CONTEXT-4);
    assert(link_writes<4 && reg(UC_ARM_REG_PC)==pc[link_writes]);
    unsigned prior=link_writes ? after[link_writes-1] : cold_start ? 0 : UINT32_MAX;
    assert(word(address)==prior && (unsigned)value==after[link_writes]);
    assert(start_window==1 && restore_window==(link_writes==3));
    printf("  recorder store at %08x old %08x new %08x\n",
           pc[link_writes],prior,(unsigned)value);
    ++link_writes;
}

static unsigned in_use(unsigned type) {
    unsigned q=word(RINGS+4*type);
    return q ? word(q+12) : 0;
}

static void expect_idle_rings(void) {
    assert(!word(WAITERS) && !alloc_lock);
    for (unsigned i=0;i<33;i++) {
        assert(word(RINGS+4*i)==0x78b06000+180*i);
        assert(!in_use(i));
    }
}

static ProGateLifetime snapshot(void) {
    ProGateLifetime s={
        .owner=byte_at(OWNER), .standby=byte_at(STANDBY), .recorder=byte_at(RECORD),
        .transition=byte_at(TRANSITION), .selector=byte_at(TRANSITION+1),
        .mode=byte_at(MODE), .pending=word(PENDING)&65535,
        .context=word(CONTEXT-4), .waiters=word(WAITERS),
        .standby_mask=word(STANDBY_MASK), .standby_count=word(STANDBY_COUNT)
    };
    if (s.context==CONTEXT) {
        s.record_mask=word(RECORD_MASK);
        for (unsigned i=0;i<5;i++) s.outstanding[i]=word(CONTEXT+counts32[i]);
    }
    /* The isolated missing-mapping controls remove the actual Unicorn
     * region. The host reference must not read those pages either. */
    if (probe && probe_status==PRO_GATE_NO_MAPPING) return s;
    for (unsigned i=0;i<PRO_GATE_RING_COUNT;i++) {
        unsigned base=0x78b06000+180*i;
        s.ring[i]=(ProGateRingState){
            word(RINGS+4*i),word(base+12),word(base+16),word(dir(i))
        };
    }
    return s;
}

static const uint32_t gate_words[][3]={
#include "../payload/src/pro_movie_words_size.inc"
#include "../payload/src/pro_gate_words.inc"
#include "../payload/src/pro_movie_words_rates.inc"
};
/* Words of the other movie tables. Stock while the 2880 x 2160 table is loaded. */
static const uint32_t other_words[][3]={
#include "../payload/src/pro_movie_words_full.inc"
#include "../payload/src/pro_movie_words_hfr75.inc"
};
static int is_gate(unsigned a) {
    for (unsigned i=0;i<sizeof gate_words/sizeof *gate_words;i++) if (gate_words[i][0]==a) return 1;
    for (unsigned i=0;i<sizeof other_words/sizeof *other_words;i++) if (other_words[i][0]==a) return 1;
    return 0;
}
/* Which movie table is loaded: 0 stock, 1 2880 x 2160, 2 1080 at 75p, 3 3840 x 2880, 255 anything else. */
static unsigned run_on(const uint32_t (*w)[3], unsigned n) {
    unsigned old=0,new=0;
    for (unsigned i=0;i<n;i++) { unsigned v=word(w[i][0]); old+=v==w[i][1]; new+=v==w[i][2]; }
    return new==n ? 1 : old==n ? 0 : 2;
}
static unsigned table_now(void) {
    static const uint32_t size[][3]={
#include "../payload/src/pro_movie_words_size.inc"
    }, both[][3]={
#include "../payload/src/pro_gate_words.inc"
#include "../payload/src/pro_movie_words_rates.inc"
    }, full[][3]={
#include "../payload/src/pro_movie_words_full.inc"
    }, fast[][3]={
#include "../payload/src/pro_movie_words_hfr75.inc"
    };
#define ON(w) run_on(w,sizeof w/sizeof *w)
    unsigned s=ON(size),b=ON(both),f=ON(full),h=ON(fast);
#undef ON
    unsigned on=s | b<<4 | f<<8 | h<<12;
    return on==0 ? 0 : on==0x11 ? 1 : on==0x1000 ? 2 : on==0x110 ? 3 : 255;
}
static int observer_code(unsigned pc) {
    return (pc>=0x898000 && pc<0x899000) || (pc>=kit.base && pc<kit.base+kit.length);
}

static void verify_call(void) {
    assert(watch.active && watch.entered==1 && watch.forwarded==1);
    assert(reg(UC_ARM_REG_SP)==watch.sp);
    for (unsigned i=0;i<8;i++) assert(reg(saved_regs[i])==watch.saved[i]);
    if (!watch.index) assert(reg(UC_ARM_REG_R0)==watch.expected);
    else assert(reg(UC_ARM_REG_R0)==(probe ? 0x12123434u : 0u));
    if (!probe && watch.matched)
        printf("  ABI r4..r11 and sp preserved, result %08x, volatile r1/r2/r3/ip/lr "
               "%08x/%08x/%08x/%08x/%08x\n",reg(UC_ARM_REG_R0),reg(UC_ARM_REG_R1),
               reg(UC_ARM_REG_R2),reg(UC_ARM_REG_R3),reg(UC_ARM_REG_R12),reg(UC_ARM_REG_LR));
    watch.active=0;
}

/* Verify before reset on restore, after the stock service has returned
 * on entry. Reject any write to the other record, even transiently. */
static void verify_sample(void) {
    ProGateWatch after[2];
    check(uc_mem_read(cpu,kit.record,after,sizeof after));
    if (watch.matched && !probe) {
        if (!watch.index) memcpy(observed[0],watch.prior,sizeof after);
        else assert(!memcmp(watch.prior,observed[1],sizeof after));
        memcpy(observed[watch.index+1],after,sizeof after);
    }
    ProGateWatch *expected=watch.prior+watch.index;
    ProGateLifetime *s=&watch.state;
    if (watch.matched) {
        expected->sequence+=2;
        expected->status=probe ? probe_status : PRO_GATE_SEEN;
        memcpy(&expected->owner,s,48);
        if (expected->status==PRO_GATE_SEEN) {
            assert(watch.reads>=66);
            for (unsigned i=0;i<33;i++) {
                expected->held[i]=s->ring[i].held;
                expected->capacity[i]=s->ring[i].capacity;
            }
        } else if (expected->status==PRO_GATE_BAD_COUNT) {
            for (unsigned i=0;i<33;i++) {
                if (s->ring[i].capacity>160 || s->ring[i].held>s->ring[i].capacity) break;
                expected->held[i]=s->ring[i].held;
                expected->capacity[i]=s->ring[i].capacity;
            }
        } else assert(!watch.reads);
        assert(watch.writes>=2);
        if (!probe) {
            assert(locked && !alloc_lock && ++measured[watch.index]==1);
            printf("  observer %s sequence %u status %u, %u ARM instructions including stub,"
                   " %u stack bytes, %u ring reads\n",
                   watch.index?"restore":"entry",expected->sequence,expected->status,
                   watch.ops,watch.depth,watch.reads);
        }
    } else assert(!watch.writes && !watch.reads);
    if (occupancy) {
        ProGateOccupancy sample[2],*target=watch.extra+watch.index;
        check(uc_mem_read(cpu,occupancy,sample,sizeof sample));
        if (watch.matched && !probe) {
            if (!watch.index) memcpy(supplements[0],watch.extra,sizeof sample);
            else assert(!memcmp(supplements[1],watch.extra,sizeof sample));
            memcpy(supplements[watch.index+1],sample,sizeof sample);
        }
        if (watch.matched) {
            if (expected->status==PRO_GATE_SEEN && expected->capacity[25]==10 &&
                expected->capacity[27]==8 && expected->capacity[28]==22) {
                assert(watch.reads==99);
                for (unsigned i=0;i<3;i++)
                    check(uc_mem_read(cpu,0x78b06000+180*types[i],target->row[i],44));
                target->sequence=expected->sequence;
            } else {
                assert(watch.reads<=66);
                target->sequence=0;
            }
        }
        assert(!memcmp(sample,watch.extra,sizeof sample));
    } else assert(watch.reads<=66);
    if (off_probe) {
        assert(!watch.matched && !watch.writes && !watch.reads);
        printf("  unselected BL %08x stack %u instructions %u forwarded %u ring reads %u writes %u\n",
               watch.site,watch.depth,watch.ops,watch.forwarded,watch.reads,watch.writes);
    }
    assert(!memcmp(after,watch.prior,sizeof after));
}

static void route(uc_engine *uc,uint64_t pc,uint32_t n,void *ctx) {
    (void)ctx;
    assert(cpu==uc && n==4);
    if (pc==ENTER_BL || pc==RESTORE_BL) {
        assert(!watch.active);
        watch=(WatchCall){.active=1, .site=pc, .sp=reg(UC_ARM_REG_SP), .index=pc==RESTORE_BL};
        watch.args[0]=reg(UC_ARM_REG_R0);
        watch.args[1]=reg(UC_ARM_REG_R1);
        for (unsigned i=0;i<8;i++) watch.saved[i]=reg(saved_regs[i]);
        check(uc_mem_read(cpu,kit.record,watch.prior,sizeof watch.prior));
        if (occupancy) check(uc_mem_read(cpu,occupancy,watch.extra,sizeof watch.extra));
        watch.state=snapshot();
        watch.matched=watch.index ?
            watch.args[0]==6 && watch.state.transition==3 && watch.state.pending==0x1288 :
            watch.state.transition==2 && watch.state.pending==0x1268;
    } else if (pc==ENTER_BL+4 || pc==RESTORE_BL+4) {
        assert(pc==watch.site+4);
        if (!watch.index) verify_sample();
        verify_call();
    } else {
        if (off_probe && (!watch.active || (watch.index && watch.forwarded))) return;
        if (closed_bl && !watch.active) return;
        assert(watch.active && observer_code(pc));
        unsigned sp=reg(UC_ARM_REG_SP);
        assert(sp<=watch.sp && sp+512>=watch.sp);
        if (watch.sp-sp>watch.depth) watch.depth=watch.sp-sp;
        ++watch.ops;
        if (pc==kit.entry[watch.index]) {
            assert(!watch.entered++ && reg(UC_ARM_REG_LR)==watch.site+4);
            assert(reg(UC_ARM_REG_R0)==watch.args[0]);
            if (!watch.index) assert(reg(UC_ARM_REG_R1)==watch.args[1]);
        }
    }
}

static void accessed(uc_engine *uc,uc_mem_type type,uint64_t address,int len,int64_t value,void *ctx) {
    (void)ctx;
    if (!watch.active || !observer_code(reg(UC_ARM_REG_PC))) return;
    if (off_probe && watch.index && watch.forwarded) return;
    assert(cpu==uc);
    if (type==UC_MEM_READ) {
        assert(address>=0x78b06000 && address<0x78b06000+33*180);
        unsigned field=(address-0x78b06000)%180;
        if (watch.reads<66) assert((field==12 || field==16) && len==4);
        else {
            unsigned i=watch.reads-66;
            assert(occupancy && i<33 && len==4);
            assert(address==0x78b06000+180*types[i/11]+4*(i%11));
        }
        ++watch.reads;
        return;
    }
    if (address>=watch.sp-512 && address+len<=watch.sp) return;
    /* Standby opens with the 4:3 row selected: its words and their counters. */
    if (closed_bl && watch.index && !watch.matched && (is_gate(address) || observer_code(address))) return;
    unsigned base=kit.record+watch.index*sizeof(ProGateWatch);
    unsigned side=occupancy+watch.index*sizeof(ProGateOccupancy);
    assert(type==UC_MEM_WRITE && ((address>=base && address+len<=base+sizeof(ProGateWatch)) ||
           (occupancy && address>=side && address+len<=side+sizeof(ProGateOccupancy))));
    assert(watch.matched && watch.entered==1 && watch.forwarded==!watch.index);
    if (!watch.writes)
        assert(address==base && len==4 && (uint32_t)value==watch.prior[watch.index].sequence+1);
    else assert(word(base)&1);
    ++watch.writes;
}

static void load_observer(void) {
    if (fread(&kit,1,1,stdin)==0) return;
    assert(fread((uint8_t *)&kit+1,1,sizeof kit-1,stdin)==sizeof kit-1);
    assert(kit.base==0xe80000 || kit.base==0xf80000);
    static uint8_t code[0x80000];
    uint8_t stubs[4096],dispatch[3072];
    unsigned mapping[17];
    assert(kit.length && kit.length<=sizeof code && fread(code,kit.length,1,stdin)==1);
    if (occupancy) assert(occupancy>=kit.base && !(occupancy&3) &&
                          occupancy+2*sizeof(ProGateOccupancy)<=kit.base+kit.length);
    assert(fread(stubs,sizeof stubs,1,stdin)==1 && fread(dispatch,sizeof dispatch,1,stdin)==1);
    assert(fread(mapping,sizeof mapping,1,stdin)==1 && mapping[0]==0x120000);
    for (unsigned i=1;i<17;i++) assert(mapping[i]==0x78056c12);
    check(uc_mem_write(cpu,kit.base,code,kit.length));
    check(uc_mem_write(cpu,0x898000,stubs,sizeof stubs));
    check(uc_mem_write(cpu,0x899000,dispatch,sizeof dispatch));
    set(0x898ff8,kit.base==0xe80000?0x899000:0x899400);
    set(L1,mapping[0]);
    check(uc_mem_write(cpu,SECTIONS,mapping+1,64));
    if (fread(movie,1,1,stdin)) {
        assert(fread((unsigned char *)movie+1,1,sizeof movie-1,stdin)==sizeof movie-1);
        assert(movie[11]-0xa0001<0x80000 && (movie[11]&1023)==1);
        check(uc_mem_write(cpu,SECTIONS,movie,64));
        check(uc_mem_write(cpu,movie[11]-1+24,movie+16,8));
    }
    assert(word(ENTER_BL)==0xebfaf1a8 && word(RESTORE_BL)==0xebfd9f77);
    if (getenv("GATE_CLOSED_BL")) {
        /* The pool close call of a build that loads the 4:3 movie table, with a 4:3 size chosen
         * at its last rate, as stock stores it: list value + 1. */
        const char *row=getenv("GATE_ROW");
        unsigned size=row?strtoul(row,NULL,0):0;
        assert(word(0x232cc9c)==0xebfd9fb5);
        set(0x232cc9c,closed_bl=strtoul(getenv("GATE_CLOSED_BL"),NULL,0));
        put_byte(0x89e101,size);
        put_byte(0x89e102,getenv("GATE_FPS")?strtoul(getenv("GATE_FPS"),NULL,0):0);
        put_byte(0x2d64ec0,44); put_byte(0x2d64ec0+0x6c,getenv("GATE_FULL_HD")?7:8);
        put_byte(0x2d64ec0+0x70,2); put_byte(0x2d64ec0+0x6e,getenv("GATE_RATE")?strtoul(getenv("GATE_RATE"),NULL,0):0);
    }
    if (getenv("GATE_SHUTDOWN_CASE")) {
        /* These three common memory primitives can also execute inside
         * the real stock reset. Use the matching package's dispatch. */
        assert(word(0x12ba18c)==0xe52db004 && word(0x12ba1b4)==0xe1803002 &&
               word(0x12b9fbc)==0xe92d4870);
        unsigned jump[3];
        assert(getenv("GATE_MEMORY_JUMPS") && sscanf(getenv("GATE_MEMORY_JUMPS"),"%x,%x,%x",jump,jump+1,jump+2)==3);
        set(0x12ba18c,jump[0]);
        set(0x12ba1b4,jump[1]);
        set(0x12b9fbc,jump[2]);
        if (!kit.record) return; /* Legacy payload has no gate observer. */
        off_probe=1;
    }
    set(ENTER_BL,kit.patch[0]);
    set(RESTORE_BL,kit.patch[1]);
    uc_hook h;
    check(uc_hook_add(cpu,&h,UC_HOOK_CODE,route,NULL,ENTER_BL,ENTER_BL+4));
    check(uc_hook_add(cpu,&h,UC_HOOK_CODE,route,NULL,RESTORE_BL,RESTORE_BL+4));
    check(uc_hook_add(cpu,&h,UC_HOOK_CODE,route,NULL,0x898000,0x898fff));
    check(uc_hook_add(cpu,&h,UC_HOOK_CODE,route,NULL,kit.base,kit.base+kit.length-1));
    check(uc_hook_add(cpu,&h,UC_HOOK_MEM_WRITE,accessed,NULL,1,0));
    check(uc_hook_add(cpu,&h,UC_HOOK_MEM_READ,accessed,NULL,0x78b06000,0x78b07fff));
}

static unsigned rejected;
static void check_window(unsigned phase) {
    ProGateLifetime s=snapshot();
    unsigned first=phase==PRO_GATE_ENTER && cold_start;
    /* The current production guard intentionally rejects a zero link.
     * Check the one differing field on a host copy only. */
    assert(pro_gate_lifetime_ok(&s,phase,0)==!first);
    if (first) {
        ProGateLifetime retired=s;
        assert(!s.context && !s.record_mask);
        for (unsigned i=0;i<5;i++) assert(!s.outstanding[i]);
        retired.context=UINT32_MAX;
        assert(pro_gate_lifetime_ok(&retired,phase,0));
    }
    windows[phase==PRO_GATE_RESTORE]=s;
    assert(!pro_gate_lifetime_ok(NULL,phase,0) && !pro_gate_lifetime_ok(&s,0,0));
    assert(!pro_gate_lifetime_ok(&s,phase,1) && !pro_gate_lifetime_ok(&s,phase,2));
    /* Corrupt a single word/byte in a copy at this exact instruction. */
#define REJECT(field) do { \
    s.field ^= 1; assert(!pro_gate_lifetime_ok(&s,phase,0)); s.field ^= 1; ++rejected; \
} while (0)
    REJECT(owner); REJECT(standby); REJECT(recorder); REJECT(transition);
    REJECT(selector); REJECT(mode); REJECT(pending); REJECT(context);
    REJECT(waiters); REJECT(standby_mask); REJECT(standby_count);
    if (phase==PRO_GATE_RESTORE) {
        REJECT(record_mask);
        for (unsigned i=0;i<5;i++) REJECT(outstanding[i]);
    }
    for (unsigned i=0;i<PRO_GATE_RING_COUNT;i++) {
        REJECT(ring[i].address); REJECT(ring[i].held);
        REJECT(ring[i].capacity); REJECT(ring[i].directory);
    }
#undef REJECT
    /* The real control ran stock. Two synthetic count pairs exercise the
     * return predicate independently of the separate allocator tests. */
    s.ring[25].capacity=s.ring[25].directory=8;
    assert(pro_gate_lifetime_ok(&s,phase,2)==(phase==PRO_GATE_RESTORE));
    assert(!pro_gate_lifetime_ok(&s,phase,1));
    s.ring[28].capacity=s.ring[28].directory=16;
    assert(pro_gate_lifetime_ok(&s,phase,1)==(phase==PRO_GATE_RESTORE));
    assert(!pro_gate_lifetime_ok(&s,phase,2) && !pro_gate_lifetime_ok(&s,phase,3));
}

static void observe(uc_engine *uc,uint64_t pc,uint32_t size,void *user) {
    (void)user;
    assert(uc==cpu && size==4);
    unsigned a=reg(UC_ARM_REG_R0), b=reg(UC_ARM_REG_R1), ret=reg(UC_ARM_REG_LR);
    for (unsigned i=0;i<4;++i) if (pc==drain[i]) {
        assert(drained==i && byte_at(OWNER)==4 && (word(PENDING)&65535)==0x1288);
        ++drained;
        return;
    }
    switch (pc) {
    case PREPARE:
        if (watch.active) {
            assert(!watch.index && !watch.forwarded++ && watch.entered==1);
            assert(a==watch.args[0] && b==watch.args[1] && !watch.writes);
            watch.expected=byte_at(0x2954960)?0xfffffff2u:0;
            return; /* Run the stock wrapper, with only its lower service modeled. */
        }
        break;
    case PREPARE_SERVICE:
        assert(watch.active && !watch.index && !watch.expected && watch.forwarded==1);
        assert(a==watch.args[0] && !b && reg(UC_ARM_REG_R2)==watch.args[1]);
        ++serviced;
        break;
    case 0x12b6834:
        if (a==0x82) { assert(!locked); locked=1; ++gates[0]; }
        if (a==0x79) { assert(!alloc_lock); alloc_lock=1; ++gates[1]; }
        break;
    case 0x12b6884:
        if (a==0x82) { assert(locked); locked=0; }
        if (a==0x79) { assert(alloc_lock); alloc_lock=0; }
        break;
    case CALLBACK: {
        const unsigned expected[]={4,5,7};
        assert(callbacks<3 && a==expected[callbacks] && !b);
        assert(word(CONTEXT-4)==(callbacks ? UINT32_MAX : CONTEXT));
        ++callbacks;
        break;
    }
    case SET_MODE:
        if (watch.active) {
            assert(watch.index && watch.entered==1 && !watch.forwarded++);
            assert(a==watch.args[0] && ret==RESTORE_BL+4 && reg(UC_ARM_REG_SP)==watch.sp);
            verify_sample(); /* Tail-call dispatch must see the original LR. */
            if (probe) {
                set_reg(UC_ARM_REG_R0,0x12123434);
                set_reg(UC_ARM_REG_PC,ret);
                return;
            }
        }
        assert(locked && !alloc_lock && (ret==0x232cca0 || ret==0x232cd98 || ret==0x232ce4c ||
                (closed_bl && observer_code(ret))));
        if (ret==0x232cd98 && byte_at(OWNER)==1 && byte_at(TRANSITION)==3) {
            assert(a==6 && drained==4 && starts==2 && (word(PENDING)&65535)==0x1288);
            expect_idle_rings();
            check_window(PRO_GATE_RESTORE);
            ++restore_window;
        }
        if (in_use(25)) ++held_at_reset;
        if (word(WAITERS)) ++wait_at_reset;
        printf("  mode reset %u→%u owner %u transition %u RAW held %u\n",
                byte_at(MODE),a,byte_at(OWNER),byte_at(TRANSITION),in_use(25));
        ++resets;
        return;
    case 0x232ce3c:
        if (byte_at(OWNER)==2) {
            assert(locked && byte_at(TRANSITION)==2 && (word(PENDING)&65535)==0x1268);
            assert(reg(UC_ARM_REG_R4)==3 && reg(UC_ARM_REG_R5)==6 && starts==1);
            expect_idle_rings();
            check_window(PRO_GATE_ENTER);
            ++start_window;
        }
        return;
    case SWITCH:
        printf("  transition %u→%u LR %08x\n",byte_at(TRANSITION),a,ret);
        if (ret==0x2346778) {
            assert(a==3 && byte_at(TRANSITION)==2 && byte_at(OWNER)==2);
            assert(!byte_at(STANDBY) && !byte_at(RECORD));
            assert((word(PENDING)&65535)==0x1268);
            assert(word(CONTEXT-4)==(cold_start ? 0u : UINT32_MAX));
            assert(!word(STANDBY_COUNT) && !word(STANDBY_MASK));
            expect_idle_rings();
        }
        if (ret==0x2346848) {
            assert(a==2 && byte_at(TRANSITION)==3 && byte_at(OWNER)==1);
            assert(drained==4 && (word(PENDING)&65535)==0x1288);
            assert(word(CONTEXT-4)==CONTEXT && !word(RECORD_MASK));
            for (unsigned i=0;i<5;i++) assert(!word(CONTEXT+counts32[i]));
            expect_idle_rings();
        }
        return;
    case SEND:
        if (a==32) {
            assert(!sent && byte_at(b+3)==32 && word(b+4)<=48);
            memset(envelope,0,sizeof envelope);
            check(uc_mem_read(cpu,b,envelope,12));
            if (envelope[1]) check(uc_mem_read(cpu,envelope[2],envelope+4,envelope[1]));
            sent=word(b)&65535;
        } else {
            assert(a==36 && (word(b)&0xff00ffff)==0x24001296 && word(b+4)==24);
            assert(word(b+20)==0x232e3e0);
            ++starts;
        }
        break;
    case RECEIVE:
        assert(a==32 && b==MSG && sent && sent==(envelope[0]&65535));
        envelope[2]=MSG+16;
        check(uc_mem_write(cpu,MSG,envelope,sizeof envelope));
        sent=0;
        break;
    case 0x2311548: case 0x232c838:
        fprintf(stderr,"Unexpected stock diagnostic %08x from %08x\n",a,ret);
        abort();
    default: break;
    }
    set_reg(UC_ARM_REG_R0,0);
    set_reg(UC_ARM_REG_PC,ret);
}

static void step(unsigned message, unsigned outer, unsigned standby, unsigned movie) {
    /* Model event timing. Use the actual stock callback/sender for each tag. */
    switch (message) {
    case 0x126a: call(0x232e3e0,0,0,247,0); break;
    case 0x128b: call(0x23355d4,0,0,0,0); break;
    case 0x1292: call(0x23356b8,0,0,0,0); break;
    case 0x1289: call(0x232ea00,0,0,0,0); break;
    }
    assert(sent==message);
    call(TASK32,0,0,0,0);
    printf("  %04x outer %u standby %u recorder %u deferred %04x mode %u "
           "context %08x masks %x/%x\n",message,byte_at(OWNER),byte_at(STANDBY),
           byte_at(RECORD),word(PENDING)&65535,byte_at(MODE),word(CONTEXT-4),
           word(STANDBY_MASK),word(RECORD_MASK));
    assert(!locked && !alloc_lock && byte_at(OWNER)==outer &&
           byte_at(STANDBY)==standby && byte_at(RECORD)==movie);
    ProGateLifetime s=snapshot();
    assert(!pro_gate_lifetime_ok(&s,PRO_GATE_ENTER,0));
    assert(!pro_gate_lifetime_ok(&s,PRO_GATE_RESTORE,0));
    ++events;
}

static void connect(const unsigned *list, unsigned n) {
    for (unsigned i=0;i<n;++i) {
        uc_hook hook;
        check(uc_hook_add(cpu,&hook,UC_HOOK_CODE,observe,NULL,list[i],list[i]));
    }
}

static uint8_t off_pc[0x2a00000u/32u];
static void count_bl(uc_engine *uc,uint64_t pc,uint32_t size,void *user) {
    (void)user;
    assert(uc==cpu && size==4 && !(pc&3) && pc<0x2a00000u);
    off_pc[pc/32]|=1u<<((pc>>2)&7);
    if (pc!=ENTER_BL && pc!=RESTORE_BL) return;
    assert(locked && !alloc_lock);
    ++calls[pc==RESTORE_BL];
}

/* No 1268/1288 recording events. Exercise the actual caller at 022de14c,
 * the target-1 path after standby, and the stock wait on an incomplete
 * 1292. The sender's second argument is independent of this owner. */
static void poweroff(unsigned scenario,const char *out) {
    assert(scenario>=1 && scenario<=4);
    off_probe=1;
    uc_hook h;
    check(uc_hook_add(cpu,&h,UC_HOOK_CODE,count_bl,NULL,1,0));
    check(uc_ctl_flush_tb(cpu));
    ProGateLifetime states[3]={0};
    unsigned table=0,mode=0;
    ProGateWatch baseline[2],current[2];
    if (kit.record) check(uc_mem_read(cpu,kit.record,baseline,sizeof baseline));
    if (scenario==1) {
        run(0x22de148,0x22de150,0,0,0,0);
        assert(byte_at(TRANSITION)==1 && !byte_at(MODE) && !calls[0] && !calls[1]);
        assert(resets==1 && !starts);
    } else {
        call(0x232ce98,1,0,0,0);
        call(0x232c040,0,0,0,0);
        step(0x1264,1,1,0);
        step(0x126a,1,1,0);
        step(0x128b,1,2,0);
        assert(in_use(22)==2 && calls[1]==1 && !calls[0]);
        states[0]=snapshot();
        table=table_now(); mode=byte_at(MODE);
        if (scenario==4) {
            /* Direct reset path independent of task 32 messages. */
            run(0x22de148,0x22de150,0,0,0,0);
        } else {
            call(0x232c070,0,0,0,0);
            step(0x1265,1,3,0);
            if (scenario==3) {
                set(STANDBY_COUNT,1);
                step(0x1292,1,3,0);
                assert(word(STANDBY_MASK)==6 && resets==2 && !in_use(22));
                states[1]=snapshot();
                set(STANDBY_COUNT,0);
            }
            step(0x1292,0,0,0);
        }
        assert(resets==3 && starts==1 && !calls[0] && calls[1]==1);
        assert(byte_at(TRANSITION)==1 && !byte_at(MODE));
    }
    assert(!locked && !alloc_lock && !watch.active && !measured[0] && !measured[1]);
    if (kit.record) {
        check(uc_mem_read(cpu,kit.record,current,sizeof current));
        assert(!memcmp(current,baseline,sizeof current));
    }
    states[2]=snapshot();
    printf("  case %u lock 82/79 %u/%u balanced, entire run BL enter/restore %u/%u, "
           "shutdown BL 0/0, status unchanged, end mode %u\n",
           scenario,gates[0],gates[1],calls[0],calls[1],byte_at(MODE));
    printf("  movie table %u in pool mode %u before the shutdown, table %u after\n",table,mode,table_now());
    FILE *f=fopen(out,"wbx");
    assert(f && fwrite(states,sizeof states,1,f)==1 && fwrite(gates,sizeof gates,1,f)==1 &&
           fwrite(calls,sizeof calls,1,f)==1 && fwrite(off_pc,sizeof off_pc,1,f)==1 &&
           !fclose(f));
}

/* Negative controls after teardown. Keep all original descriptors and change
 * only the two counts in disposable guest memory. No frame is produced. */
static void reset_controls(void) {
    puts("Isolated capacity, outstanding handle and waiter controls");
    call(0x232ce98,2,0,0,0);
    assert(byte_at(MODE)==6 && byte_at(TRANSITION)==2);
    expect_idle_rings();
    unsigned raw=dir(25), output=dir(28), before=resets;
    unsigned raw_cap=word(RINGS+4*25)+16, out_cap=word(RINGS+4*28)+16;
    assert(word(raw)==10 && word(output)==22);
    set(raw,8);
    set(output,16);
    call(SWITCH,2,0,0,0);
    call(SWITCH,3,0,0,0);
    assert(before==resets && byte_at(TRANSITION)==3);
    assert(call(0x2295080,25,0,0,0)==8 && call(0x2295080,28,0,0,0)==16);
    assert(word(raw_cap)==10 && word(out_cap)==22);
    ProGateLifetime s=snapshot();
    assert(!pro_gate_rings_ok(&s,0) && !pro_gate_rings_ok(&s,1));
    call(SWITCH,2,0,0,0);
    assert(resets==before+1 && word(raw_cap)==8 && word(out_cap)==16);
    s=snapshot();
    assert(pro_gate_rings_ok(&s,1) && !pro_gate_rings_ok(&s,0));
    exercise(25);
    exercise(28);
    expect_idle_rings();
    call(SWITCH,3,0,0,0);
    set(raw,10);
    set(output,22);
    call(SWITCH,2,0,0,0);
    assert(resets==before+2 && word(raw_cap)==10 && word(out_cap)==22);
    expect_idle_rings();
    s=snapshot();
    assert(pro_gate_rings_ok(&s,0));
    puts("  direct counts 8/16 with stale 10/22 rings. Rebuild 8/16, restore 10/22");

    assert(call(0x2294cdc,25,1,0,HANDLE)==1 && in_use(25)==1);
    s=snapshot();
    assert(!pro_gate_rings_ok(&s,0));
    /* Model a queued pair directly. Stock 02294990 uses an unaligned STRH
     * that traps in the default unbooted CPU model. */
    put_byte(MODE+1,25);
    put_byte(MODE+2,32);
    set(WAITERS,1);
    assert(word(WAITERS)==1 && (word(MODE+1)&65535)==0x2019);
    call(SWITCH,3,0,0,0);
    call(SWITCH,2,0,0,0);
    assert(resets==before+3 && held_at_reset==1 && wait_at_reset==1);
    assert(!in_use(25) && (word(HANDLE)&65535)==1 && word(HANDLE+56)==1);
    assert(word(WAITERS)==1 && !(word(MODE+1)&65535));
    s=snapshot();
    assert(!pro_gate_rings_ok(&s,0));
    puts("  reset lost held count and waiter bytes, leaving a stale handle and waiter count 1");
}

/* Replay the two packaged calls in isolation after the real task has
 * ended. The restore target is now a sentinel, so no corrupt allocator
 * input can be consumed by a real reset. */
static void direct(unsigned side,unsigned arg,unsigned status) {
    unsigned pc=side?RESTORE_BL:ENTER_BL;
    probe_status=status;
    run(pc,pc+4,arg,0x4852554d,0,0);
    assert(watch.matched==!!status);
    if (!side) verify_sample();
    verify_call();
    ++probes;
}

/* Exercise the stock section split, including both edge indices of the
 * coarse-table pool and its capacity rejection. No live MMU changes. */
static void movie_controls(unsigned side,unsigned arg) {
    enum { ENTRY=SECTIONS+44, CURSOR=0x84b1c, FREE_HEAD=0x84b18 };
    const unsigned indices[]={0,17,27,29,511,512};
    for (unsigned attr=0;attr<=4;attr+=4) {
        for (unsigned j=0;j<16;j++) set(SECTIONS+4*j,0x78056c12+attr);
        direct(side,arg,PRO_GATE_SEEN);
        for (unsigned j=0;j<sizeof indices/sizeof *indices;j++) {
            unsigned idx=indices[j],table=0xa0000+idx*1024;
            set(ENTRY,0x78b16c12+attr);
            set(FREE_HEAD,0);
            set(CURSOR,idx);
            unsigned rc=call(0x58204,0x120000,0x78b06000,0,0);
            if (idx==512) {
                assert(rc==1 && word(ENTRY)==0x78b16c12+attr);
                direct(side,arg,PRO_GATE_NO_MAPPING);
                continue;
            }
            assert(!rc && word(ENTRY)==table+1 && word(CURSOR)==idx+1);
            for (unsigned i=0;i<16;i++) assert(word(table+4*i)==0x78b0e431+attr);
            direct(side,arg,PRO_GATE_SEEN);
            set(table+60,0);
            direct(side,arg,PRO_GATE_NO_MAPPING);
            set(table+60,0x78b0e431+attr);
            call(0x582fc,0x120000,0x78b06000,0,0);
            assert(word(table+24)==0x78b065b3+attr && word(table+28)==0x78b075b3+attr);
            direct(side,arg,PRO_GATE_SEEN);
        }
    }
    check(uc_mem_write(cpu,SECTIONS,movie,64));
    check(uc_mem_write(cpu,movie[11]-1+24,movie+16,8));
    direct(side,arg,PRO_GATE_SEEN);
    printf("  movie pages %08x %08x %08x, ARM splits and 512-table bound passed\n",
           movie[11],movie[16],movie[17]);
}

static void observer_controls(void) {
    assert(measured[0]==1 && measured[1]==1 && !watch.active && serviced);
    probe=1;
    for (unsigned side=0;side<2;side++) {
        /* The return PC was previously inside a translated task block.
         * Recompile this isolated call with the new stop address. */
        check(uc_ctl_flush_tb(cpu));
        unsigned arg=side?6:1;
        set(PENDING,0);
        put_byte(TRANSITION,side?3:2);
        direct(side,arg,0);
        set(PENDING,side?0x1288:0x1268);
        put_byte(TRANSITION,side?2:3);
        direct(side,arg,0);
        put_byte(TRANSITION,side?3:2);
        if (side) direct(side,5,0);
        put_byte(0x2954960,1); /* Stock prepare returns -14 without calling its service. */
        direct(side,arg,PRO_GATE_SEEN);
        put_byte(0x2954960,0);
        if (movie[11]) movie_controls(side,arg);
        if (occupancy) {
            /* Legal but different counts disable the supplemental copy.
             * Repeat with touched flags and with the 2.13 reset marker. */
            for (unsigned i=0;i<3;i++) {
                unsigned addr=word(RINGS+4*types[i]),n=word(addr+16);
                set(addr+16,n-1);
                direct(side,arg,PRO_GATE_SEEN);
                set(addr+16,n);
                unsigned original=word(addr+20);
                set(addr+20,0xff000100);
                direct(side,arg,PRO_GATE_SEEN);
                set(addr+20,original);
            }
        }
        uint8_t rings[8192];
        check(uc_mem_read(cpu,0x78b06000,rings,sizeof rings));
        check(uc_mem_unmap(cpu,0x78b06000,sizeof rings));
        set(L1,0);
        direct(side,arg,PRO_GATE_NO_MAPPING);
        set(L1,0x120000);
        if (movie[11]) {
            for (unsigned j=0;j<2;j++) {
                unsigned p=movie[11]-1+24+4*j;
                set(p,word(p)^4096);
                direct(side,arg,PRO_GATE_NO_MAPPING);
                set(p,movie[16+j]);
            }
            const unsigned bad[]={0x9fc01,0x120001,0xfffffc01,movie[11]+4};
            for (unsigned j=0;j<sizeof bad/sizeof *bad;j++) {
                set(SECTIONS+44,bad[j]);
                direct(side,arg,PRO_GATE_NO_MAPPING);
            }
            for (unsigned j=0;j<16;j++) set(SECTIONS+4*j,0x78056c12);
        }
        for (unsigned i=0;i<16;i++) {
            set(SECTIONS+4*i,0);
            direct(side,arg,PRO_GATE_NO_MAPPING);
            set(SECTIONS+4*i,0x78056c12);
        }
        check(uc_mem_map(cpu,0x78b06000,sizeof rings,UC_PROT_READ|UC_PROT_WRITE));
        check(uc_mem_write(cpu,0x78b06000,rings,sizeof rings));
        for (unsigned i=0;i<33;i++) {
            unsigned ptr=RINGS+4*i,base=word(ptr),cap=word(base+16);
            set(ptr,UINT32_MAX);
            direct(side,arg,PRO_GATE_BAD_POINTER);
            set(ptr,base);
            set(base+16,161);
            direct(side,arg,PRO_GATE_BAD_COUNT);
            set(base+16,cap);
            set(base+12,cap+1);
            direct(side,arg,PRO_GATE_BAD_COUNT);
            set(base+12,0);
        }
        direct(side,arg,PRO_GATE_SEEN);
    }
    printf("%u isolated observer controls passed, including unmapped guest pages, pointers, "
           "counts, filters, stock error and sentinel returns\n",probes);
}

/* Returning from the first standby leaves transition 1 selected. Repeating
 * 1 -> 1 correctly skips the first mode reset on the second pass. */
static void record_cycle(unsigned omitted_reset) {
    call(0x232ce98,1,0,0,0);
    assert((resets+omitted_reset)==1 && byte_at(MODE)==0);
    call(0x232c040,0,0,0,0);
    step(0x1264,1,1,0);
    assert(starts==1 && (resets+omitted_reset)==2 && byte_at(TRANSITION)==2 && byte_at(MODE)==6);
    expect_idle_rings();
    step(0x126a,1,1,0);
    step(0x128b,1,2,0);
    assert(in_use(22)==2);
    call(0x232c0f4,CALLBACK,0,0,0);
    step(0x1268,3,6,0);
    assert((word(PENDING)&65535)==0x1268 && word(STANDBY_MASK)==2);
    set(STANDBY_COUNT,1);
    step(0x1292,3,6,0);
    assert(word(STANDBY_MASK)==6 && (resets+omitted_reset)==2 && !in_use(22));
    set(STANDBY_COUNT,0);
    step(0x1292,2,0,1);
    assert(!word(STANDBY_MASK) && !word(PENDING) && starts==2 && (resets+omitted_reset)==2);
    assert(byte_at(TRANSITION)==3 && word(CONTEXT-4)==CONTEXT);
    assert(word(CONTEXT+0xf10)==CALLBACK);
    printf("  record lookup type %u class %u limit %u\n",
           byte_at(CONTEXT+0xaf8),byte_at(CONTEXT+0xf49),word(LIMIT));
    assert(byte_at(CONTEXT+0xaf8)==28 && byte_at(CONTEXT+0xf49)==1 && word(LIMIT)==11);
    /* Isolated budget calculation on a synthetic 16-slot count. Restore
     * the stock directory and budget before any other guest code runs. */
    assert(word(dir(28))==22);
    set(dir(28),16);
    call(0x232f110,0,0,0,0);
    assert(word(LIMIT)==5);
    set(dir(28),22);
    call(0x232f110,0,0,0,0);
    assert(word(LIMIT)==11);
    /* Synthetic jump over capture and encoding into the draining substate. */
    put_byte(RECORD,3);
    call(0x232c18c,0,0,0,0);
    step(0x1288,4,0,3);
    assert((word(PENDING)&65535)==0x1288);
    for (unsigned bit=1;bit<=0x400;bit<<=1) if (bit&0x498) {
        set(RECORD_MASK,0x498-bit);
        assert(!call(0x232f768,0,0,0,0) && word(RECORD_MASK)==0x498-bit);
    }
    for (unsigned j=0;j<5;++j) {
        set(RECORD_MASK,0x498);
        set(CONTEXT+counts32[j],1);
        step(0x1289,4,0,3);
        assert(!drained && (resets+omitted_reset)==2 && word(RECORD_MASK)==0x498);
        set(CONTEXT+counts32[j],0);
    }
    set(RECORD_MASK,0x418);
    step(0x1289,1,7,3);
    assert(drained==4 && (resets+omitted_reset)==3 && starts==3 && byte_at(TRANSITION)==2);
    assert(!word(PENDING) && !word(RECORD_MASK) && word(CONTEXT-4)==CONTEXT);
    step(0x126a,1,7,3);
    step(0x128b,1,2,3);
    assert(sent==0x1269);
    step(0x1269,1,2,3);
    assert(sent==0x1295);
    step(0x1295,1,2,0);
    assert(!sent && word(CONTEXT-4)==UINT32_MAX && callbacks==3);
    assert(in_use(22)==2 && !held_at_reset && !wait_at_reset);
    call(0x232c070,0,0,0,0);
    step(0x1265,1,3,0);
    step(0x1292,0,0,0);
    expect_idle_rings();
    assert(events==19 && starts==3 && (resets+omitted_reset)==4 && start_window==1 && restore_window==1);
    printf("%u dispatches, %u starts, %u resets, two windows, %u single-field rejections\n",
           events,starts,resets,rejected);
}

int main(int argc, char **argv) {
    unsigned cycles=1;
    const char *extra_path=NULL;
    if (argc>3 && !strcmp(argv[argc-2],"--supplement")) {
        extra_path=argv[argc-1];
        argc-=2;
    }
    if (argc>3 && !strcmp(argv[argc-2],"--occupancy")) {
        occupancy=strtoul(argv[argc-1],NULL,0);
        assert(occupancy);
        argc-=2;
    }
    if (argc>2 && !strcmp(argv[argc-1],"--consecutive")) { cycles=2; --argc; }
    assert(argc==2 || argc==3 || argc==4);
    setbuf(stdout,NULL);
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0,0x5000000,UC_PROT_ALL));
    check(uc_mem_map(cpu,0x78b06000,8192,UC_PROT_READ|UC_PROT_WRITE));
    FILE *f=fopen(argv[1],"rb");
    assert(f);
    uint8_t buf[65536];
    for (unsigned i=0;i<0x2a00000;i+=sizeof buf) {
        assert(fread(buf,1,sizeof buf,f)==sizeof buf);
        check(uc_mem_write(cpu,i,buf,sizeof buf));
    }
    assert(!fclose(f));
    const unsigned hooks[]={
        SET_MODE, SWITCH, RECEIVE, SEND, CALLBACK, 0x2311548, 0x232c838, 0x232ce3c,
        /* RTOS, logging, address mapping and device operations. */
        0x12b6834,0x12b6884,0x12b6094,0x12b8e88,0x12e40f4,0x25b52b8,
        0x12b92f0,0x12b931c,0x12b93f4,0x11fa240,PREPARE,PREPARE_SERVICE,0x21ea70c,
        0x239ed58,0x2336a24,0x2340e84,0x1296e74,0x239dbc0,0x23120d8,
        0x129d2d8,0x12b479c,0x23322a0,0x2316d94
    };
    connect(hooks,sizeof hooks/sizeof hooks[0]);
    connect(drain,4);
    const unsigned inputs[]={0x01b1e245,0x01b1e24e,0x01b1e634,0x01b1e64a,0x01b1def2};
    for (unsigned i=0;i<5;i++) {
        int v=getchar();
        assert(v!=EOF);
        put_byte(inputs[i],v);
    }
    load_observer();
    assert(getchar()==EOF);
    set(0x399b348,5);
    put_byte(0x1b1dafa,4);
    call(0x232c780,0,0,0,0);
    /* Distinct from the measured five bytes used in the task 36 command. */
    const unsigned modes[]={6,6,6,5,5,8,8,8,6};
    for (unsigned i=0;i<9;++i) {
        put_byte(0x1b1e646,i);
        call(0x232ca3c,0,0,0,0);
        assert(byte_at(TRANSITION+1)==modes[i]);
        assert(call(0x232c4b8,modes[i],0,0,0)==modes[i]);
    }
    put_byte(0x1b1e646,0); /* Synthetic selector consistent with observed mode 6. */
    /* A single warm control starts with a retired link. A real first
     * start reaches the entry observer before the stock reset runs. */
    if (cycles==1) call(0x232f0bc,0,0,0,0);
    else assert(!word(CONTEXT-4));
    call(0x2334514,0,0,0,0);
    call(0x23406a0,0,0,0,0);
    if (getenv("GATE_SHUTDOWN_CASE")) {
        assert(argc==3);
        if (getenv("GATE_FULL_HD")) {   /* Full HD at 59.94p, rate byte 6: stock picks pool mode 0 from the same two settings */
            put_byte(0x1b1e245,7); put_byte(0x1b1e24e,6);
        }
        poweroff((unsigned)atoi(getenv("GATE_SHUTDOWN_CASE")),argv[2]);
        check(uc_close(cpu));
        return 0;
    }
    ProGateLifetime history[2][2];
    ProGateWatch records[2][3][2];
    ProGateOccupancy extra[2][3][2];
    uc_hook link_hook;
    check(uc_hook_add(cpu,&link_hook,UC_HOOK_MEM_WRITE,record_link,NULL,CONTEXT-4,CONTEXT-1));
    for (unsigned i=0;i<cycles;i++) {
        /* Carry every guest byte through the standby exit. Reset only the
         * counters in the host harness before checking the next cycle. */
        if (i) assert(word(CONTEXT-4)==UINT32_MAX);
        measured[0]=measured[1]=0;
        starts=resets=callbacks=drained=events=start_window=restore_window=0;
        rejected=link_writes=0;
        cold_start=cycles==2 && !i;
        record_cycle(i);
        assert(link_writes==4);
        memcpy(history[i],windows,sizeof windows);
        memcpy(records[i],observed,sizeof observed);
        memcpy(extra[i],supplements,sizeof supplements);
    }
    check(uc_hook_del(cpu,link_hook));
    if (cycles==2) {
        assert(history[0][0].context==0 && history[1][0].context==UINT32_MAX);
        assert(!memcmp(history[0]+1,history[1]+1,sizeof *windows));
        ProGateLifetime first=history[0][0];
        first.context=UINT32_MAX;
        assert(!memcmp(&first,history[1],sizeof first));
        if (kit.length) assert(!memcmp(records[0][2],records[1][0],sizeof records[0][2]));
        puts("Two stock starts. First link zero, second retired. Both restores identical.");
    }
    reset_controls();
    if (kit.length) observer_controls();
    check(uc_close(cpu));
    if (argc>=3) {
        FILE *out=fopen(argv[2],"wbx");
        assert(out && fwrite(history,sizeof windows,cycles,out)==cycles && !fclose(out));
    }
    if (argc==4) {
        FILE *out=fopen(argv[3],"wbx");
        assert(kit.length && out && fwrite(records,sizeof observed,cycles,out)==cycles && !fclose(out));
    }
    if (extra_path) {
        FILE *out=fopen(extra_path,"wbx");
        assert(occupancy && out && fwrite(extra,sizeof supplements,cycles,out)==cycles && !fclose(out));
    }
}

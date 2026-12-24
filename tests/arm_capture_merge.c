/* SPDX-License-Identifier: GPL-2.0-only
 * Run with replay_capture_merge.py. LIVE ND, STAR TRAILS and HDR while stock develops the last photo of a press:
 * the packaged code from stock's own call to the RAW-to-YC step, with stock's frame pool, window mapper and key
 * states as ARM code, on real RAFs. The card, the clock and the other tasks are modelled. What must come out is
 * made by the same merge source compiled for this computer, put into the live plane by plain arithmetic here. */
#define main mf_main
#include "arm_multiframe.c"
#undef main
#include <stddef.h>
#include <sys/stat.h>
#include "../payload/src/pro_stk_modes.h"
#include "../payload/src/pro_stack_series.h"
#include "../payload/src/pro_capture.h"
#include "../payload/src/pro_shoot_gate.h"

enum { OPEN=0x012B30B4, READ=0x012B3190, CLOSE=0x012B3320, SEEK=0x012B33D8, PAUSE=0x012B60A4, SAVE=0x02299520, ALLOC=0x02293644,
       MAP=0x02312F18, SILENT=0x7fc0f100, ANSWER=0x7fc0f120, KEYED=0x7fc0f140, STATUS=0x7fc0f200, FILES=0x0fe00000, NOTE_KEY=0x02120334 };
enum { ND=1, PAIR=2, TRAILS=4 };
static struct { const uint8_t *p; size_t size; } files[10000];
static const char *folder[2];
static uint32_t cap, sel, startf, armf, savedf, calls, opened, where, taken_late;
static uint32_t stop_at, stop_id, stop_mod, fail_at, hang_at, deny, allocs, maps_low;
static struct { uint32_t on, back, status, value, key; } due;
static uint32_t deepest, second_at, gate, sleep_state;
enum { UI_MODE_AT=0x01CBFC98 };

static void file(uint32_t n) {
    if (files[n].p) return;
    for (int i=0;i<2;++i) {
        char s[1024]; struct stat st; snprintf(s,sizeof s,"%s/DSCF%04u.RAF",folder[i],n);
        int f=open(s,O_RDONLY); if (f<0) continue;
        assert(!fstat(f,&st));
        const uint8_t *p=mmap(0,(size_t)st.st_size,PROT_READ|PROT_WRITE,MAP_PRIVATE,f,0); assert(p!=MAP_FAILED); close(f);   /* a private copy: the file cannot change */
        files[n].p=p; files[n].size=(size_t)st.st_size;
        return;
    }
}
static void ret(uint32_t v) { set(UC_ARM_REG_R0,v); set(UC_ARM_REG_PC,reg(UC_ARM_REG_LR)); }
static void reply(uint32_t back, uint32_t value, uint32_t result) {
    ++calls; assert(!due.on);
    const uint32_t bad=calls==fail_at;
    due.on=calls!=hang_at; due.back=back; due.status=bad?5:0; due.value=bad?0:value; due.key=calls==stop_at;
    ret(bad?0:result);
}
static void on_card(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)size;(void)u;
    const uint32_t a=reg(UC_ARM_REG_R0), b=reg(UC_ARM_REG_R1), c=reg(UC_ARM_REG_R2), d=reg(UC_ARM_REG_R3);
    if (pc==OPEN) {
        char s[40]={0}; assert(!uc_mem_read(cpu,b,s,39)); unsigned n=0;
        assert(!opened && !c && sscanf(s,"A:\\DCIM\\100_FUJI\\DSCF%4u.RAF",&n)==1);       /* 0: read only */
        file(n);
        if (!files[n].p) { reply(a,0,0); due.status=5; return; }
        opened=calls+1==fail_at?0:n; where=0; reply(a,0,0x5a00);       /* a refused open leaves no file */
    } else if (pc==CLOSE) { assert(b==0x5a00 && opened); opened=0; reply(a,0,1); }
    else if (pc==SEEK) { assert(b==0x5a00 && opened && !d); where=c; reply(a,0,1); }
    else if (pc==READ) {
        assert(b==0x5a00 && opened && c<=65536 && d<0x01000000 && where+c<=files[opened].size);
        check(uc_mem_write(cpu,d,files[opened].p+where,c)); where+=c; reply(a,c,1);
    }
}
/* The merge sleeps: the clock goes on, other tasks work, the card answers. */
static void on_pause(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    put(0x5c104,get(0x5c104)+2);
    if (taken_late && !--taken_late) put(cap+offsetof(ProCapture,taken),get(cap+offsetof(ProCapture,count)));
    if (!due.on) { ret(0); return; }
    due.on=0;
    set(UC_ARM_REG_R0,due.status); set(UC_ARM_REG_R1,due.value); set(UC_ARM_REG_R2,due.back);
    if (due.key && stop_id==0xffff) put8(0x01CBFC9B,14);        /* the camera changes its mode */
    else if (due.key) { put(0x01cb6b70,stop_id); put(0x01cb6b74,0); put(0x01cb6b78,stop_mod); set(UC_ARM_REG_PC,KEYED); return; }
    set(UC_ARM_REG_PC,ANSWER);
}
static uint32_t save_number, save_packed, save_fails;
/* Stock's save after its displaced first instruction. It leaves the name in the job and the status with the caller. */
static void on_save(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    char s[32]; snprintf(s,sizeof s,"?:\\DCIM\\100_FUJI\\DSCF%04u",save_number);
    assert(reg(UC_ARM_REG_R1)==2); check(uc_mem_write(cpu,J+0x5141,s,sizeof s)); put8(reg(UC_ARM_REG_R3),save_fails?5:0);
    const uint32_t sp=reg(UC_ARM_REG_SP); set(UC_ARM_REG_R0,1); set(UC_ARM_REG_PC,get(sp+32)); set(UC_ARM_REG_SP,sp+36);
}
static void on_alloc(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    if (reg(UC_ARM_REG_R2)<0x20) return;
    if (++allocs<=deny) ret(0);
}
/* Stock's locks, by number: 0x79 the memory table, 0x8F the window table. Whoever goes on must have given them back. */
static int lock_held[256];
static void on_lock(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)size;(void)u; const uint32_t n=reg(UC_ARM_REG_R0)&255; if (pc==0x12b6834) ++lock_held[n]; else --lock_held[n];
}
/* Places that stock's mapper refuses, put into stock's own table for window number odd_at of ours. The mapper says no before it takes its
 * lock, but it reports a system error (0x02311548). So it must not be asked at all. */
enum { ODD_NONE, ODD_PAGE, ODD_16M, ODD_GIGABYTE, ODD_ABOVE, ODD_STATE, ODD_CORES };
static uint32_t odd, odd_at, odd_asked, odd_row, odd_was[2];
static void on_place(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    static const uint32_t to[][2]={{0,0},{0x89000800u,0},{0x89879000u,0},{0xba000000u,0},{0,2},{0x89000000u,0},{0x89000000u,0}};
    if (!odd || reg(UC_ARM_REG_R7)!=0x21+odd_at) return;
    odd_row=reg(UC_ARM_REG_R0); assert(odd_row); ++odd_asked;
    odd_was[0]=get(odd_row+8); odd_was[1]=get(odd_row+12); put(odd_row+8,to[odd][0]); put(odd_row+12,to[odd][1]);
    if (odd==ODD_STATE) put8(LEASE,1);
}
static void on_free(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    if (odd_row) { put(odd_row+8,odd_was[0]); put(odd_row+12,odd_was[1]); odd_row=0; put8(LEASE,2); }
}
static void on_enter(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    if (odd==ODD_CORES && odd_row) { ret(0xffffffffu); return; }        /* the control: a no from below the lock */
    on_map(uc,pc,size,u);
}
/* Low memory has no window. Stock gives its own address. */
static uint32_t low_at[4];
static void on_low_map(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    const uint32_t lo=reg(UC_ARM_REG_R2); unsigned i=0;
    if (reg(UC_ARM_REG_R3) || lo>=0x86000000u || reg(UC_ARM_REG_LR)>=0x01000000u || reg(UC_ARM_REG_LR)<0xe00000u) return;
    while (low_at[i]) assert(++i<4);
    check(uc_mem_map_ptr(cpu,lo,13u<<24,UC_PROT_READ|UC_PROT_WRITE,planes[plane_of(lo)].p)); low_at[i]=lo; ++mapped; ++maps_low;
}
static void on_unmap_any(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    const uint32_t va=get(reg(UC_ARM_REG_R1));
    for (unsigned i=0;i<4;++i) if (va && low_at[i]==va) { check(uc_mem_unmap(cpu,va,13u<<24)); low_at[i]=0; --mapped; return; }
    on_unmap(uc,pc,size,u);
}
static void on_stack(uc_engine *uc, uc_mem_type k, uint64_t a, int n, int64_t v, void *u) {
    (void)uc;(void)k;(void)n;(void)v;(void)u; if ((uint32_t)a<deepest) deepest=(uint32_t)a;
}
static uint32_t field(size_t at) { return get(cap+(uint32_t)at); }
#define F(n) field(offsetof(ProCapture,n))
static void key(uint32_t id, uint32_t mod) { put(0x01cb6b70,id); put(0x01cb6b74,0); put(0x01cb6b78,mod); CALL(NOTE_KEY); }

/* The save of one photo, through the hook in stock's save. */
static void saved(uint32_t n) {
    save_number=n; put8(J+0x5141,0); put8(J+0x4195,0); put8(J+0x906,2); put8(J+0x935,0); put8(J+0xc87,(uint8_t)save_packed);
    put(0x7fc09100,0); assert(CALL(savedf,J,2,0x7fc09140,0x7fc09100)==1);
}

/* The same merge source on this computer. */
static uint32_t base, order;
static uint32_t rd(void *u, uint32_t f, uint32_t a, uint32_t n, void *to) {
    (void)u; const uint32_t k=base+(order?1-f:f); if (a+(size_t)n>files[k].size) return 0; memcpy(to,files[k].p+a,n); return 1;
}
static uint32_t never(void *u) { (void)u; return 0; }
static uint16_t *want; static StkInfo info;
static uint32_t reference(uint32_t mode, uint32_t opt, uint32_t first, uint32_t swap) {
    static void *w; if (!w) assert(!posix_memalign(&w,4096,PLANE) && !posix_memalign((void**)&want,4096,PLANE));
    base=first; order=swap; const uint32_t k=first+swap; for (uint32_t i=0;i<1u<<opt;++i) file(first+i);
    const uint32_t c=pro_stk_cfa_at(files[k].p); uint32_t touched;
    assert(!pro_stk_header(files[k].p,65536,files[k].p+c,4096,&info));
    memcpy(want,files[k].p+info.strip,(size_t)STK_FILE_H*STK_PITCH);
    const StkHost h={0,rd,never,0};
    return pro_stk_merge(mode==PAIR?&pro_stk_pair:mode==TRAILS?&pro_stk_bright:&pro_stk_mean,1u<<opt,opt,want,STK_FILE_H,0,w,PLANE,&h,&touched);
}
static uint64_t fnv(const void *p, size_t n) { uint64_t h=14695981039346656037u,v; for (size_t i=0;i+8<=n;i+=8) { memcpy(&v,(const char*)p+i,8); h=(h^v)*1099511628211u; } return h; }

static void result_right(uint32_t k) {
    const uint32_t up=16-info.bits;
    for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=0;x<WIDTH;++x) {
        const uint32_t c=((y+1)&1)*2+(x&1), s=want[(y+1)*LINE+x], top=0xffffu>>up;
        int64_t v=((int64_t)s<<up)+(info.black[c]?(int64_t)black[c]-((int64_t)info.black[c]<<up):0);
        if (!s || v<0) v=0;
        if (s>=top || v>0xffff) v=top<<up;
        if (raw[at(y,x)]!=v) { fprintf(stderr,"row %u column %u: %u, must be %lld\n",y,x,raw[at(y,x)],(long long)v); exit(1); }
    }
    margins(k);
}

static struct { const char *what; } now;
static unsigned rows_used(void) { unsigned n=0; for (unsigned i=0;i<512;++i) n+=(get(POOL+i*56)&0xffff)!=0; return n; }
/* One press. Returns why there is no result. good: the result must be there. */
static uint32_t shoot_series(uint32_t mode, uint32_t opt, uint32_t first, uint32_t late, uint32_t good) {
    const uint32_t n=1u<<opt, total=mode==PAIR?1:n+1;
    calls=allocs=opened=0; due.on=0; taken_late=0; deepest=SP; put8(0x01CBFC9B,0);
    key(6,0x800); key(0x3001,0); key(0xa,0x800); key(7,0); key(8,0);                    /* both button steps are down */
    drive=mode==PAIR?5:0; put8(0x01c97ebc,drive);
    assert(CALL(sel,mode,opt)==1);
    const uint32_t before=F(ended);
    assert(CALL(startf,drive,1)==total);
    /* The originals. Stock's call for them goes through the same hook and nothing may happen. */
    for (uint32_t i=0;i<n;++i) {
        if (i<2) { job(); fill(1); const uint32_t c0=calls; site(SITE,YC); assert(calls==c0 && F(state)==1); untouched(1); job_end(); }
        else put(cap+offsetof(ProCapture,frames),i+1);
        if (!(late && i==n-1)) saved(first+i);
        else taken_late=300;
    }
    if (mode!=PAIR) { CALL(armf); assert(F(state)==2); }
    /* The gate as it is once the last photo is in work (replay_capture_gate.py takes it there): stock has both keys up. */
    put8(gate+offsetof(ShootGate,series),3); put8(gate+offsetof(ShootGate,held),0); put8(gate+offsetof(ShootGate,mute),0); put8(gate+offsetof(ShootGate,eat),3); put(sleep_state,0); put8(UI_MODE_AT,3);
    if (late) { put(cap+offsetof(ProCapture,number),first+n-1); }
    job(); fill(2); const unsigned rows=rows_used(), m0=mapped; maps_low=0;
    deepest=SP; const double s=site(SITE,YC); const uint32_t depth_=SP-deepest;
    assert(F(state)==0 && F(ended)==before+1 && (!opened || hang_at) && !due.on);
    assert(rows_used()==rows && mapped==m0);                                            /* memory and windows are back */
    if (odd!=ODD_CORES) assert(!lock_held[0x8f] && !lock_held[0x79]);                              /* so are stock's locks */
    const uint32_t why=F(why);
    if (good) {
        if (why) { fprintf(stderr,"%s: why %u result %u code %d\n",now.what,why,F(result),(int)F(code)); exit(1); }
        result_right(2); assert(!F(open));
        site(PACK,PACKED); result_right(2);
    } else untouched(2);
    job_end();
    printf("  %s: %s, %u card requests, stack %u bytes, low windows %u, host %.0f s\n",now.what,good?"every sample right":"ordinary photo",calls,depth_,maps_low,s);
    assert(depth_<0x900);
    return why;
}

static void good_cases(void) {
    static const struct { const char *what; uint32_t mode, opt, first; } k[]={
        {"LIVE ND 2, ISO 8000",ND,1,1066},{"LIVE ND 4, ISO 1600",ND,2,1074},{"LIVE ND 8, ISO 8000",ND,3,1066},{"LIVE ND 16, ISO 1600",ND,4,1074},
        {"STAR TRAILS 8, ISO 8000",TRAILS,3,1066},{"STAR TRAILS 4, ISO 1600",TRAILS,2,1074}};
    for (unsigned i=0;i<sizeof k/sizeof *k;++i) {
        now.what=k[i].what; assert(!reference(k[i].mode,k[i].opt,k[i].first,0));
        printf("  reference %016llx\n",(unsigned long long)fnv(want,(size_t)STK_FILE_H*STK_PITCH));
        shoot_series(k[i].mode,k[i].opt,k[i].first,i==1,1);
    }
    /* Another black level in the last photo than in the files. */
    const uint32_t was[4]={black[0],black[1],black[2],black[3]};
    black[0]=4090; black[1]=4099; black[2]=4104; black[3]=4085; now.what="LIVE ND 2, own black levels";
    assert(!reference(ND,1,1066,0)); shoot_series(ND,1,1066,0,1); memcpy(black,was,sizeof was);
}
static void copy(uint32_t from, uint32_t to) {
    file(from); assert(files[from].p); if (files[to].p) munmap((void*)files[to].p,files[to].size);
    uint8_t *p=mmap(0,files[from].size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0); assert(p!=MAP_FAILED);
    memcpy(p,files[from].p,files[from].size); files[to].p=p; files[to].size=files[from].size;
}
static void hdr_cases(void) {
    const uint32_t a=reference(PAIR,1,1063,0), b=a?reference(PAIR,1,1063,1):0;
    printf("  HDR on this computer: result %u%s\n",a?b:a,a?", second photo first":""); assert(!a || !b);
    now.what="HDR, files as taken"; shoot_series(PAIR,1,1063,1,1);
    copy(1063,9001); copy(1064,9000);
    const uint32_t e=reference(PAIR,1,9000,0), f=e?reference(PAIR,1,9000,1):0; assert(!e || !f);
    printf("  the other order: result %u%s\n",e?f:e,e?", second photo first":"");
    now.what="HDR, the other order"; shoot_series(PAIR,1,9000,0,1);
    assert((!a)!=(!e));                                                                  /* one of the two was turned round */
    now.what="HDR, two equal photos"; { const uint32_t w=shoot_series(PAIR,1,1066,0,0); printf("    why %u\n",w); assert(w); }
}
/* The ISO 8000 photos and the bracket are 14-bit files, the ISO 1600 ones 16-bit: the cases above cover both. */
static void depth_case(void) {
    static const uint32_t n[]={1063,1066,1074}, bits[]={14,14,16};
    for (unsigned i=0;i<3;++i) { StkInfo f; file(n[i]); const uint8_t *p=files[n[i]].p; assert(!pro_stk_header(p,65536,p+pro_stk_cfa_at(p),4096,&f) && f.bits==bits[i]); }
    puts("  both 14-bit and 16-bit files were merged");
}
static void stop_cases(void) {
    static const struct { const char *what; uint32_t id, mod, why; } k[]={ {"half press",7,0,32},{"full press",8,0,32},{"PLAY",0xa,0,32},
        {"power key",6,0,32},{"battery or ring off",0x2004,0,32},{"card door",0x2032,0,32},{"mode change",0xffff,0,32} };
    uint32_t w; char s[80]; now.what=s;
    for (unsigned i=0;i<sizeof k/sizeof *k;++i) for (unsigned j=0;j<2;++j) {
        const uint32_t at_=j?2500:60;
        stop_id=k[i].id; stop_mod=k[i].mod; stop_at=at_; snprintf(s,sizeof s,"%s at request %u",k[i].what,at_);
        if (i<2) { stop_at=20; stop_mod=0x800; second_at=at_; }                          /* let go at 20, pressed again later */
        w=shoot_series(ND,2,1074,0,0); assert(!second_at);
        if (w!=k[i].why) { printf("why %u\n",w); exit(1); }
        put8(0x01CBFC9B,0); key(0x2032,0x800); key(0x2006,0); key(0x3001,0);
    }
    stop_at=0;
}
static void on_second(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    if (second_at && calls==second_at-1) { stop_at=second_at; stop_mod=0; second_at=0; }
}
static void release_case(void) {
    now.what="both button steps let go while it merges"; assert(!reference(ND,1,1066,0));
    stop_at=30; stop_id=8; stop_mod=0x800; shoot_series(ND,1,1066,0,1); stop_at=30; stop_id=7; shoot_series(ND,1,1066,0,1); stop_at=0;
}
static void mapper_case(void) {
    static const char *const name[]={"","a place off the 4 KB page","a place off the 16 MB step","a place across a gigabyte","a place above 8 GB","the mapper is not ready","control, a no from below the lock"};
    char s[80]; now.what=s;
    assert((get(LEASE)&255)==2);
    for (odd=ODD_PAGE;odd<=ODD_CORES;++odd) for (odd_at=0;odd_at<2;++odd_at) {
        snprintf(s,sizeof s,"%s, window %u",name[odd],odd_at+1); odd_asked=0;
        const uint32_t w=shoot_series(ND,1,1066,0,0); assert(w==PRO_SER_SAY_MEMORY && odd_asked==1);
        printf("    stock errors %u, lock 0x8F held %d\n",stock_errors,lock_held[0x8f]);
        if (odd==ODD_CORES) { assert(lock_held[0x8f]==1 && stock_errors==1); lock_held[0x8f]=0; stock_errors=0; }
        else assert(!lock_held[0x8f] && !lock_held[0x79] && !stock_errors);
    }
    odd=0; now.what="the next series"; assert(!reference(ND,1,1066,0)); shoot_series(ND,1,1066,0,1);
}
static void refusal_cases(void) {
    uint32_t w;
    now.what="card error in the second photo"; fail_at=3400; w=shoot_series(ND,1,1066,0,0); printf("    why %u\n",w); assert(w==PRO_SER_SAY_CARD); fail_at=0;
    now.what="card error at the first request"; fail_at=1; w=shoot_series(ND,1,1066,0,0); printf("    why %u\n",w); assert(w); fail_at=0;
    now.what="a photo is gone"; w=shoot_series(ND,3,1069,0,0); printf("    why %u\n",w);  /* 1074 to 1076 are other pictures */ assert(w);
    now.what="no such file"; w=shoot_series(ND,1,1090,0,0); printf("    why %u\n",w); assert(w==PRO_SER_SAY_MISSING);
    now.what="memory comes late"; deny=50; assert(!reference(ND,1,1066,0)); shoot_series(ND,1,1066,0,1);
    now.what="no memory"; deny=1u<<30; w=shoot_series(ND,1,1066,0,0); printf("    why %u\n",w); assert(w==PRO_SER_SAY_MEMORY && !calls); deny=0;
    now.what="other exposure in the series"; w=shoot_series(ND,1,1065,0,0); printf("    why %u\n",w); assert(w==PRO_SER_SAY_NO_MATCH);
    now.what="compressed RAW"; save_packed=1; w=shoot_series(ND,1,1066,0,0); assert(w==PRO_SER_SAY_PACKED && !calls); save_packed=0;
    now.what="a save that failed"; save_fails=1; w=shoot_series(ND,1,1066,0,0); printf("    why %u\n",w); assert(w && !calls); save_fails=0;
    black[2]=1000; now.what="odd black level"; w=shoot_series(ND,1,1066,0,0); assert(w && !calls); black[2]=4096;
}
/* Last: the card never answers, and nothing of ours touches the card after that. */
static void hang_case(void) {
    now.what="the card does not answer"; hang_at=900; uint32_t w=shoot_series(ND,1,1066,0,0); printf("    why %u\n",w); assert(w==PRO_SER_SAY_RESTART || w==PRO_SER_SAY_CARD || w==PRO_SER_SAY_BUSY); hang_at=0;
    const uint32_t was=F(ended); calls=0;
    assert(!CALL(startf,0,1) && !F(state) && F(ended)==was+1 && F(why)==PRO_SER_SAY_RESTART && !calls);
    puts("  the next press after that: an ordinary photo, and why");
}
int main(int c, char **v) {
    /* ram plane tests trace menu value folder folder cap select start arm saved, then file@address or word=value */
    assert(c>14); setvbuf(stdout,0,_IOLBF,0);
    trace=strtoul(v[4],0,0); menu=strtoul(v[5],0,0); value=strtoul(v[6],0,0); folder[0]=v[7]; folder[1]=v[8];
    uint32_t *const to[]={&cap,&sel,&startf,&armf,&savedf}; for (int i=0;i<5;++i) *to[i]=strtoul(v[9+i],0,0);
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu)); check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0,0x4680000,UC_PROT_ALL)); check(uc_mem_map(cpu,J,0x200000,UC_PROT_READ|UC_PROT_WRITE|UC_PROT_EXEC));
    check(uc_mem_map(cpu,FILES,0x1000,UC_PROT_ALL));
    bytes(v[1],0,0x4680000);
    for (int i=14;i<c;++i) { char *s=strchr(v[i],'@'); if (s) { *s=0; bytes(v[i],strtoul(s+1,0,0),0x100000); } else { s=strchr(v[i],'='); assert(s); put(strtoul(v[i],0,0),strtoul(s+1,0,0)); } }
    gate=strtoul(getenv("CAP_SG"),0,0); sleep_state=strtoul(getenv("CAP_SS"),0,0);
    put(0x898ff8,strtoul(getenv("CAP_UI"),0,0));                                             /* the slot in use */
    static const uint32_t os[]={0x12b6834,0x12b6884,0x12b6094,0x12b64bc,0x12b65ac,0x12b6624,0x119e224,0x12e40f4,0x12b7148,0x12b712c,0x12b720c,0x23221c8,0x12b92f0,
                                0x12b9054,0x12b90d4,0x5921c,0x49220,0x59234,0x2312128,0x20ac5f8,0x2123e70,0x12cb064,0x1296e74};
    for (unsigned i=0;i<sizeof os/4;++i) { put(os[i],0xe3a00000); put(os[i]+4,0xe12fff1e); }
    put(0x2311548,0xe12fff1e);                                                            /* the report itself, see on_error */
    put(0x012B2664,0xe3a00004); put(0x012B2668,0xe12fff1e);                               /* the card is mounted */
    put(0x0210098C,0xe3a00000); put(0x02100990,0xe12fff1e);                               /* a photo is in work */
    static const uint32_t say[]={0xE92D4010,0xE12FFF32,0xE8BD8010}; check(uc_mem_write(cpu,ANSWER,say,sizeof say));
    /* As stock's event loop: the hook in the UI task first, then stock's note of the keys on what it left. Then the card's answer.
     * push {r0-r4,lr}; ldr r3,=hook; blx r3; ldr r3,=note; blx r3; pop {r0-r3}; blx r2; pop {r4,pc} */
static const uint32_t keyed_[]={0xE92D401F,0xE59F3014,0xE12FFF33,0xE59F3010,0xE12FFF33,0xE8BD000F,0xE12FFF32,0xE8BD8010,0,NOTE_KEY};
    uint32_t keyed[10]; memcpy(keyed,keyed_,sizeof keyed); keyed[8]=(uint32_t)strtoul(getenv("CAP_GATE"),0,0); check(uc_mem_write(cpu,KEYED,keyed,sizeof keyed));
    uc_hook h[24]; unsigned k=0;
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_enter,0,0x12b931cul,0x12b931cul));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_lock,0,0x12b6834ul,0x12b6834ul));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_lock,0,0x12b6884ul,0x12b6884ul));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_free,0,0x229263cul,0x229263cul));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_place,0,0x2291becul,0x2291becul));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_unmap_any,0,0x2313520ul,0x2313520ul));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_error,0,0x2311548ul,0x2311548ul));
    for (unsigned i=0;i<4;++i) { static const uint32_t a[]={OPEN,READ,CLOSE,SEEK}; check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_card,0,(uint64_t)a[i],(uint64_t)a[i])); }
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_second,0,(uint64_t)PAUSE,(uint64_t)PAUSE));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_pause,0,(uint64_t)PAUSE,(uint64_t)PAUSE));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_save,0,(uint64_t)SAVE,(uint64_t)SAVE));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_alloc,0,(uint64_t)ALLOC,(uint64_t)ALLOC));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_CODE,on_low_map,0,(uint64_t)MAP,(uint64_t)MAP));
    check(uc_hook_add(cpu,&h[k++],UC_HOOK_MEM_WRITE,on_stack,0,(uint64_t)SP-0x8000,(uint64_t)SP-1));
    int f=open(v[2],O_RDONLY); assert(f>=0); photo=mmap(0,8754ul*PITCH,PROT_READ,MAP_PRIVATE,f,0); assert(photo!=MAP_FAILED);
    put(0x5c104,1000); put(0x5b624,0x120000);
    put(0x00E7D554,FILES); put(0x00F7D554,FILES+0x80); put(0x019D6F9C,0); put(0x019D6FA0,1); put(0x019D7270,0x00E20400); put(0x019D7274,0x00F20400);
    put8(0x01CC0036,0); put(0x01CBF518,0); put(0x01CC27BC,0);
    CALL(0x02293CF8,0); CALL(0x022912A4,0);
    for (char *s=strtok(v[3],","); s; s=strtok(0,",")) {
        printf(" %s\n",s);
        if (!strcmp(s,"good")) good_cases(); else if (!strcmp(s,"hdr")) hdr_cases(); else if (!strcmp(s,"depth")) depth_case();
        else if (!strcmp(s,"stop")) stop_cases(); else if (!strcmp(s,"release")) release_case(); else if (!strcmp(s,"refuse")) refusal_cases();
        else if (!strcmp(s,"mapper")) mapper_case();
        else if (!strcmp(s,"hang")) hang_case(); else assert(!"unknown test");
    }
    assert(!stock_errors); return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Run with replay_multiframe.py. Stock 2.13 RAM image, stock frame pool and
 * stock window mapper run as ARM code beside the packaged slot. Only OS calls
 * are simulated. Host memory backs each window only while its lease lives.
 * No camera, DMA or file writer. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "../payload/src/pro_multiframe.h"

enum { PITCH=23616, LINE=11808, WIDTH=11664, HEIGHT=8749, ROWS=8921, PLANE=ROWS*PITCH, TOP=71,
       J=0x7fb00000, D=J+0x38, END=0x7fc0f000, SITE=0x02304658, YC=0x0229C424,
       PACK=0x022F7B08, PACKED=0x022984DC, UI=0x020acb0c, POOL=0x0399FBD0, LEASE=0x034E1768 };
static uint32_t SP=0x7fc08000;     /* top of the calling task's stack */
static uc_engine *cpu;
#include "stock_store.h"
static const uint16_t *photo;     /* 8754 rows, first one at plane row 70 */
static uint16_t *raw;
static uint32_t black[4]={4096,4096,4096,4096};
static uint32_t ui_only, menu, value, trace, ui_state, tag=0x111, rawva, handle, drive, depth=91;
static struct { uint64_t pa; uint8_t *p; uint32_t live; } planes[64];
static struct { uint32_t va, plane, len; } maps[8];
static uint32_t job_group=1;
static unsigned mapped, held, stock_errors, fixed_maps;
static ProMfTrace t;

static void check(uc_err e) { if (e) { fprintf(stderr,"Unicorn: %s\n",uc_strerror(e)); abort(); } }
static uint32_t get(uint32_t a) { uint32_t v; check(uc_mem_read(cpu,a,&v,4)); return v; }
static void put(uint32_t a, uint32_t v) { check(uc_mem_write(cpu,a,&v,4)); }
static void put8(uint32_t a, uint8_t v) { check(uc_mem_write(cpu,a,&v,1)); }
static uint32_t reg(int r) { uint32_t v; check(uc_reg_read(cpu,r,&v)); return v; }
static void set(int r, uint32_t v) { check(uc_reg_write(cpu,r,&v)); }

static uint32_t call(uint32_t fn, const uint32_t *a, unsigned n) {
    static const int r[]={UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3};
    for (unsigned i=0;i<n;++i) if (i<4) set(r[i],a[i]); else put(SP+(i-4)*4,a[i]);
    set(UC_ARM_REG_SP,SP); set(UC_ARM_REG_LR,END);
    uc_err e=uc_emu_start(cpu,fn,END,0,0);
    if (e || reg(UC_ARM_REG_PC)!=END) fprintf(stderr,"call %x stopped at %x lr %x r0-3 %x %x %x %x\n",fn,reg(UC_ARM_REG_PC),reg(UC_ARM_REG_LR),reg(UC_ARM_REG_R0),reg(UC_ARM_REG_R1),reg(UC_ARM_REG_R2),reg(UC_ARM_REG_R3));
    check(e); assert(reg(UC_ARM_REG_PC)==END);
    return reg(UC_ARM_REG_R0);
}
#define CALL(fn,...) call(fn,(uint32_t[]){__VA_ARGS__},sizeof((uint32_t[]){__VA_ARGS__})/4)

static unsigned plane_of(uint64_t pa) {
    unsigned i=0;
    for (;i<64 && planes[i].p;++i) if (planes[i].pa==pa) return i;
    assert(i<64);
    planes[i].pa=pa;
    planes[i].p=mmap(0,14u<<24,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(planes[i].p!=MAP_FAILED);
    return i;
}

/* Stock 0x012B931C then writes the real page table words itself. */
static void on_map(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    if (fixed_maps) return;      /* a mode change maps stock's own fixed areas, which nothing here reads */
    uint32_t va=reg(UC_ARM_REG_R0), len=get(reg(UC_ARM_REG_SP));
    uint64_t pa=(uint64_t)reg(UC_ARM_REG_R3)<<32|reg(UC_ARM_REG_R2);
    {
        unsigned i=0, p=plane_of(pa);
        assert((len==13u<<24 || len==1u<<24) && !(pa&0xffffff));
        while (i<8 && maps[i].va) { assert(va>=maps[i].va+maps[i].len || va+len<=maps[i].va); ++i; }
        assert(i<8);
        check(uc_mem_map_ptr(cpu,va,len,UC_PROT_READ|UC_PROT_WRITE,planes[p].p));
        maps[i].va=va; maps[i].plane=p; maps[i].len=len; ++mapped;
    }
}
static uint64_t low_block;       /* our HDR JPEG block, when stock gave it low memory */
static void on_unmap(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u;
    uint32_t va=get(reg(UC_ARM_REG_R1)), i=0;
    if (va && va==low_block) return;       /* low memory has no window, so it stays visible. groups() removes it */
    if (va && va<0x80000000u) { check(uc_mem_unmap(cpu,va,14u<<24)); --mapped; return; }   /* a low RAW, see job() */
    while (i<8 && maps[i].va!=va) ++i;
    assert(i<8);
    check(uc_mem_unmap(cpu,va,maps[i].len));
    maps[i].va=0; --mapped;
}
static uint64_t insns;
static void on_block(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)u; insns+=size/4;
}
static void on_error(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u; ++stock_errors;
    char m[48]={0}; (void)uc_mem_read(cpu,reg(UC_ARM_REG_R0),m,47); printf("    stock error: %s from %x\n",m,reg(UC_ARM_REG_LR));
}

static unsigned mine(void) {
    unsigned n=0;
    for (unsigned i=0;i<512;++i) n+=(get(POOL+i*56)&0xffff)==0x7ff0;
    return n;
}
static void read_trace(void) { check(uc_mem_read(cpu,trace,&t,sizeof t)); assert(!(t.sequence&1)); }

static void job(void) {
    uint32_t open[]={0x7fc09000,0x1b,1,PLANE,1,job_group,0};
    put(0x7fc09000,tag); put(0x7fc09004,0); put(0x7fc09008,1);
    assert(call(0x02293644,open,7)==1);
    uint32_t r=0;
    while (r<512 && get(POOL+r*56)!=(tag|0x011b0000)) ++r;
    assert(r<512);
    r=POOL+r*56;
    uint32_t lo=get(r+16), hi=get(r+20);
    raw=(uint16_t*)planes[plane_of((uint64_t)hi<<32|lo)].p;
    /* The two values the camera showed for its one RAW row. */
    static unsigned once;
    if (!once++) printf("Stock pool gave RAW index %u at %x%08x, pitch %u, rows %u\n",get(r+4),hi,lo,get(r+36),get(r+44));
    assert(CALL(0x02312F18,12,0,lo,hi,PLANE,1,0x7fc09010,0x7fc09014)==0);
    rawva=get(0x7fc09010); handle=get(0x7fc09014);
    if (rawva<0x80000000u) {      /* stock leaves low memory at its own address and writes no table entry */
        assert(!hi && rawva==lo);
        check(uc_mem_map_ptr(cpu,rawva,14u<<24,UC_PROT_READ|UC_PROT_WRITE,(uint8_t*)raw)); ++mapped;
    }
    uint64_t pa=((uint64_t)hi<<32|lo)+TOP*PITCH;
    /* Word 0 is the memory group, copied with the rest from the pool row (0x02293804). */
    uint32_t d[]={get(r+8),rawva,(uint32_t)pa,pa>>32,lo,hi,HEIGHT*PITCH,PITCH,WIDTH*2,HEIGHT,0x50000001,0};
    check(uc_mem_write(cpu,D,d,sizeof d));
    put(J+0x2c,tag); put8(J+0x906,2); put8(J+0x8d8,0); put8(J+0xe8c,1); put8(J+0xe90,depth); put8(J+0xc87,1);
    put8(J+0xd45,1); for (unsigned i=0;i<4;++i) put(J+0xed0+i*4,black[i]<<9);   /* stock's black level of this frame */
    put8(0x02fecd64,9); put8(0x01c97ebc,drive);
    /* Stock's mark for a photo being taken or saved, as read on the camera: bit 0x2000 for a single
     * photo, bit 8 for a bracket and CH. Its memory manager notes 7 while Playback has the full layout. */
    put(0x01cbf4d8,drive?8:0x2000); put(0x01878010,1);
}
static void job_end(void) {
    assert(CALL(0x02313520,handle,0x7fc09010)==0);
    put(0x7fc09000,tag);
    CALL(0x0229263C,0x7fc09000,0x1b,1,0);
    if (!mine()) for (unsigned i=0;i<64 && planes[i].p;++i) madvise(planes[i].p,14u<<24,MADV_FREE);
}

/* From the patched stock call to the stock target, all arguments intact. */
static double site(uint32_t start, uint32_t stop) {
    static const int r[]={UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,UC_ARM_REG_R4,UC_ARM_REG_R11,UC_ARM_REG_SP};
    uint32_t early=start==SITE, a[]={J,early?D:0,early?0:D,SP+0x98,0x12345678,SP+0xec,SP}, f[32]={0x111,0x222,0x333,5,0x444,1};
    uint32_t before[12],after[12],g[32];
    f[25]=handle;
    check(uc_mem_write(cpu,SP,f,sizeof f)); check(uc_mem_read(cpu,D,before,sizeof before));
    for (unsigned i=0;i<7;++i) set(r[i],a[i]);
    clock_t c=clock();
    uc_err e=uc_emu_start(cpu,start,stop,0,0);
    if (e) fprintf(stderr,"site stopped at %x lr %x\n",reg(UC_ARM_REG_PC),reg(UC_ARM_REG_LR));
    check(e);
    assert(reg(UC_ARM_REG_PC)==stop && reg(UC_ARM_REG_LR)==start+4);
    for (unsigned i=0;i<7;++i) assert(reg(r[i])==a[i]);
    check(uc_mem_read(cpu,SP,g,sizeof g)); assert(!memcmp(f,g,sizeof g));
    check(uc_mem_read(cpu,D,after,sizeof after)); assert(!memcmp(before,after,sizeof after));
    return (double)(clock()-c)/CLOCKS_PER_SEC;
}

static uint32_t mix(uint32_t i, uint32_t k) { return ((i*2654435761u) ^ (k*0x9E3779B1u))*0x85ebca6bu>>26; }
static uint16_t sample(uint32_t i, uint32_t k) {   /* photo plus frame noise */
    uint32_t v=photo[i]+mix(i,k);
    return v>65535?65535:(uint16_t)v;
}
/* One pass writes a whole frame, so little memory stays busy on the host. */
static uint16_t (*scene)(uint32_t y, uint32_t x, uint32_t k);
static void fill(uint32_t k) {
    memset(raw,0x5a,70*PITCH);
    for (uint32_t y=0;y<8754;++y) for (uint32_t x=0;x<LINE;++x) {
        uint32_t i=y*LINE+x;
        raw[70*LINE+i]=scene && y && y<=HEIGHT && x<WIDTH ? scene(y-1,x,k) : sample(i,k);
    }
    memset(raw+8824*LINE,0x5a,(ROWS-8824)*PITCH);
}
static inline uint32_t at(uint32_t y, uint32_t x) { return (y+TOP)*LINE+x; }
static inline uint32_t src(uint32_t y, uint32_t x) { return (y+1)*LINE+x; }  /* index into photo */

static void untouched(uint32_t k) {
    for (uint32_t i=0;i<8754u*LINE;++i) assert(raw[70*LINE+i]==sample(i,k));
}
static void margins(uint32_t k) {
    for (uint32_t i=0;i<70*LINE;++i) assert(raw[i]==0x5a5a);
    for (uint32_t i=8824*LINE;i<ROWS*LINE;++i) assert(raw[i]==0x5a5a);
    for (uint32_t x=0;x<LINE;++x) assert(raw[70*LINE+x]==sample(x,k));
    for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=WIDTH;x<LINE;++x) assert(raw[at(y,x)]==sample(src(y,x),k));
}
static void choose(uint32_t disp, uint32_t opt) {
    assert(CALL(menu,disp,opt,0)==1);
    assert(CALL(value,disp-0x7d5)==opt);
}
static double shoot(uint32_t want) {
    insns=0;
    double s=site(SITE,YC);
    read_trace();
    if (getenv("MF_COUNT")) printf("  mode %u frame %u result %u: %llu ARM instructions\n",t.mode,t.count,want,(unsigned long long)insns);
    if (t.result!=want) { fprintf(stderr,"result %u wanted %u, mode %u count %u\n",t.result,want,t.mode,t.count); abort(); }
    assert(mapped==1+held);
    return s;
}
static void event(uint32_t id, uint32_t mod) {
    put(0x01cb6b70,id); put(0x01cb6b74,0); put(0x01cb6b78,mod);
    set(UC_ARM_REG_SP,SP);
    check(uc_emu_start(cpu,UI,UI+4,0,0));
    assert(reg(UC_ARM_REG_PC)==UI+4 && get(0x01cb6b70)==id);
}
static void press(void) { put(0x5c104,get(0x5c104)+400); event(8,0x800); event(8,0); }

static uint32_t grad(uint32_t y, uint32_t m) {
    static const uint32_t low[]={0,16384,8192,4096,8192,4096};
    uint32_t half=m<4?HEIGHT*3/10:HEIGHT/20, start=HEIGHT/2-half;
    if (y<=start) return low[m];
    if (y>=start+2*half) return 32768;
    uint64_t v=(y-start)*4096ull/(2*half), ramp=((v*v/16*(12288-2*v))/65536+1)/2;
    return low[m]+(uint32_t)(((32768-low[m])*ramp+16384)/32768);
}

static uint64_t hash(void) {
    uint64_t h=14695981039346656037u, v;
    for (uint32_t i=0;i<PLANE/2;i+=4) { memcpy(&v,raw+i,8); h=(h^v)*1099511628211u; }
    return h;
}
static void gnd(void) {
    for (uint32_t m=1;m<=5;++m) {
        choose(0x7d6,m); job(); fill(m);
        double s=shoot(PRO_MF_MERGED);
        uint32_t changed=0;
        for (uint32_t y=0;y<HEIGHT;++y) { uint32_t k=grad(y,m); for (uint32_t x=0;x<WIDTH;++x) {
            uint32_t v=sample(src(y,x),m), w=v;
            if (k<32768 && v>4096) w=4096+((v-4096)*k+16384)/32768;
            assert(raw[at(y,x)]==w); changed+=w!=v;
        } }
        margins(m);
        uint64_t sum=hash();
        site(PACK,PACKED);        /* the later compressor call must not edit again */
        assert(sum==hash());
        assert(!mine() && t.changed>=changed);
        job_end();
        printf("LIVE GND %u: %u samples changed, exact, compressor input the same, RAW %016llx, host %.1fs\n",
               m,changed,(unsigned long long)sum,s);
    }
}

/* One scene as a single photo, in brackets and in CH. Stock takes the last two in 14 bits
 * (depth 0x15) and keeps their plane on the 16-bit scale: it moves pixels (0x022983D0) and black
 * level (0x02321EFC) down two bits only for the file. Every colour of every row is compared. */
static void same_strength(uint32_t m, const char *name, uint32_t clear, uint32_t ob) {
    static const char *const colour[]={"R","G","G","B"};
    for (uint32_t y=0;y<HEIGHT;++y) { uint32_t k=m?grad(y,m):32768; for (uint32_t x=0;x<WIDTH;++x) {
        uint32_t v=sample(src(y,x),m)&~clear, w=v;
        if (k<32768 && v>ob) w=ob+((v-ob)*k+16384)/32768;
        if (raw[at(y,x)]!=w) {
            fprintf(stderr,"LIVE GND %u, %s, row %u, %s: %u, before %u, must be %u\n",m,name,y,colour[(y&1)*2+(x&1)],raw[at(y,x)],v,w);
            exit(1);
        }
    } }
}
static void set_row(uint32_t disp, uint32_t opt);
static void series(void) {
    static const struct { const char *name; uint32_t drive, depth; } how[]={
        {"single",0,91},{"single, depth 1",0,1},{"single, 14 bit",0,0x15},{"AE bracket",5,0x15},{"focus bracket",0xb,0x15},
        {"focus bracket, next",0xb,0x15},{"CH",1,0x15},{"CH, next",1,0x15},{"single after CH",0,1}};
    for (uint32_t m=1;m<=5;++m) {
        choose(0x7d6,m);
        for (unsigned i=0;i<sizeof how/sizeof *how;++i) {
            const uint32_t clear=how[i].depth==0x15?3:0;
            drive=how[i].drive; depth=how[i].depth; job(); fill(m);
            for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=0;x<WIDTH;++x) raw[at(y,x)]&=(uint16_t)~clear;
            shoot(PRO_MF_MERGED); same_strength(m,how[i].name,clear,4096); job_end();
        }
    }
    puts("  LIVE GND 1 to 5: single, 14-bit single, AE and focus bracket and CH, the same strength in R, G and B");

    /* The level is the frame's own, in both depths. */
    drive=1; choose(0x7d6,3);
    for (unsigned i=0;i<2;++i) {
        depth=i?1:0x15; black[0]=4090; black[1]=4100; black[2]=4104; black[3]=4105;
        job(); fill(3); shoot(PRO_MF_MERGED); same_strength(3,"own black",0,4100); job_end();
    }
    /* A frame stock measured nothing for takes the camera's stored level, as in stock. */
    const uint32_t base=get(0x018C3CF0), stored=0x7fc09200;
    for (unsigned i=0;i<4;++i) { put8(stored+i*2,0xfc); put8(stored+i*2+1,0x0f); }
    put(0x018C3CF0,stored-0x1fc35);
    depth=0x15; job(); put8(J+0xd45,0); fill(3); shoot(PRO_MF_MERGED); same_strength(3,"stored black",0,4092); job_end();
    put8(stored+7,0);
    job(); put8(J+0xd45,0); fill(3); shoot(PRO_MF_BAD_JOB); assert(!t.changed); untouched(3); job_end();
    put(0x018C3CF0,base);
    puts("  The level comes from the frame, or from the camera's stored value when stock has none for the frame");

    /* One colour with a level that cannot be right: not one sample changes. */
    static const uint32_t odd[]={0,62,248,1024,3899,4401,16384};
    for (unsigned i=0;i<sizeof odd/sizeof *odd;++i) for (unsigned c=0;c<4;++c) {
        for (unsigned k=0;k<4;++k) black[k]=k==c?odd[i]:4100;
        depth=c&1?1:0x15; job(); fill(3); shoot(PRO_MF_BAD_JOB); assert(!t.changed); untouched(3); job_end();
    }
    for (unsigned k=0;k<4;++k) black[k]=4096;
    puts("  28 frames with an odd black level in one colour stay ordinary, before the first write");
    drive=1; depth=0x15; choose(0x7d6,0); job(); fill(3); site(SITE,YC); untouched(3); job_end();
    drive=0; depth=91;

    /* The ARMED mark says what the next photo gets. */
    const char *mark=getenv("MF_ARMED"); const uint32_t armed=mark?(uint32_t)strtoul(mark,0,0):0; assert(armed);
    const uint8_t was=get(0x01c97ebc), type=get(0x01c97f42);
    for (uint32_t m=0;m<=5;++m) for (uint32_t es=0;es<4;++es) for (uint32_t e=0;e<2;++e) for (uint32_t d=0;d<0x30;++d) {
        choose(0x7d6,m); set_row(0x7e6,es); put8(0x01c97f42,e); put8(0x01c97ebc,d);
        const uint32_t ok=(d==0 || d==1 || d==5 || d==0xb) && !(d && e && (es&1));
        assert(CALL(armed)==(ok?m:0));
    }
    choose(0x7d6,0); set_row(0x7e6,0); put8(0x01c97f42,type); put8(0x01c97ebc,was);
    puts("  ARMED only in single, CH, AE and focus bracket, and not for ES FAST in 12 bits");
    puts("LIVE GND in series passed");
}

/* LIVE GND asks the memory unit where its picture lies. Unicorn runs without
 * translation here, so its answer is replaced by a walk of the page table words
 * that stock's own mapper wrote. A change rewrites those words and swaps or takes
 * the memory behind the window. An access to a window taken away stops the run. */
enum { L1=0x120000, BLOCK=1u<<24, SPAN=13, OTHER_PA=0x40000000 };
static struct {
    uint32_t at, late, unmap, from;                        /* the case */
    uint32_t asks, va, hit, gap, writes, cleans, own, sites;
    uint8_t *other;
} g;
static uint32_t win(void) { return rawva&0xff000000; }
static uint32_t walk(uint32_t va) {
    uint32_t w=get(L1+(va>>20)*4);
    if ((w&0x40003)!=0x40002) return 1;                    /* stock windows are supersections */
    return (w&0xff000000)|(w>>20&15)<<16|(w>>5&15)<<20|2;
}
static int rt(uint32_t pc) { uint32_t r=get(pc)>>12&15; return r==14?UC_ARM_REG_LR:UC_ARM_REG_R0+(int)r; }
static uint32_t kept_words[SPAN*16];
static void change(void) {
    uint32_t w[SPAN*16]={0}, at=win()+g.from*BLOCK, n=SPAN-g.from, l1=L1+(at>>20)*4;
    for (unsigned i=0;i<n*16 && !g.unmap;++i) w[i]=(OTHER_PA+(i/16)*BLOCK)|0x00056C16;
    check(uc_mem_read(cpu,l1,kept_words,n*64)); check(uc_mem_write(cpu,l1,w,n*64));
    check(uc_mem_unmap(cpu,at,n*BLOCK));
    if (!g.unmap) check(uc_mem_map_ptr(cpu,at,n*BLOCK,UC_PROT_READ|UC_PROT_WRITE,g.other));
    g.hit=1;
}
static void restore(void) {                                /* so that stock's release finds its window */
    uint32_t at=win()+g.from*BLOCK, n=SPAN-g.from;
    check(uc_mem_write(cpu,L1+(at>>20)*4,kept_words,n*64));
    if (!g.unmap) check(uc_mem_unmap(cpu,at,n*BLOCK));
    check(uc_mem_map_ptr(cpu,at,n*BLOCK,UC_PROT_READ|UC_PROT_WRITE,(uint8_t*)raw+g.from*BLOCK));
}
static void on_ask(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)size;(void)u;
    if (++g.asks==g.at && !g.late) change();               /* just before this question */
    g.va=reg(rt((uint32_t)pc));
}
static void on_answer(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)size;(void)u;
    uint32_t p=walk(g.va);
    set(rt((uint32_t)pc-4),p);
    if (g.hit==1 && g.va>=win()+g.from*BLOCK) g.hit=2;     /* now the code can know */
    if (g.asks==g.at && g.late) change();                  /* just after it */
}
static void on_clean(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)uc;(void)pc;(void)size;(void)u; g.cleans+=g.hit==2;
}
static void on_write(uc_engine *uc, uc_mem_type type, uint64_t a, int size, int64_t v, void *u) {
    (void)uc;(void)type;(void)v;(void)u;
    if (!g.hit) return;
    if (g.hit==1) { if (a>=0x80000000u) g.gap+=size; return; }
    if ((a>=trace && a<trace+sizeof t) || (a>=SP-0x400 && a<SP)) return;
    if (a>=0xda0000 && a<0xe20000) ++g.own;                /* our lock and event words */
    else g.writes+=size;
}
static uint32_t filtered(uint32_t v, uint32_t k) { return k<32768 && v>4096 ? 4096+((v-4096)*k+16384)/32768 : v; }
static void changed_at(const char *what, uint32_t m, uint32_t ask, uint32_t rows, uint32_t from, uint32_t late) {
    for (g.unmap=0;g.unmap<=!late;++g.unmap) {
        choose(0x7d6,m); job(); fill(m);
        memset(g.other,0xa5,SPAN*BLOCK);
        g.at=ask; g.from=from; g.late=late; g.asks=g.hit=g.gap=g.writes=g.cleans=g.own=0;
        shoot(PRO_MF_BAD_MAP);
        assert(g.hit==2 && g.asks<=(ask==1?SPAN+1:ask+1+late) && !g.writes && !g.cleans && g.own<=4);
        assert(t.changed==(rows+late)*WIDTH && g.gap==late*WIDTH*2);
        restore();
        /* The rows before the change are filtered, all others as captured. */
        for (uint32_t y=0;y<HEIGHT;++y) { uint32_t k=y<rows?grad(y,m):32768; for (uint32_t x=0;x<WIDTH;++x)
            assert(raw[at(y,x)]==filtered(sample(src(y,x),m),k)); }
        margins(m);
        uint32_t hit=0;
        for (uint32_t i=0;i<SPAN*BLOCK;++i) hit+=g.other[i]!=0xa5;
        assert(late?hit && hit<=WIDTH*2:!hit);
        g.at=0; g.hit=0; job_end();
        printf("  GND %u, %s %s: %u rows filtered, then 0 bytes written after the check saw it, %u in the gap\n",
               m,g.unmap?"unmap":"remap",what,rows,g.gap);
    }
    g.unmap=0;
}
/* Group 0. No window tells there, so stock's own records must. A change happens just before the
 * question for one row, or in the middle of a row, right after its first write. */
enum { FLAG, ROW_FREED, ROW_MOVED, MODE, FULL, LATER_FULL, SMALL, STALE, KINDS };
static const char *const kind_name[]={"no photo is marked any more","stock frees the row","an older row goes, ours moves down",
    "stock changes the memory mode","Playback opens with the full layout","Playback goes from small to full","Playback opens with the small layout","full layout left over from an earlier Playback"};
static struct { uint32_t kind, row, late, asked, done, after, from; uint8_t mode; } lo;
static uint32_t kept_row[14], other_row[14];
static const uint32_t low_place[]={0x1a69c000,0x5a000000,0x67000000};
static uint32_t my_row(void) { uint32_t r=POOL; while (get(r)!=(tag|0x011b0000)) r+=56; return r; }
static void low_now(void) {
    if (lo.done++) return;
    uint32_t zero[14]={0}, r=my_row();
    if (lo.kind==FLAG) put(0x01cbf4d8,0);
    else if (lo.kind==ROW_FREED) { check(uc_mem_read(cpu,r,kept_row,56)); check(uc_mem_write(cpu,r,zero,56)); lo.from=r; }
    else if (lo.kind==ROW_MOVED) { check(uc_mem_read(cpu,r,kept_row,56)); check(uc_mem_read(cpu,r-56,other_row,56)); lo.from=r; check(uc_mem_write(cpu,r-56,kept_row,56)); check(uc_mem_write(cpu,r,zero,56)); }
    else if (lo.kind==MODE) put8(0x0399b348,5);
    else if (lo.kind==SMALL) { put8(0x03b9fde7,0); put(0x01878010,7); }
    else if (lo.kind==FULL || lo.kind==LATER_FULL) { put8(0x03b9fde7,1); put(0x01878010,7); }
}
static void on_flag(uc_engine *uc, uc_mem_type type, uint64_t a, int size, int64_t v, void *u) {
    (void)uc;(void)type;(void)a;(void)size;(void)v;(void)u;
    if (lo.asked++==lo.row && !lo.late) low_now();     /* one question per row */
}
static void on_low_write(uc_engine *uc, uc_mem_type type, uint64_t a, int size, int64_t v, void *u) {
    (void)uc;(void)type;(void)v;(void)u;
    if (lo.late && a>=rawva+(TOP+lo.row)*PITCH) low_now();
    if (lo.done) lo.after+=size;
}
static void low_guard(uint32_t first, uint32_t last, uint32_t only) {
    uc_hook f, w; const uint32_t was=drive;
    job_group=0;
    for (uint32_t place=first;place<=last;++place) {
        for (uint32_t k=0;k<place+1;++k) {                 /* older photos, one row more than places, so ours can move */
            uint32_t open[]={0x7fc09000,k==place?0x2b:0x1b,1,k==place?1u<<24:PLANE,1,k==place?1:0,0};
            put(0x7fc09000,0x500+k); put(0x7fc09004,0); put(0x7fc09008,1); assert(call(0x02293644,open,7)==1);
        }
        for (uint32_t kind=0;kind<KINDS;++kind) if (only>KINDS || kind==only) for (uint32_t when=0;when<4;++when) {
            const uint32_t m=place?5:1, goes=kind==ROW_MOVED || kind==SMALL || kind==STALE;
            uint32_t rows=0; while (grad(rows,m)<32768) ++rows;
            if (place && when==1) continue;
            lo.kind=kind; lo.late=when==3; lo.row=when==0?0:when==1?1:when==2?rows-1:rows/2; lo.asked=lo.done=lo.after=0;
            drive=when&1?0:1; choose(0x7d6,m); job(); fill(m);
            assert(rawva==low_place[place] && my_row()>POOL);
            put8(0x03b9fde7,kind==STALE); if (kind==LATER_FULL) put(0x01878010,7);
            check(uc_hook_add(cpu,&f,UC_HOOK_MEM_READ,on_flag,0,0x01cbf4d8ul,0x01cbf4dbul));
            check(uc_hook_add(cpu,&w,UC_HOOK_MEM_WRITE,on_low_write,0,(uint64_t)rawva,(uint64_t)rawva+PLANE-1));
            shoot(goes?PRO_MF_MERGED:PRO_MF_BAD_POOL);
            check(uc_hook_del(cpu,f)); check(uc_hook_del(cpu,w));
            const uint32_t done=goes?rows:lo.row+lo.late;
            assert(lo.done && t.changed==done*WIDTH && lo.after<=(goes?rows*WIDTH*2:lo.late*WIDTH*2));
            for (uint32_t y=0;y<HEIGHT;++y) { uint32_t k=y<done?grad(y,m):32768; for (uint32_t x=0;x<WIDTH;++x)
                assert(raw[at(y,x)]==filtered(sample(src(y,x),m),k)); }
            margins(m);
            if (!place || when==3) printf("  group 0 at %08x, GND %u, row %u%s, %s: %u rows filtered, %u bytes after the change\n",
                rawva,m,lo.row,lo.late?" half done":"",kind_name[kind],done,lo.after);
            if (kind==ROW_FREED) check(uc_mem_write(cpu,lo.from,kept_row,56));
            if (kind==ROW_MOVED) { check(uc_mem_write(cpu,lo.from,kept_row,56)); check(uc_mem_write(cpu,lo.from-56,other_row,56)); }
            put8(0x0399b348,0); put8(0x03b9fde7,0); job_end();
        }
        /* Not ours from the start: not one byte, and the caches stay as they are. */
        if (only>=KINDS) for (uint32_t kind=0;kind<3;++kind) {
            choose(0x7d6,1); job(); fill(5);
            if (!kind) put(0x01cbf4d8,~0x2008u); else { put8(0x03b9fde7,1); put(0x01878010,kind==1?7:1); }
            check(uc_hook_add(cpu,&w,UC_HOOK_MEM_WRITE,on_low_write,0,(uint64_t)rawva,(uint64_t)rawva+PLANE-1));
            lo.late=0; lo.done=1; lo.after=0;
            if (kind<2) { shoot(PRO_MF_BAD_POOL); assert(!lo.after && !t.changed); untouched(5); margins(5); }
            else { shoot(PRO_MF_MERGED); assert(lo.after); }
            check(uc_hook_del(cpu,w)); put8(0x03b9fde7,0); job_end();
        }
        for (uint32_t k=0;k<place+1;++k) { put(0x7fc09000,0x500+k); CALL(0x0229263C,0x7fc09000,k==place?0x2b:0x1b,1,k==place?1u<<24:0); }
    }
    drive=was;
    printf("  group 0, places %u to %u: a row is filtered only while the photo is marked, its row stands and Playback has at most the small layout\n",first,last);
}
static void guard(void) {
    uc_hook h[32]; unsigned n=0; uint32_t cleans=0;
    for (uint32_t a=0xda0000;a<0xe20000;a+=4) {
        uint32_t w=get(a)&0xffff0fff;
        if (w==0xee070f3e) { ++cleans; assert(n<30); check(uc_hook_add(cpu,&h[n++],UC_HOOK_CODE,on_clean,0,(uint64_t)a,(uint64_t)a)); }
        if (w!=0xee070f18 || get(a+4)!=0xf57ff06f || (get(a+8)&0xffff0fff)!=0xee170f14) continue;
        assert(n<29); ++g.sites;
        check(uc_hook_add(cpu,&h[n++],UC_HOOK_CODE,on_ask,0,(uint64_t)a,(uint64_t)a));
        check(uc_hook_add(cpu,&h[n++],UC_HOOK_CODE,on_answer,0,(uint64_t)a+12,(uint64_t)a+12));
    }
    assert(g.sites && cleans);
    g.other=mmap(0,(SPAN+1)*BLOCK,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0); assert(g.other!=MAP_FAILED);
    gnd();                                                 /* every strength with the real page table words */
    uint32_t whole=g.asks; assert(whole);
    check(uc_hook_add(cpu,&h[n++],UC_HOOK_MEM_WRITE,on_write,0,1ul,0ul));
    const uint32_t keep_group=job_group;
    for (uint32_t k=0;k<4;++k) {                           /* 089000000, then 180000000 */
        uint32_t m=k&1?5:1; job_group=k<2?1:3;
        uint32_t rows=0, parts, first=0x86000000;
        while (grad(rows,m)<32768) ++rows;
        job(); first=(win()+TOP*PITCH+(rawva&0xffffff)); parts=((first+HEIGHT*PITCH-1)>>24)-(first>>24)+1;
        uint32_t cross=0, part=3;                          /* a row across a 16 MB step */
        while ((first+cross*PITCH+WIDTH*2-1)>>24<(win()>>24)+part) ++cross;
        assert((first+cross*PITCH)>>24==(win()>>24)+part-1 && cross<rows);
        printf("  RAW of group %u at %x%08x, window %08x\n",job_group,get(D+20),get(D+16),rawva);
        job_end();
        changed_at("before the places are noted",m,1,0,0,0);
        changed_at("before the first row",m,parts+1,0,0,0);
        changed_at("in the middle",m,parts+rows/2*2+1,rows/2,0,0);
        changed_at("in the middle, between the two checks",m,parts+rows/2*2+2,rows/2,0,0);
        changed_at("of the far end of one row only",m,parts+cross*2+1,cross,part,0);
        changed_at("before the last row",m,parts+(rows-1)*2+1,rows-1,0,0);
        changed_at("right after the check of a middle row",m,parts+rows/2*2+2,rows/2,0,1);
    }
    job_group=keep_group;
    choose(0x7d6,0);
    for (unsigned i=0;i<n;++i) check(uc_hook_del(cpu,h[i]));
    munmap(g.other,(SPAN+1)*BLOCK);
    puts("LIVE GND guard passed");
}
static void nd(uint32_t shift) {
    const uint32_t n=1u<<shift;
    double s=0;
    choose(0x7d5,shift); drive=1; press();
    for (uint32_t k=0;k<n;++k) {
        job(); fill(k); s+=shoot(k+1==n?PRO_MF_MERGED:PRO_MF_HELD);
        assert(t.count==k+1 && t.target==n);
        if (k+1<n) { if (k<2) untouched(k); assert(mine()==2); job_end(); }
    }
    uint32_t *sum=malloc(WIDTH*4);
    for (uint32_t y=0;y<HEIGHT;++y) {
        memset(sum,0,WIDTH*4);
        for (uint32_t k=0;k<n;++k) for (uint32_t x=0;x<WIDTH;++x) sum[x]+=sample(src(y,x),k);
        for (uint32_t x=0;x<WIDTH;++x) assert(raw[at(y,x)]==(sum[x]+n/2)>>shift);
    }
    free(sum); margins(n-1); assert(!mine()); job_end();
    printf("LIVE ND%u: %u frames, %u samples exact, planes returned, host %.2fs a frame\n",n,n,WIDTH*HEIGHT,s/n);
}
static uint16_t star_scene(uint32_t y, uint32_t x, uint32_t k) {   /* a moving star */
    return y%97==0 && x-1000-k*400<4 ? 60000 : sample(src(y,x),k);
}
static void star(uint32_t opt) {
    choose(0x7e9,opt); drive=1; press(); scene=star_scene;
    for (uint32_t k=0;k<4;++k) {
        job(); fill(k);
        if (k==2) press();        /* a new press goes on with the same trail */
        shoot(k?PRO_MF_MERGED:PRO_MF_HELD);
        assert(t.count==k+1);
        for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=0;x<WIDTH;++x) {
            uint32_t p=star_scene(y,x,0);
            for (uint32_t n=1;n<=k;++n) {
                uint32_t v=star_scene(y,x,n);
                if (opt==2 && p>4096) p=4096+((p-4096)*248>>8);
                if (v>p) p=v;
            }
            assert(raw[at(y,x)]==p);
        }
        margins(k); job_end();
    }
    scene=0; assert(mine()==1);
    event(0x3000,0); assert(!mine());
    printf("STAR TRAILS %u: 4 frames exact, PLAY returned the plane\n",opt);
}
static uint32_t bright_first;
static uint16_t pair_scene(uint32_t y, uint32_t x, uint32_t k) {
    uint32_t i=src(y,x), v=photo[i], s=v>4096?v-4096:0;
    if (k==2) return sample(i,k);
    if (bright_first==!k) return (uint16_t)(s*4+4096>65535?65535:s*4+4096);
    return (uint16_t)(4096+s+mix(i,7)%25-12);
}
static void dgo(uint32_t first) {
    bright_first=first; choose(0x7de,1); drive=5; press(); scene=pair_scene;
    uint32_t clipped=0; double before=0, after=0; uint64_t n=0;
    for (uint32_t k=0;k<3;++k) {
        job(); fill(k);
        shoot(k==2?PRO_MF_SKIPPED:k?PRO_MF_MERGED:PRO_MF_HELD);
        if (k==1) {
            printf("SW DGO %s frame first: gain %u/256, ",first?"bright":"dark",t.gain_q8);
            for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=0;x<WIDTH;++x) {
                uint32_t v=photo[src(y,x)], o=raw[at(y,x)], d=pair_scene(y,x,first?1:0), s=v>4096?v-4096:0;
                if (s*4+4096>=65535) { ++clipped; assert(o==d); }
                else if (s<2000) { double e=(double)o-4096-s, f=(double)d-4096-s; after+=e*e; before+=f*f; ++n; }
            }
            margins(k);
        }
        if (k==2) for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=0;x<WIDTH;++x) assert(raw[at(y,x)]==sample(src(y,x),2));
        job_end();
    }
    printf("shadow error %.1f -> %.1f over %llu samples, %u clipped samples kept from the dark frame\n",
           before/n,after/n,(unsigned long long)n,clipped);
    assert(after<before && !mine());
    scene=0;
    if (first) return;
    /* Two equal exposures are refused and keep both photos. */
    press(); job(); fill(0); shoot(PRO_MF_HELD); job_end();
    job(); fill(1); shoot(PRO_MF_BAD_PAIR); untouched(1); job_end();
    assert(!mine());
    puts("  equal exposures refused, both photos unchanged");
}
static uint16_t focus_scene(uint32_t y, uint32_t x, uint32_t k) {
    uint32_t i=src(y,x);
    if (x/(WIDTH/3)%3==k || x<16 || x>=WIDTH-16) return photo[i];
    uint32_t s=0;                 /* out of focus outside its own third */
    for (int d=-16;d<16;d+=2) s+=photo[(int)i+d];
    return (uint16_t)(s/16);
}
static void focus(void) {
    choose(0x7e8,1); drive=0xb; put(0x01c97ecc,3); put8(0x01c97ed4,0); press(); scene=focus_scene;
    double one=0, out=0;
    for (uint32_t k=0;k<3;++k) {
        job(); fill(k);
        shoot(k==2?PRO_MF_MERGED:PRO_MF_HELD);
        assert(t.count==k+1 && t.target==3);
        if (k<2) job_end();
    }
    for (uint32_t y=0;y<HEIGHT;y+=5) for (uint32_t x=0;x<WIDTH;++x) {
        double v=photo[src(y,x)], e=raw[at(y,x)]-v, f=focus_scene(y,x,1)-v; out+=e*e; one+=f*f;
    }
    margins(2); assert(!mine()); job_end(); scene=0;
    printf("FOCUS STACK: 3 frames, squared error against the all-sharp photo %.1f%% of one frame\n",100*out/one);
    assert(out<one/4);
}
static void untaken(const char *why, uint32_t want) {
    shoot(want); untouched(5);
    printf("  %s: result %u, photo unchanged\n",why,want);
}
/* Does this build have the features that borrow buffers? The kit's manifest says so. With "series_nd" the LIVE ND
 * row can be chosen too, but it acts on saved photos later: a photo being taken must stay as it is. */
static int in_kit(const char *group) { const char *v=getenv(group); assert(v && (*v=='0' || *v=='1')); return *v=='1'; }
static int has_held(void) {
    const int held=in_kit("MF_HELD"), saved=in_kit("MF_ND");
    assert(!(held && in_kit("MF_SERIES")));
    (void)CALL(menu,0x7d5,1,0); assert(CALL(value,0)==(uint32_t)(held || saved)); (void)CALL(menu,0x7d5,0,0); assert(!CALL(value,0));
    return held;
}
/* Highest choice of a row that is offered for saved photos: LIVE ND, STAR TRAILS and FOCUS STACK, 16 photos.
 * SW DGO has one. Each has a build group of its own. */
static uint32_t saved_most(uint32_t disp) {
    if (disp==0x7de) return in_kit("MF_HDR");
    return in_kit(disp==0x7d5 ? "MF_ND" : disp==0x7e9 ? "MF_TRAILS" : "MF_FOCUS") ? 4 : 0;
}
static void refusals(void) {
    const int all=has_held();
    job(); fill(5);
    choose(0x7d5,0);
    uint32_t seq=get(trace);
    site(SITE,YC); assert(get(trace)==seq && mapped==1); untouched(5);
    puts("OFF: no trace, no pool call, photo unchanged");
    choose(all?0x7d5:0x7d6,1); drive=0;
    put8(J+0x906,0); untaken("playback development",PRO_MF_BAD_JOB); put8(J+0x906,2);
    put8(0x01c97ebc,6); untaken("film simulation bracket",PRO_MF_BAD_DRIVE);
    if (all) { put8(0x01c97ebc,5); untaken("ND in AE bracket",PRO_MF_BAD_DRIVE); }
    put8(0x01c97ebc,0);
    put(D+36,HEIGHT-1); untaken("other height",PRO_MF_BAD_SHAPE); put(D+36,HEIGHT);
    put(D+28,PITCH-64); untaken("other pitch",PRO_MF_BAD_SHAPE); put(D+28,PITCH);
    put(J+0x2c,tag+1); untaken("foreign job tag",PRO_MF_BAD_POOL); put(J+0x2c,tag);
    uint32_t h=handle; handle=0; untaken("no lease",PRO_MF_BAD_MAP); handle=h;
    put(D+4,rawva+0x1000000); untaken("window not leased",PRO_MF_BAD_MAP); put(D+4,rawva);
    if (!all) { choose(0x7d6,0); job_end(); return; }
    /* Other owners hold every window, then all but one. */
    while (!CALL(0x02312F18,9,0,get(D+16),get(D+20),PLANE,0,0x7fc09020+held*8,0x7fc09024+held*8)) ++held;
    assert(held>1);
    printf("  other owners hold %u windows\n",held);
    untaken("no window free",PRO_MF_NO_WINDOW);
    --held; CALL(0x02313520,get(0x7fc09024+held*8),0x7fc09020+held*8);
    untaken("one window free of two",PRO_MF_NO_WINDOW);
    while (held) { --held; CALL(0x02313520,get(0x7fc09024+held*8),0x7fc09020+held*8); }
    choose(0x7d5,0); choose(0x7d5,1);
    /* Fill the stock pool until it has no plane left. */
    unsigned n=0;
    for (;;++n) {
        uint32_t open[]={0x7fc09000,0x1b,0x22,PLANE,1,4,0};
        put(0x7fc09000,0x300+n); put(0x7fc09008,4);
        if (call(0x02293644,open,7)!=1) break;
    }
    unsigned leftover=mine();
    untaken("frame pool full",PRO_MF_NO_MEMORY); assert(!leftover && !mine());
    printf("  stock pool held %u more planes beside the RAW\n",n);
    while (n--) { put(0x7fc09000,0x300+n); CALL(0x0229263C,0x7fc09000,0x1b,0x22,0); }
    /* Stock clears the pool on a mode change in the middle of a group. */
    choose(0x7d5,2); shoot(PRO_MF_HELD); assert(mine()==2);
    job_end(); CALL(0x02293CF8,0); CALL(0x022912A4,0); assert(!mine());
    job(); fill(6); shoot(PRO_MF_HELD); assert(t.count==1 && mine()==2);
    /* Leaving the mode returns both planes at once. */
    choose(0x7d5,0); assert(!mine()); job_end();
    puts("  mode change in a group: new group, planes returned on OFF");
}

/* Stock's real mode change, still (0x022DE00C) and movie (0x022DE0D8), with a group half finished.
 * Stock clears its row table only once, at first start, so our planes must be gone before. */
static uint32_t sleeps, yields;
static void on_sleep(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)pc;(void)size;(void)u; ++sleeps; if (yields) uc_emu_stop(uc);
}
static unsigned fits(uint32_t cls, uint32_t kind) {
    unsigned n=0;
    for (;n<64;++n) {
        uint32_t open[]={0x7fc09000,cls,kind,1u<<24,1,4,0};
        put(0x7fc09000,0x400+n); put(0x7fc09004,0); put(0x7fc09008,4);
        if (call(0x02293644,open,7)!=1) break;
    }
    for (unsigned i=0;i<n;++i) { put(0x7fc09000,0x400+i); CALL(0x0229263C,0x7fc09000,cls,kind,1u<<24); }
    return n;
}
static void to_mode(uint32_t mode) {
    put(0x7fc09100,mode==5?0:mode);
    fixed_maps=1; CALL(mode==5?0x022DE0D8:0x022DE00C,0x7fc09100); fixed_maps=0;
    assert((get(0x0399B348)&255)==mode);
}
static void half_group(const uint32_t *m, unsigned late) {
    choose(m[0],m[1]); drive=m[2]; press();
    if (late) event(0x3000,0);              /* PLAY while the frame is still queued */
    job(); fill(0); shoot(PRO_MF_HELD); job_end(); assert(mine()==m[3]);
}
static void pool_setup(void) {
    static unsigned done; if (done++) return;
    static const uint32_t skip[]={0x022CF130,0x0232C030,0x023139DC,0x0232C22C,0x022DD850,0x022DDECC,0x022DDF78,0x022928A0,0x02312128,0x012B60A4};
    for (unsigned i=0;i<sizeof skip/4;++i) { put(skip[i],0xe3a00000); put(skip[i]+4,0xe12fff1e); }
    check(uc_mem_map(cpu,0xfff00000u,0xff000,UC_PROT_READ|UC_PROT_WRITE));   /* device registers, plain memory here */
    uc_hook h; check(uc_hook_add(cpu,&h,UC_HOOK_CODE,on_sleep,0,0x12b60a4ul,0x12b60a4ul));
    put8(0x38eeddc,0); put8(0x38eeddd,9); put8(0x38eedde,1);   /* not the first start */
}
static void modes(void) {
    static const uint32_t to[]={5,6,7,1,2}, mode[][4]={{0x7d5,3,1,2},{0x7e9,1,1,1},{0x7e8,1,0xb,1},{0x7de,1,5,1}};
    pool_setup();
    unsigned bad=0;
    for (unsigned k=0;k<5;++k) for (unsigned m=0;m<4;++m) for (unsigned late=0;late<2;++late) {
        unsigned before=stock_errors;
        half_group(mode[m],late);
        to_mode(to[k]);
        unsigned left=mine(), said=stock_errors-before;
        event(0x10,0); unsigned later=mine();
        unsigned short_=0;
        if (left && !m && !late && k<2) {
            static unsigned with[103][2];
            for (unsigned c=1;c<103;++c) for (unsigned d=0;d<2;++d) with[c][d]=fits(c,d?0x21:1);
            for (unsigned i=0;i<512;++i) if ((get(POOL+i*56)&0xffff)==0x7ff0) put(POOL+i*56+8,0), put(POOL+i*56+32,0), put(POOL+i*56+16,0), put(POOL+i*56+36,0);
            for (unsigned c=1;c<103;++c) for (unsigned d=0;d<2;++d) { unsigned n=fits(c,d?0x21:1);
                if (n!=with[c][d]) { ++short_; printf("    mode %u class %u: %u buffers instead of %u\n",to[k],c,with[c][d],n); } }
            fixed_maps=1; CALL(0x02293CF8,0); CALL(0x022912A4,to[k]); fixed_maps=0;
        }
        to_mode(0);
        if (left || said) printf("  mode %u, row %x%s: %u planes kept, %u after the next event, %u stock errors, %u classes short\n",
            to[k],mode[m][0],late?", PLAY first":"",left,later,said,short_);
        bad+=left+said;
        choose(mode[m][0],0); assert(!mine()); put8(0x02FECD64,9);
    }
    if (bad) { puts("FAIL planes survive a mode change"); exit(3); }
    stock_errors=0;
    puts("Mode changes in a group: 4 modes, 5 targets, also PLAY before the frame. Planes given back first, no stock error");
}

/* The capture controller changes mode while a frame worker is inside our merge. Stage 0: the frame still waits.
 * 1: every window just opened. 2: half written. 3: the first window just closed, lock still held. */
static unsigned stage, reached, full_windows; static uint64_t half;
static void on_stage(uc_engine *uc, uint64_t pc, uint32_t size, void *u) {
    (void)pc;(void)size;(void)u;
    static unsigned opened;
    if (!stage) { opened=0; return; }
    if (mapped==full_windows) opened=1;
    if (reached || !opened) return;
    if (stage==1 || (stage==2 && insns>=half) || (stage==3 && mapped<full_windows)) { reached=1; opened=0; uc_emu_stop(uc); }
}
static uint64_t row_pa(uint32_t i) { return (uint64_t)get(POOL+i*56+20)<<32|get(POOL+i*56+16); }
/* Take every buffer stock would give out now and compare it with the planes still being written. */
static unsigned handed_out(const uint64_t *pa, unsigned n) {
    unsigned hit=0;
    for (uint32_t c=27;c<103;++c) for (unsigned d=0;d<2;++d) {
        unsigned k=0;
        for (;k<64;++k) {
            uint32_t open[]={0x7fc09000,c,d?0x21:1,1u<<24,1,4,0};
            put(0x7fc09000,0x400+k); put(0x7fc09004,0); put(0x7fc09008,4);
            if (call(0x02293644,open,7)!=1) break;
            for (uint32_t i=0;i<512;++i) if ((get(POOL+i*56)&0xffff)==0x400+k) {
                uint64_t a=row_pa(i), e=a+(get(POOL+i*56+36)?(uint64_t)get(POOL+i*56+36)*get(POOL+i*56+44):0); if (get(POOL+i*56+32)) e=a+get(POOL+i*56+32);
                for (unsigned p=0;p<n;++p) if (a<pa[p]+PLANE && pa[p]<e) {
                    ++hit; printf("    class %u kind %x buffer %llx to %llx lies on our plane %llx\n",c,d?0x21:1,(unsigned long long)a,(unsigned long long)e,(unsigned long long)pa[p]);
                }
            }
        }
        while (k--) { put(0x7fc09000,0x400+k); CALL(0x0229263C,0x7fc09000,c,d?0x21:1,1u<<24); }
    }
    return hit;
}
static void stages(void) {
    static const uint32_t mode[][4]={{0x7d5,2,1,2},{0x7e9,1,1,1}}, to[]={5,6};
    static const int r[]={UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,UC_ARM_REG_R11,UC_ARM_REG_SP};
    static const char *name[]={"waiting","mapped","half written","closing"};
    uc_context *was; check(uc_context_alloc(cpu,&was));
    uc_hook h[2]; check(uc_hook_add(cpu,&h[0],UC_HOOK_BLOCK,on_block,0,1ul,0ul)); check(uc_hook_add(cpu,&h[1],UC_HOOK_BLOCK,on_stage,0,1ul,0ul));
    for (unsigned m=0;m<2;++m) {
        choose(mode[m][0],mode[m][1]); drive=mode[m][2]; press();
        job(); fill(0); shoot(PRO_MF_HELD); job_end();          /* frame 1 is held, frame 2 is the one caught */
        half=insns*4/10;
        for (unsigned k=0;k<2;++k) for (unsigned st=0;st<4;++st) {
            if (!mine()) { press(); job(); fill(0); shoot(PRO_MF_HELD); job_end(); }
            job(); fill(1); insns=0; reached=0; full_windows=1+mode[m][3]; sleeps=0;
            uint64_t pa[2]; unsigned n=0;
            for (uint32_t i=0;i<512;++i) if ((get(POOL+i*56)&0xffff)==0x7ff0) pa[n++]=row_pa(i);
            assert(n==mode[m][3]);
            if (!st) {
                to_mode(to[k]); assert(!mine() && !sleeps);
                shoot(PRO_MF_BAD_POOL); untouched(1);           /* the late frame borrows nothing */
            } else {
                uint32_t a[]={J,D,0,SP+0x98,SP+0xec,SP}, f[32]={0x111,0x222,0x333,5,0x444,1};
                f[25]=handle; check(uc_mem_write(cpu,SP,f,sizeof f));
                for (unsigned i=0;i<6;++i) set(r[i],a[i]);
                stage=st; check(uc_emu_start(cpu,SITE,YC,0,0)); stage=0;
                assert(reached && reg(UC_ARM_REG_PC)!=YC);
                unsigned starved=st==2 && k==1;                 /* the worker gets no time until the change is done */
                check(uc_context_save(cpu,was));
                uint8_t keep[4096], now_[4096]; uint32_t low=reg(UC_ARM_REG_SP)-2048;
                check(uc_mem_read(cpu,low,keep,sizeof keep));   /* the worker's stack */
                stock_errors=0; yields=!starved; SP=0x7fc06000;  /* the controller has its own */
                put(0x7fc09100,to[k]==5?0:to[k]); set(UC_ARM_REG_R0,0x7fc09100); set(UC_ARM_REG_SP,SP); set(UC_ARM_REG_LR,END);
                fixed_maps=1; check(uc_emu_start(cpu,to[k]==5?0x022DE0D8:0x022DE00C,END,0,0));
                yields=0;
                if (starved) {
                    assert(reg(UC_ARM_REG_PC)==END && sleeps==100 && mine()==n);
                    unsigned hit=handed_out(pa,n); assert(!hit);
                } else assert(reg(UC_ARM_REG_PC)==0x012b60a4 && sleeps==1 && !(get(0x0399b348)&255));
                fixed_maps=0;
                check(uc_mem_read(cpu,low,now_,sizeof now_)); assert(!memcmp(keep,now_,sizeof keep));
                uc_context *ctl; check(uc_context_alloc(cpu,&ctl)); check(uc_context_save(cpu,ctl));
                SP=0x7fc08000; check(uc_context_restore(cpu,was)); insns=0;
                check(uc_emu_start(cpu,reg(UC_ARM_REG_PC),YC,0,0)); assert(reg(UC_ARM_REG_PC)==YC);
                read_trace(); assert(t.result==PRO_MF_BAD_POOL && mapped==1); margins(1);
                printf("    merge left %llu instructions after the stop\n",(unsigned long long)insns);
                if (!starved) {
                    assert(!mine());                            /* returned while the layout is still the old one */
                    SP=0x7fc06000; check(uc_context_restore(cpu,ctl)); fixed_maps=1;
                    check(uc_emu_start(cpu,reg(UC_ARM_REG_PC),END,0,0)); fixed_maps=0; assert(reg(UC_ARM_REG_PC)==END);
                    SP=0x7fc08000;
                }
                uc_context_free(ctl);
                assert((get(0x0399B348)&255)==to[k]);
            }
            to_mode(0); job_end();
            event(0x3000,0); assert(!mine() && !mapped);        /* back in stills nothing stays taken */
            printf("  row %x to mode %u, frame %s: planes %s\n",mode[m][0],to[k],name[st],!st?"returned first, late frame ordinary":st==2 && k==1?"kept while the worker is starved, given to no one, back in stills":"returned by the merge before the change");
        }
        choose(mode[m][0],0);
    }
    check(uc_hook_del(cpu,h[0])); check(uc_hook_del(cpu,h[1])); uc_context_free(was); stock_errors=0;
    puts("Mode change at four stages of a frame: the merge stops and its planes go back before the layout moves, wait at most 100 ticks");
}

/* A build without the borrowed buffers: none of the four can be chosen, and every photo stays as shot. */
static uint32_t state_addr;
static unsigned stays(void) {                            /* photos in four drives, with the choice that is set now */
    static const uint32_t drives[]={0,1,5,0xb}; unsigned n=0;
    for (unsigned d=0;d<4;++d) for (unsigned k=0;k<2;++k,++n) {
        drive=drives[d]; press(); job(); fill(k); site(SITE,YC); untouched(k); assert(!mine() && mapped==1+held); job_end();
    }
    return n;
}
static void hidden(void) {
    static const uint32_t row[][2]={{0x7d5,6},{0x7de,2},{0x7e8,4},{0x7e9,2},{0x7d6,5}};
    unsigned photos=0;
    (void)CALL(menu,0x7d6,3,0);
    const unsigned rows=CALL(value,1)==3?4:5;            /* LIVE GND can be left out too */
    (void)CALL(menu,0x7d6,0,0);
    for (unsigned r=0;r<rows;++r) for (uint32_t o=1, most=saved_most(row[r][0]);o<=(row[r][1]>most?row[r][1]:most);++o) {
        (void)CALL(menu,row[r][0],0,0); assert(!CALL(value,row[r][0]-0x7d5));
        const uint32_t reads=o>most?0:row[r][0]==0x7e9 && o==1?2:o;   /* STAR TRAILS starts at 4 photos: 1, from an older build, counts as 2 */
        (void)CALL(menu,row[r][0],o,0);
        if (CALL(value,row[r][0]-0x7d5)!=reads) fprintf(stderr,"row %x choice %u reads %u, wanted %u\n",row[r][0],o,CALL(value,row[r][0]-0x7d5),reads);
        assert(CALL(value,row[r][0]-0x7d5)==reads);
        if (o>1 && o>most) continue;
        photos+=stays();
        assert(CALL(value,row[r][0]-0x7d5)==reads);
        (void)CALL(menu,row[r][0],0,0); assert(!CALL(value,row[r][0]-0x7d5));
    }
    /* HDR MERGE is chosen in BKT now (0x7de). The old joined choice MERGE in the DUAL GAIN row (0x11) does nothing.
     * DUAL GAIN's own setting stays off, and choosing AUTO there still takes HDR MERGE off. */
    const uint32_t merge=saved_most(0x7de);
    (void)CALL(menu,0x7e3,0x11,0); assert(!CALL(value,9) && !CALL(value,14));
    (void)CALL(menu,0x7de,1,0); assert(CALL(value,9)==merge && !CALL(value,14));
    if (merge) { photos+=stays(); assert(CALL(value,9)==1 && !CALL(value,14)); }
    (void)CALL(menu,0x7e3,0x12,0); assert(CALL(value,9)==merge);         /* no such choice: nothing changes */
    (void)CALL(menu,0x7e3,0,0); assert(!CALL(value,9) && !CALL(value,14));
    /* Values stored by an older build read as OFF, and the first photo is already ordinary. */
    uint8_t x[256],y[256]; unsigned v0=256;
    (void)CALL(menu,0x7e5,1,0); check(uc_mem_read(cpu,state_addr,x,sizeof x));
    (void)CALL(menu,0x7e5,2,0); check(uc_mem_read(cpu,state_addr,y,sizeof y));
    for (unsigned i=16;i<256;++i) if (x[i]==1 && y[i]==2) { v0=i-16; break; }
    assert(v0<256); (void)CALL(menu,0x7e5,0,0);
    for (unsigned r=0;r<rows;++r) put8(state_addr+v0+row[r][0]-0x7d5,1);
    drive=1; press(); job(); fill(3); site(SITE,YC); untouched(3); assert(!mine()); job_end();
    for (unsigned r=0;r<rows;++r) { assert(!CALL(value,row[r][0]-0x7d5)); put8(state_addr+v0+row[r][0]-0x7d5,0); }
    if (get(0x0230471c)==0xeb003b7f) {                   /* HDR JPEG left out: Q99 still works, HDR reads as STOCK */
        (void)CALL(menu,0x7d7,2,0); assert(CALL(value,2)==2);
        (void)CALL(menu,0x7d7,3,0); assert(CALL(value,2)!=3);
        put8(state_addr+v0+2,3); assert(!CALL(value,2)); put8(state_addr+v0+2,0);
        puts("HDR JPEG cannot be chosen and a stored one reads as STOCK");
    }
    printf("%s%s cannot be chosen, %u photos unchanged, no buffer borrowed\n",
           in_kit("MF_SERIES")?"What this kit offers for saved photos stays off while shooting, everything else of LIVE ND, SW DGO, FOCUS STACK, STAR TRAILS":
                               "LIVE ND, SW DGO, FOCUS STACK, STAR TRAILS",
           rows==5?" and LIVE GND":"",photos);
}

static void set_row(uint32_t disp, uint32_t opt) {
    (void)CALL(menu,disp,opt,0);
    if (CALL(value,disp-0x7d5)!=opt) fprintf(stderr,"row %x is %u, wanted %u\n",disp,CALL(value,disp-0x7d5),opt);
    assert(CALL(value,disp-0x7d5)==opt);
}
#define ROWVAL(disp) CALL(value,(disp)-0x7d5)
static void one_refused(const char *why, uint32_t want) { job(); fill(5); untaken(why,want); assert(!mine()); job_end(); }

/* ES FAST: 12-bit frames, stock depth code 41. */
/* Sleep, power, PLAY and heat events while a merge is half way, then a frame that comes after the event. */
static void late(void) {
    static const uint32_t ev[]={0x3000,6,0x2004,0xa002,0xa004,0xa00b,0xa05d};
    static const int r[]={UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,UC_ARM_REG_R11,UC_ARM_REG_SP};
    uc_context *was; check(uc_context_alloc(cpu,&was));
    uc_hook h[2]; check(uc_hook_add(cpu,&h[0],UC_HOOK_BLOCK,on_block,0,1ul,0ul)); check(uc_hook_add(cpu,&h[1],UC_HOOK_BLOCK,on_stage,0,1ul,0ul));
    choose(0x7d5,2); drive=1;
    for (unsigned i=0;i<sizeof ev/4;++i) {
        press(); job(); fill(0); shoot(PRO_MF_HELD); job_end(); job(); fill(1); assert(mine()==2);
        uint32_t a[]={J,D,0,SP+0x98,SP+0xec,SP}, f[32]={0x111,0x222,0x333,5,0x444,1};
        f[25]=handle; check(uc_mem_write(cpu,SP,f,sizeof f));
        for (unsigned k=0;k<6;++k) set(r[k],a[k]);
        full_windows=3; reached=0; insns=0; half=20000000; stage=2;
        check(uc_emu_start(cpu,SITE,YC,0,0)); stage=0; assert(reached);
        check(uc_context_save(cpu,was)); SP=0x7fc06000;
        put(0x01cb6b70,ev[i]); put(0x01cb6b74,0); put(0x01cb6b78,0); CALL(ui_only,ev[i],0);
        assert(mine()==2 && mapped==3);                      /* never taken from a running merge */
        SP=0x7fc08000; check(uc_context_restore(cpu,was));
        check(uc_emu_start(cpu,reg(UC_ARM_REG_PC),YC,0,0)); assert(reg(UC_ARM_REG_PC)==YC);
        assert(!mine() && mapped==1); job_end();             /* the merge returns them itself */
    }
    /* The gap: a frame already on its way borrows again after the event. */
    job(); fill(0); shoot(PRO_MF_HELD); job_end(); assert(mine()==2);
    event(0x10,0); assert(mine()==2);
    put(0x5c104,get(0x5c104)+12001); event(0x10,0); assert(!mine());
    job(); fill(0); shoot(PRO_MF_HELD); job_end(); assert(mine()==2);
    stock_errors=0; to_mode(5); assert(!mine() && !stock_errors); to_mode(0);
    choose(0x7d5,0); check(uc_hook_del(cpu,h[0])); check(uc_hook_del(cpu,h[1])); uc_context_free(was);
    puts("7 sleep, power, PLAY and heat events during a merge: planes stay until it ends, then go back.\n"
         "A frame after the event borrows again: back on the first event after 120 s, or before the next mode change");
}

static void es_fast(void) {
    set_row(0x7e6,1); depth=41;
    choose(0x7d6,3); drive=0; one_refused("12-bit with LIVE GND",PRO_MF_BAD_JOB);
    depth=91; drive=2; one_refused("stock's pre-shoot drive with LIVE GND",PRO_MF_BAD_DRIVE); assert(get(trace+14*4)==2); depth=41;
    if (!has_held()) { choose(0x7d6,0); set_row(0x7e6,0); depth=91; return; }
    choose(0x7de,1); drive=5; one_refused("12-bit with SW DGO",PRO_MF_BAD_JOB);
    choose(0x7e9,2); drive=1; one_refused("12-bit with COMET",PRO_MF_BAD_JOB);
    nd(1);                       /* an average and a maximum need no black level */
    assert(ROWVAL(0x7e6)==1);    /* 12 BIT and LIVE ND work together */
    /* 16-bit first half, 12-bit second half: never mixed. */
    choose(0x7d5,1); drive=1; depth=91; press(); job(); fill(0); shoot(PRO_MF_HELD); job_end();
    depth=41; job(); fill(1); shoot(PRO_MF_HELD); assert(t.count==1); untouched(1); job_end();
    choose(0x7d5,0); assert(!mine());
    choose(0x7e9,1); depth=41; scene=star_scene; job(); fill(0); shoot(PRO_MF_HELD); job_end();
    job(); fill(1); shoot(PRO_MF_MERGED); job_end(); scene=0; choose(0x7e9,0); assert(!mine());
    set_row(0x7e6,0); depth=91;
    puts("ES FAST: GND, SW DGO and COMET refused, ND and full trails work, depths never mixed");
}
static void rules(void) {
    static const struct { uint32_t row, opt, after; } other[]={{0x7e4,1,0},{0x7e4,3,0},{0x7e5,1,0},{0x7e5,6,0},{0x7e6,2,0},{0x7e6,3,1}};
    for (unsigned i=0;i<sizeof other/sizeof *other;++i) {
        choose(0x7d5,3); set_row(other[i].row,other[i].opt);
        assert(!ROWVAL(0x7d5));                 /* the last choice wins */
        choose(0x7d5,2); assert(ROWVAL(other[i].row)==other[i].after);
    }
    set_row(0x7e6,0);
    /* A group in progress ends, and its planes go back, when another row wins. */
    choose(0x7d5,2); drive=1; press(); job(); fill(0); shoot(PRO_MF_HELD); assert(mine()==2); job_end();
    set_row(0x7e5,2); assert(!mine() && !ROWVAL(0x7d5));
    /* Both set at once cannot come from the menu. Force it: the photo stays ordinary. */
    uint8_t a[256],b[256]; unsigned at_=256;
    set_row(0x7e5,1); check(uc_mem_read(cpu,state_addr,a,sizeof a));
    set_row(0x7e5,2); check(uc_mem_read(cpu,state_addr,b,sizeof b));
    for (unsigned i=0;i<256;++i) if (a[i]==1 && b[i]==2) { at_=i; break; }
    assert(at_<256);
    choose(0x7d5,1); put8(state_addr+at_,2); one_refused("LIVE ND with a bulb timer forced on",PRO_MF_BAD_DRIVE);
    put8(state_addr+at_,0); choose(0x7d5,0);
    puts("LIVE ND against EXTENDED SHUTTER, BULB TIMER and PRESHOT: last choice wins");
}
/* Every way out of a half finished group gives the planes back. */
static void give_back(void) {
    static const uint32_t ev[]={0x3000,6,0x2004,0xa002,0xa004,0xa00b,0xa05d};
    static const uint32_t mode[][4]={{0x7d5,3,1,2},{0x7e9,1,1,1},{0x7e8,1,0xb,1},{0x7de,1,5,1}};
    for (unsigned m=0;m<4;++m) {
        for (unsigned i=0;i<sizeof ev/4+4;++i) {
            choose(mode[m][0],mode[m][1]); drive=mode[m][2]; press();
            job(); fill(0); shoot(PRO_MF_HELD); job_end(); assert(mine()==mode[m][3]);
            uint32_t sw=get(0x01cbf518), tick=get(0x5c104);
            event(0x10,0); assert(mine()==mode[m][3]);       /* an ordinary event keeps the group */
            if (i<sizeof ev/4) {
                put(0x01cb6b70,ev[i]); put(0x01cb6b74,0); put(0x01cb6b78,0);
                uint32_t arg[]={ev[i],0};
                CALL(ui_only,arg[0],arg[1]);
            } else if (i==sizeof ev/4) { put8(0x01c97ebc,6); event(0x10,0); }
            else if (i==sizeof ev/4+1) { put(0x01cbf518,sw|0x04000000u); event(0x10,0); put(0x01cbf518,sw); }
            else if (i==sizeof ev/4+2) { put(0x5c104,tick+90001); event(0x10,0); }
            else choose(mode[m][0],0);
            assert(!mine()); assert(mapped==0);
            if (ROWVAL(mode[m][0])) choose(mode[m][0],0);
        }
    }
    puts("Half finished ND, STAR, FOCUS and SW DGO groups: 7 key, power and heat events, drive change, movie, time out and OFF all return the planes");
}

/* HDR JPEG reads its highlights where stock gives the RAW back, after the filter hook. */
enum { HDR_KIND=0x2b, HDR_SUB=0x5f, HDR_SITE=0x0230471C, CELLS=1456*1092 };
static uint8_t codes[3][CELLS];
static uint8_t *hdr_block(void) {
    for (uint32_t i=0;i<512;++i) if (get(POOL+i*56)==(tag|(uint32_t)HDR_SUB<<24|HDR_KIND<<16))
        return planes[plane_of((uint64_t)get(POOL+i*56+20)<<32|get(POOL+i*56+16))].p;
    return 0;
}
static uint32_t hdr_black[4]={4096,4096,4096,4096};
static void hdr_job(void) {
    job();
    put(J+0xe8c,1); put8(J+0xd45,1);
    for (unsigned i=0;i<4;++i) put(J+0xed0+i*4,hdr_black[i]<<9);
    for (unsigned i=0;i<31;++i) put(J+0x3814+i*4,65536);
}
/* Runs the patched release call and the stock unmap behind it. Returns the lit cells, 0 without a map. */
static uint32_t hdr_release(uint8_t *out) {
    unsigned before=mapped;
    set(UC_ARM_REG_SP,SP); set(UC_ARM_REG_R0,handle); set(UC_ARM_REG_R1,J+0x3c);
    check(uc_emu_start(cpu,HDR_SITE,HDR_SITE+4,0,0));
    assert(reg(UC_ARM_REG_PC)==HDR_SITE+4 && mapped==before-1);
    uint8_t *b=hdr_block();
    uint32_t lit=0;
    memset(out,0,CELLS);
    if (b) { memcpy(out,b+0x1000,CELLS); for (unsigned i=0;i<CELLS;++i) lit+=out[i]!=0; assert(lit); }
    return lit;
}
static void hdr_end(void) {
    put(0x7fc09000,tag);
    CALL(0x0229263C,0x7fc09000,HDR_KIND,HDR_SUB,1u<<24);
    CALL(0x0229263C,0x7fc09000,0x1b,1,0);
    assert(!hdr_block());
}
/* The same pixels with every filter off. */
static uint32_t hdr_plain(const uint16_t *pixels, uint8_t *out) {
    hdr_job(); memcpy(raw,pixels,PLANE);
    site(SITE,YC); assert(!memcmp(raw,pixels,PLANE));
    uint32_t lit=hdr_release(out); hdr_end(); return lit;
}
static void hdr(void) {
    uint16_t *keep=malloc(PLANE), *plain=malloc(PLANE);
    uint32_t a,b,c;
    depth=1; choose(0x7d7,3);
    for (uint32_t m=1;m<=5;++m) {
        drive=0; choose(0x7d6,m);
        hdr_job(); fill(5); memcpy(plain,raw,PLANE); shoot(PRO_MF_MERGED);
        memcpy(keep,raw,PLANE); a=hdr_release(codes[0]); hdr_end();
        choose(0x7d6,0);
        b=hdr_plain(keep,codes[1]); c=hdr_plain(plain,codes[2]);
        assert(a==b && !memcmp(codes[0],codes[1],CELLS) && c && memcmp(codes[0],codes[2],CELLS));
        printf("  HDR JPEG with LIVE GND %u: map of the filtered RAW, %u lit cells, unfiltered %u\n",m,a,c);
    }
    /* One scene in both depths. Stock keeps a 14-bit frame on the 16-bit scale until the file is
     * written, so the map must be the same. An odd black level leaves the ordinary JPEG. */
    drive=1; hdr_job(); fill(5);
    for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=0;x<WIDTH;++x) raw[at(y,x)]&=0xfffc;
    memcpy(plain,raw,PLANE); a=hdr_release(codes[0]); hdr_end();
    depth=0x15; b=hdr_plain(plain,codes[1]);
    if (!a || a!=b || memcmp(codes[0],codes[1],CELLS)) { fprintf(stderr,"HDR JPEG: %u lit cells in 16 bits, %u in 14\n",a,b); exit(1); }
    for (unsigned k=0;k<4;++k) { hdr_black[k]=1024; assert(!hdr_plain(plain,codes[1])); hdr_black[k]=4096; }
    depth=0x29; assert(!hdr_plain(plain,codes[1]));
    depth=1; drive=0;
    printf("  HDR JPEG in 14 bits: the same map as in 16, %u lit cells. Ordinary with an odd black level and in 12 bits\n",a);

    const unsigned all=has_held();
    if (all) {
    choose(0x7d5,1); drive=1; press();
    hdr_job(); fill(0); memcpy(plain,raw,PLANE); shoot(PRO_MF_HELD); assert(!memcmp(raw,plain,PLANE));
    b=hdr_release(codes[1]); assert(b && mine()==2); hdr_end();
    hdr_job(); fill(1); shoot(PRO_MF_MERGED); assert(!mine());
    memcpy(keep,raw,PLANE); a=hdr_release(codes[0]); hdr_end();
    assert(a && memcmp(codes[0],codes[1],CELLS));
    choose(0x7d5,0); c=hdr_plain(keep,codes[1]);
    assert(a==c && !memcmp(codes[0],codes[1],CELLS));
    printf("  HDR JPEG with LIVE ND2: map of the merged RAW, %u lit cells, first frame alone %u\n",a,b);
    }

    /* DR800: the filter still runs, and the map is the one of the filtered RAW, as with DR100. */
    for (unsigned k=0;k<1+all;++k) {
        drive=k; choose(k?0x7d5:0x7d6,1); if (k) press();
        for (unsigned f=0;f<=k;++f) {
            hdr_job(); fill(f); put8(J+0xe1c,4); shoot(k && !f?PRO_MF_HELD:PRO_MF_MERGED);
            for (uint32_t y=0;(!k || f) && y<HEIGHT;++y) { uint32_t g=grad(y,1); for (uint32_t x=0;x<WIDTH;++x) {
                uint32_t v=sample(src(y,x),0);
                if (k) v=(v+sample(src(y,x),1)+1)>>1;
                else if (g<32768 && v>4096) v=4096+((v-4096)*g+16384)/32768;
                assert(raw[at(y,x)]==v);
            } }
            memcpy(keep,raw,PLANE); assert((get(J+0xe1c)&255)==4);
            a=hdr_release(codes[0]); hdr_end();
        }
        choose(k?0x7d5:0x7d6,0); put8(J+0xe1c,0);
        c=hdr_plain(keep,codes[1]); assert(a && a==c && !memcmp(codes[0],codes[1],CELLS));
    }
    put8(J+0xe1c,0);
    printf("  DR800 with LIVE GND%s: filter exact, DR800 tag kept, map of the filtered RAW, %u lit cells\n",all?" and LIVE ND":"",a);
    if (!all) { choose(0x7d7,0); depth=91; free(keep); free(plain); assert(!mapped && !mine()); return; }

    /* Fill every other stock window, so neither feature can open one. */
    drive=1; choose(0x7d5,1); press(); hdr_job(); fill(3); memcpy(plain,raw,PLANE);
    static uint32_t other[8][2]; unsigned n=0;
    while (n<8 && !CALL(0x02312F18,9,0,get(D+16),get(D+20),PLANE,0,0x7fc09100,0x7fc09104)) {
        other[n][0]=get(0x7fc09100); other[n++][1]=get(0x7fc09104);
    }
    held=n; shoot(PRO_MF_NO_WINDOW); held=0;
    assert(n && !memcmp(raw,plain,PLANE) && mine()==2);
    a=hdr_release(codes[0]);
    for (unsigned i=0;i<n;++i) { put(0x7fc09100,other[i][0]); assert(!CALL(0x02313520,other[i][1],0x7fc09100)); }
    hdr_end();
    /* The next two photos start a new pair in the same planes. */
    press(); hdr_job(); fill(0); shoot(PRO_MF_HELD); hdr_release(codes[0]); hdr_end();
    hdr_job(); fill(1); shoot(PRO_MF_MERGED); hdr_release(codes[0]); hdr_end(); assert(!mine());
    choose(0x7d5,0);
    printf("  %u other windows open: photo unchanged, HDR map %s, the next pair merges\n",n,a?"still made":"left out");
    choose(0x7d7,0); depth=91; free(keep); free(plain);
    assert(!mapped && !mine());
    puts("HDR JPEG with LIVE GND, LIVE ND, DR800 and no free window passed");
}

/* Stock puts one photo after another into memory group 1, 2, 3 and 0, and lists the group in
 * the low byte of the row's third word. Every place its still layout has for a RAW is used here,
 * with the row as stock's allocator wrote it. Group 0 lies in low memory, without a window. */
static bool on_low(uc_engine *uc, uc_mem_type type, uint64_t a, int size, int64_t v, void *u) {
    (void)uc;(void)type;(void)size;(void)v;(void)u;
    for (uint32_t i=0;i<512;++i) {                         /* a low 16 MB block of ours, used without a window */
        uint64_t pa=row_pa(i);
        if (get(POOL+i*56)!=(tag|(uint32_t)HDR_SUB<<24|HDR_KIND<<16) || a<pa || a>=pa+(1u<<24)) continue;
        check(uc_mem_map_ptr(cpu,pa,1u<<24,UC_PROT_READ|UC_PROT_WRITE,planes[plane_of(pa)].p)); low_block=pa; return true;
    }
    return false;
}
static void groups(void) {
    static const uint32_t order[]={1,2,3,0}, places[]={3,5,5,5}, start[]={1,4,9,14};
    uint64_t want[6]={0};
    uint8_t last=get(0x038ec484);
    uc_hook seen; check(uc_hook_add(cpu,&seen,UC_HOOK_MEM_WRITE,on_write,0,1ul,0ul));
    put8(0x038ec484,0);
    printf("Stock's own choice for eight photos:");
    for (unsigned i=0;i<8;++i) { uint32_t n=CALL(0x022CB150,0,0x1b,0); printf(" %u",n); assert(n==order[i%4]); put8(0x038ec484,n); }
    puts(""); put8(0x038ec484,last);
    for (unsigned o=0;o<4;++o) for (uint32_t n=0;n<places[order[o]];++n) {
        job_group=order[o];
        for (uint32_t k=0;k<n;++k) {                       /* older photos in the places before it */
            uint32_t open[]={0x7fc09000,0x1b,1,PLANE,1,job_group,0};
            put(0x7fc09000,0x500+k); put(0x7fc09004,0); put(0x7fc09008,1); assert(call(0x02293644,open,7)==1);
        }
        for (uint32_t m=1;m<=(n?1:5);++m) {
            choose(0x7d6,m); job();
            uint32_t r=POOL; while (get(r)!=(tag|0x011b0000)) r+=56;
            assert(get(r+4)==start[job_group]+n && (get(r+8)&255)==job_group);
            fill(m);
            shoot(PRO_MF_MERGED);
            if (!n) for (uint32_t y=0;y<HEIGHT;++y) for (uint32_t x=0;x<WIDTH;++x) assert(raw[at(y,x)]==filtered(sample(src(y,x),m),grad(y,m)));
            uint64_t h=hash(); if (!want[m]) want[m]=h;
            assert(h==want[m]); margins(m);
            site(PACK,PACKED); assert(h==hash());
            printf("  group %u place %2u at %x%08x, window %08x, GND %u: RAW %016llx\n",job_group,get(r+4),get(r+20),get(r+16),rawva,m,(unsigned long long)h);
            job_end();
        }
        for (uint32_t k=0;k<n;++k) { put(0x7fc09000,0x500+k); CALL(0x0229263C,0x7fc09000,0x1b,1,0); }
    }
    for (unsigned o=0;o<4;++o) {
        job_group=order[o]; choose(0x7d6,1); job(); fill(5);
        uint32_t r=POOL; while (get(r)!=(tag|0x011b0000)) r+=56;
        uint32_t w=get(r+8), a=get(r+16), h=get(r+20);
        put8(r+8,4); untaken("row says group 4",PRO_MF_BAD_POOL); put8(r+8,255); untaken("row says group 255",PRO_MF_BAD_POOL); put(r+8,w);
        put(J+0x2c,tag+1); untaken("wrong tag",PRO_MF_BAD_POOL); put(J+0x2c,tag);
        put(r+16,a+0x1000000); untaken("wrong address",PRO_MF_BAD_POOL); put(r+16,a);
        put(r+20,h+1); untaken("wrong address above 4 GB",PRO_MF_BAD_POOL); put(r+20,h);
        put(D+4,rawva+0x1000000); untaken("wrong window",PRO_MF_BAD_MAP); put(D+4,rawva);
        put(D,w%3+1); untaken("job and row name different groups",job_group?PRO_MF_BAD_POOL:PRO_MF_BAD_SHAPE);
        if (job_group) { put(D,0); untaken("job says group 0",PRO_MF_BAD_SHAPE); }
        put(D,4); put8(r+8,4); untaken("both say group 4",PRO_MF_BAD_SHAPE); put(r+8,w);
        put(D,w|256); untaken("group with a higher bit set",PRO_MF_BAD_SHAPE); put(D,w);
        job_end(); printf("  group %u: wrong rows or jobs refused, RAW untouched\n",job_group);
    }
    /* The HDR JPEG step reads the same RAW afterwards. */
    if (CALL(menu,0x7d7,3,0)==1 && CALL(value,2)==3) {
        uc_hook h; check(uc_hook_add(cpu,&h,UC_HOOK_MEM_UNMAPPED,on_low,0,1ul,0ul));
        uint32_t lit=0; depth=1; choose(0x7d6,1);
        for (unsigned o=0;o<3;++o) {
            job_group=order[o]; hdr_job(); fill(5); shoot(PRO_MF_MERGED);
            uint32_t n=hdr_release(codes[o?1:0]); hdr_end();
            if (low_block) check(uc_mem_unmap(cpu,low_block,1u<<24));
            if (!o) { lit=n; assert(n); }
            assert(!n || (n==lit && (!o || !memcmp(codes[0],codes[1],CELLS))));
            /* A photo without a map is an ordinary JPEG. Whether that is wanted is that file's business. */
            printf("  group %u: HDR JPEG %s, %u lit cells%s\n",job_group,n?"map of the filtered RAW as in group 1":"has NO map, ordinary JPEG",n,low_block?", its block in low memory":"");
            low_block=0;
        }
        choose(0x7d7,0); depth=91; check(uc_hook_del(cpu,h));
    } else puts("  no HDR JPEG in this build");
    check(uc_hook_del(cpu,seen)); choose(0x7d6,0); job_group=1; assert(!mapped && !mine());
    puts("LIVE GND in memory groups 1, 2, 3 and 0: passed");
}

static void bytes(const char *file, uint32_t va, uint32_t max) {
    int f=open(file,O_RDONLY); assert(f>=0);
    off_t n=lseek(f,0,SEEK_END); assert(n>0 && n<=max);
    void *p=mmap(0,n,PROT_READ,MAP_PRIVATE,f,0); assert(p!=MAP_FAILED);
    check(uc_mem_write(cpu,va,p,n)); munmap(p,n); close(f);
}
int main(int c, char **v) {
    /* ram plane tests menu value trace dispatch, then file@address or word=value */
    assert(c>8);
    setvbuf(stdout,0,_IOLBF,0);
    menu=strtoul(v[4],0,0); value=strtoul(v[5],0,0); trace=strtoul(v[6],0,0); ui_state=strtoul(v[7],0,0);
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0,0x4680000,UC_PROT_ALL));
    check(uc_mem_map(cpu,J,0x200000,UC_PROT_READ|UC_PROT_WRITE|UC_PROT_EXEC));
    bytes(v[1],0,0x4680000);
    for (int i=8;i<c;++i) {
        char *s=strchr(v[i],'@');
        if (s) { *s=0; bytes(v[i],strtoul(s+1,0,0),0x100000); }
        else { s=strchr(v[i],'='); assert(s); put(strtoul(v[i],0,0),strtoul(s+1,0,0)); }
    }
    put(0x898ff8,ui_state);
    static const uint32_t os[]={0x12b6834,0x12b6884,0x12b6094,0x12b64bc,0x12b65ac,0x12b6624,0x119e224,0x12e40f4,
                                0x12b7148,0x12b712c,0x12b720c,0x23221c8,0x12b92f0,
                                0x12b9054,0x12b90d4,0x5921c,0x49220,0x59234};
    for (unsigned i=0;i<sizeof os/4;++i) { put(os[i],0xe3a00000); put(os[i]+4,0xe12fff1e); }
    put(0x020ac5f8,0xe12fff1e);   /* stock handler after the shared UI hook */
    store_stand_in(menu);        /* stock's store itself needs the kernel */
    uc_hook h[4];
    if (getenv("MF_COUNT")) check(uc_hook_add(cpu,&h[3],UC_HOOK_BLOCK,on_block,0,1ul,0ul));
    check(uc_hook_add(cpu,&h[0],UC_HOOK_CODE,on_map,0,0x12b931cul,0x12b931cul));
    check(uc_hook_add(cpu,&h[1],UC_HOOK_CODE,on_unmap,0,0x2313520ul,0x2313520ul));
    check(uc_hook_add(cpu,&h[2],UC_HOOK_CODE,on_error,0,0x2311548ul,0x2311548ul));
    int f=open(v[2],O_RDONLY); assert(f>=0);
    photo=mmap(0,8754ul*PITCH,PROT_READ,MAP_PRIVATE,f,0); assert(photo!=MAP_FAILED);
    put(0x5c104,1000); put(0x5b624,0x120000);
    CALL(0x02293CF8,0); CALL(0x022912A4,0);
    for (char *s=strtok(v[3],","); s; s=strtok(0,",")) {
        depth=91; drive=0;
        if (!strcmp(s,"off")) refusals();
        else if (!strcmp(s,"gnd")) gnd();
        else if (!strcmp(s,"series")) series();
        else if (!strcmp(s,"guard")) guard();
        else if (!strcmp(s,"groups")) groups();
        else if (!strcmp(s,"low")) { pool_setup(); low_guard(0,2,99); }
        else if (!strncmp(s,"low",3)) { pool_setup(); low_guard(s[3]-'0',s[3]-'0',s[4]?(uint32_t)(s[4]-'0'):99); }   /* low0 to low2: one place, one more digit: one case */
        else if (!strncmp(s,"nd",2)) nd(atoi(s+2));
        else if (!strcmp(s,"star")) { store_told=0; star(1); star(2); assert(store_told); }
        else if (!strcmp(s,"dgo")) { dgo(0); dgo(1); }
        else if (!strcmp(s,"focus")) focus();
        else if (!strcmp(s,"es")) es_fast();
        else if (!strcmp(s,"hdr")) { store_told=0; hdr(); assert(store_told); }
        else if (!strcmp(s,"hidden")) { state_addr=strtoul(getenv("MF_STATE"),0,0); hidden(); }
        else if (!strcmp(s,"modes")) modes();
        else if (!strcmp(s,"stages")) { pool_setup(); stages(); }
        else if (!strcmp(s,"late")) { ui_only=strtoul(getenv("MF_UI"),0,0); pool_setup(); late(); }
        else if (!strcmp(s,"rules")) { state_addr=strtoul(getenv("MF_STATE"),0,0); rules(); }
        else if (!strcmp(s,"giveback")) { ui_only=strtoul(getenv("MF_UI"),0,0); give_back(); }
        else assert(!"unknown test");
    }
    assert(!stock_errors);
    check(uc_close(cpu));
    return 0;
}

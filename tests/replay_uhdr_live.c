// SPDX-License-Identifier: GPL-2.0-only
// Offline guest only. Run via replay_uhdr_live.py, which checks the RAM fingerprint.
// The linked slots, both patched call sites, and the stock 2.13 pool allocator,
// mapper, sizer and JPEG writer run as ARM code. Only the scheduler, clock, page
// table writer and card driver are modelled.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "room_image.h"
#include "../payload/src/pro_memory.h"
#include "../payload/src/pro_hdr_heif_neon.h"

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define REQUIRE(e) do { if (!(e)) { fprintf(stderr,"%s line %d failed %s\n",name,__LINE__,#e); exit(1); } } while (0)
enum { RAM_SIZE=0x466c000, JOB=0x7fb00000, CTX=0x4800000, STACK=0x4a00000, END=0x4c00000, DRIVER=END+0x1000,
       FIRST=DRIVER+0x800, COMPLETE=FIRST+16, CONTROL=CTX+0x2000,
       RAW_PA=0x89000000, RAW_MAP=0xd000000, PITCH=23616, ROWS=8749, POOL=0x399fbd0, HANDLES=0x2a32f64,
       KIND=0x2b, SUB=0x5f, TABLE=0x3400000 };
static const char *name="setup";
static uc_engine *cpu;
static u8 *phys, *jpeg, *image;
static u32 jpeg_len, raw_len, menu_value;
static struct { u32 va, size; u64 pa; } win[16];
static u32 submits, driver_lr, wrote_lo, wrote_hi, tail_lo, tail_hi, jva, waits, events, card_error;
static u64 submitted_pa[2], insns, allocs_seen;
static u32 submitted_len[2], fail_alloc, fail_map, leave_kind, open_at_card, late_writes, late_calls, purges;
/* Writes to our work memory, the count at the last emptying of the caches, and frees after a write. */
static u32 work_writes, work_clean, work_freed, work_dirty;
static u32 min_stack; static u8 *saved; static u32 saved_len;

static void check(uc_err e) { if (e) { fprintf(stderr,"%s: unicorn %s pc=%llx\n",name,uc_strerror(e),
    ({u32 p=0;uc_reg_read(cpu,UC_ARM_REG_PC,&p);(unsigned long long)p;})); exit(1); } }
static u32 reg(int r) { u32 v; check(uc_reg_read(cpu,r,&v)); return v; }
static void set(int r, u32 v) { check(uc_reg_write(cpu,r,&v)); }
static u32 get(u32 a) { u32 v; check(uc_mem_read(cpu,a,&v,4)); return v; }
static void put(u32 a, u32 v) { check(uc_mem_write(cpu,a,&v,4)); }
static u32 get8(u32 a) { u8 v; check(uc_mem_read(cpu,a,&v,1)); return v; }
static void put8(u32 a, u32 v) { u8 b=(u8)v; check(uc_mem_write(cpu,a,&b,1)); }
static void ret(u32 v) { set(UC_ARM_REG_R0,v); set(UC_ARM_REG_PC,reg(UC_ARM_REG_LR)&~1u); }

static void drop(u32 va, u32 size) {
    for (int i=0;i<16;++i) if (win[i].size && win[i].va<va+size && va<win[i].va+win[i].size) {
        check(uc_mem_unmap(cpu,win[i].va,win[i].size)); win[i].size=0; }
}
static u64 to_pa(u32 va) {
    for (int i=0;i<16;++i) if (win[i].size && va-win[i].va<win[i].size) return win[i].pa+(va-win[i].va);
    return va;
}
/* The lock of stock's memory list, 0x79. Stock takes a block away only while it has it, so one that has to go while we
 * hold the lock goes as we give it back. Every write of ours must be inside, at no freed place, and out of the cache by then. */
enum { LOCK=0x79, CLOCK=0x5c104 };
static u32 watching, held, takes, busy_at, late, waited, naked, naked_pc, after_free, dirty_lines, gone_id, take_part, take_any, own_id;
static u64 held_from, longest, gone_pa[2], gone_size[2], take_pa;
static u8 *dirty;                                   /* a bit for every 64 bytes of memory */
static void free_row(u32 id);
static u64 row_pa(u32 id) { for (u32 n=0;n<512;++n) if (get(POOL+56*n)==id) return get(POOL+56*n+16)|(u64)get(POOL+56*n+20)<<32; return 0; }
static void go_away(u32 id) {
    if (held) { gone_id=id; return; }
    const u32 k=id==own_id ? 0 : 1; gone_pa[k]=row_pa(id); gone_size[k]=k ? 0x5000000u : 1u<<24;
    free_row(id);
}
static void take_lock(void) {
    const u32 lr=reg(UC_ARM_REG_LR), ours=lr<0x2291000u || lr>=0x2296000u;
    REQUIRE(!held);                                 /* or it would wait for itself */
    if (ours) {
        int32_t limit=(int32_t)reg(UC_ARM_REG_R1); REQUIRE(limit>0 && limit<=1000);
        if (++takes==busy_at) { ret(~49u); return; }
        if (late) {                                /* someone else has it for 190 ms, again and again */
            const u32 ms=limit<190 ? (u32)limit : 190; --late; waited+=ms; put(CLOCK,get(CLOCK)+(ms+9)/10);
            REQUIRE(waited<=1000);
            if (ms<190) { ret(~49u); return; }
        }
        held=1; held_from=insns;
    }
    ret(0);
}
static void give_lock(void) {
    put(CLOCK,get(CLOCK)+1);                        /* time passes */
    if (held) {
        REQUIRE(!dirty_lines); held=0; if (insns-held_from>longest) longest=insns-held_from;
        if (gone_id) { u32 id=gone_id; gone_id=0; go_away(id); }
    }
    ret(0);
}
static void lines(u64 pa, u32 n, int set) {
    for (u64 l=pa>>6;l<=(pa+n-1)>>6;++l) {
        u8 bit=(u8)(1u<<(l&7)), *at=dirty+(l>>3);
        if (set && !(*at&bit)) { *at|=bit; ++dirty_lines; }
        if (!set && *at&bit) { *at&=(u8)~bit; --dirty_lines; }
    }
}
static void block(uc_engine *uc, uint64_t pc, uint32_t size, void *arg) { (void)uc;(void)pc;(void)arg; insns+=size/4; }

/* Every byte the payload changes in a JPEG window must be cleaned to memory
 * before the card driver may read it, and must stay in the known ranges. */
static void write_hook(uc_engine *uc, uc_mem_type t, uint64_t a, int size, int64_t v, void *arg) {
    (void)uc;(void)t;(void)v;(void)arg;
    late_writes+=submits!=0;                        /* stock writes nothing up there either */
    for (int i=0;i<16;++i) if (win[i].size && win[i].pa==to_pa(jva) && a-win[i].va<win[i].size) {
        u32 o=(u32)a-win[i].va;
        if (o<jpeg_len) { if (o<wrote_lo) wrote_lo=o; if (o+size>wrote_hi) wrote_hi=o+size; }
        else { if (o<tail_lo) tail_lo=o; if (o+size>tail_hi) tail_hi=o+size; }
    }
}
static void work_hook(uc_engine *uc, uc_mem_type t, uint64_t a, int size, int64_t v, void *arg) {
    (void)uc;(void)t;(void)size;(void)v;(void)arg;
    if (!submits && !(jva && a-jva<0x5000000u)) ++work_writes;      /* all but the JPEG itself */
}
static void take_hook(void);
static u32 take_kind;
/* All of it: our block and the JPEG, in a window or in low memory. */
static void ours_hook(uc_engine *uc, uc_mem_type t, uint64_t a, int size, int64_t v, void *arg) {
    (void)uc;(void)t;(void)v;(void)arg;
    if (!watching || submits) return;
    u64 pa=to_pa((u32)a);
    if (!held && !naked++) naked_pc=reg(UC_ARM_REG_PC);
    lines(pa,(u32)size,1);
    for (int k=0;k<2;++k) after_free+=gone_size[k] && pa-gone_pa[k]<gone_size[k];
    if (take_part==1 && !take_any) { take_any=1; take_pa+=row_pa(own_id); }      /* at the RAW release: a place in our new block */
    if (take_part && (take_part==3 ? pa-take_pa<jpeg_len : take_pa-pa<(u32)size)) take_hook();
}
static void stack_hook(uc_engine *uc, uc_mem_type t, uint64_t a, int size, int64_t v, void *arg) {
    (void)uc;(void)t;(void)size;(void)v;(void)arg; if (a<min_stack) min_stack=(u32)a; }

static void submit(void) {
    u32 pc=reg(UC_ARM_REG_PC), slot=(pc-FIRST)/4, sp=reg(UC_ARM_REG_SP), len=get(sp);
    REQUIRE(submits<2 && slot<2);
    u64 pa=reg(UC_ARM_REG_R2)|(u64)reg(UC_ARM_REG_R3)<<32;
    /* A refused photo can leave bytes behind the picture, inside the block of its JPEG. Its length does not count them. */
    REQUIRE(!held && !dirty_lines && (take_kind || busy_at || waited || tail_hi<=len+(tail_hi ? 0 : 1)));
    submitted_pa[submits]=pa; submitted_len[submits]=len;
    open_at_card=0;
    for (u32 i=0;i<85;++i) open_at_card+=get(0x34e1768+0x20+32*i)!=0;
    if (leave_kind) put8(0x34e1768,0);              /* the camera leaves shooting during the write */
    if (!submits) { free(saved); saved=malloc(len); saved_len=len; memcpy(saved,phys+pa,len); }
    else REQUIRE(len==saved_len && !memcmp(saved,phys+pa,len));
    ++submits;
    u32 cb=sp+16;
    REQUIRE(get(cb)==(slot ? 0x2295be8u : 0x2295b78u));
    driver_lr=reg(UC_ARM_REG_LR);
    set(UC_ARM_REG_R0,get(cb+4)); set(UC_ARM_REG_R1,2); set(UC_ARM_REG_R2,card_error);
    set(UC_ARM_REG_LR,COMPLETE); set(UC_ARM_REG_PC,get(cb));
}

static void stub(uc_engine *uc, uint64_t pc, uint32_t size, void *arg) {
    (void)uc;(void)size;(void)arg;
    u32 a=reg(UC_ARM_REG_R0), b=reg(UC_ARM_REG_R1), c=reg(UC_ARM_REG_R2), d=reg(UC_ARM_REG_R3), sp=reg(UC_ARM_REG_SP);
    switch ((u32)pc) {
    case 0x12b6834: if (a==LOCK) take_lock(); else ret(0); return;
    case 0x12b6884: if (a==LOCK) give_lock(); else ret(0); return;
    case 0x2312128: REQUIRE(!held); ++purges; work_clean=work_writes; late_calls+=submits && reg(UC_ARM_REG_LR)-0x229951cu>0xfa8u; ret(0); return;   /* empties all caches. Stock's own save, 0x0229951C to 0x0229A4C4, calls it too */
    case 0x229263c:                                 /* no write of ours may still wait in a cache here */
        if (b==KIND && c==SUB && work_writes) { work_dirty+=work_clean!=work_writes; ++work_freed; work_writes=work_clean=0; }
        /* fall through */
    case 0x2313520: late_calls+=submits!=0; return;   /* free, unmap */
    case 0x2293644: ++allocs_seen; if (fail_alloc) ret(0); return;
    case 0x2312f18: late_calls+=submits!=0; if (fail_map && !--fail_map) ret(1); return;
    case 0x12b7148: if (a) put(a,0); if (b) put(b,0); ret(0); return;
    case 0x12b931c: {                               /* page table writer */
        u32 n=get(sp); u64 pa=c|(u64)d<<32;
        REQUIRE(!(n&0xffffff) && !(pa&0xffffff) && a>=0x86000000u);
        drop(a,n);
        for (int i=0;i<16;++i) if (!win[i].size) {
            win[i].va=a; win[i].size=n; win[i].pa=pa;
            check(uc_mem_map_ptr(cpu,a,n,UC_PROT_ALL,phys+pa)); ret(0); return; }
        REQUIRE(!"windows"); return; }
    case 0x59224:
        REQUIRE(a && b && (int32_t)(a+b)>(int32_t)a);
        lines(to_pa(a),b,0); ret(0); return;
    case 0x12b6094: ret(17); return;
    case 0x12b65ac: events|=b; ret(0); return;
    case 0x12b6534: put(b,events); events=0; ++waits; ret(0); return;
    case 0x12b4594: { static const char s[]="A:\\DCIM\\TEST"; check(uc_mem_write(cpu,b,s,sizeof s)); ret(0); return; }
    case 0x12b1c9c: ret(1); return;
    case FIRST: case FIRST+4: submit(); return;
    case COMPLETE: ret(0); set(UC_ARM_REG_PC,driver_lr); return;
    default: ret(0);
    }
}

static void load(const char *path, u32 at) {
    FILE *f=fopen(path,"rb"); REQUIRE(f);
    static u8 b[1<<20]; size_t n=fread(b,1,sizeof b,f); fclose(f);
    REQUIRE(n && n<sizeof b); check(uc_mem_write(cpu,at,b,n));
}
static u8 *slurp(const char *path, u32 *n) {
    FILE *f=fopen(path,"rb"); REQUIRE(f); fseek(f,0,SEEK_END); *n=(u32)ftell(f); rewind(f);
    u8 *b=malloc(*n); REQUIRE(b && fread(b,1,*n,f)==*n); fclose(f); return b;
}
static u32 call(u32 pc, u32 a, u32 b, u32 c, u32 d, u32 s0, u32 s1, u32 s2, u32 s3) {
    u32 s[4]={s0,s1,s2,s3}; check(uc_mem_write(cpu,STACK,s,16));
    set(UC_ARM_REG_R0,a);set(UC_ARM_REG_R1,b);set(UC_ARM_REG_R2,c);set(UC_ARM_REG_R3,d);
    set(UC_ARM_REG_SP,STACK);set(UC_ARM_REG_LR,END); check(uc_emu_start(cpu,pc,END,0,0));
    REQUIRE(reg(UC_ARM_REG_PC)==END && reg(UC_ARM_REG_SP)==STACK); return reg(UC_ARM_REG_R0);
}
static u32 log_at[2], slot_now;                    /* g_pro_uhdr_log of both slots, 0 for an older build */
static u32 find(u32 kind, u32 sub) { return call(0x2291b7c,JOB+0x2c,kind,sub,0,0,0,0,0); }
static u32 leases(void) { u32 n=0; for (u32 i=0;i<85;++i) n+=get(0x34e1768+0x20+32*i)!=0; return n; }

typedef struct { u32 off, size, value; } Field;
static Field *fields; static u32 field_count, menu_addr;
static u8 *raw;
typedef struct { const char *name; u32 expect; u32 menu, fail_alloc, map_at_save, map_at_raw, off, size, val, error,
                 crop_jpeg, late_off, late_size, late_val, twice, blank, stale, wrote, away, low, size_wh, gain_wh, shifted, adapter, leave, again, group, mid,
                 coarse, same, why, value, fill, raw_only, at, take, raw_at, busy, late_busy, waits, late_waits, conv; } Case;     /* coarse: RAW in steps of four, as in 14 bits. same: the file of the case before */

/* mid: the place of a group 0 RAW goes away while our code is halfway through the photo.
 * 1 row freed, 2 memory mode change, 3 Playback's full layout, 4 the same but gone again a quarter later, 5 no mark of a photo in work. */
static void free_row(u32 id) {                      /* as stock: later rows move down by one, lowest first */
    u32 n=0; while (n<512 && get(POOL+56*n)!=id) ++n;
    REQUIRE(n<512);
    for (u32 i=n;i<511;++i) for (u32 k=0;k<56;k+=4) put(POOL+56*i+k,get(POOL+56*(i+1)+k));
    for (u32 k=0;k<56;k+=4) put(POOL+56*511+k,0);
    put(0x39a6d3c,get(0x39a6d3c)-1);                /* number of rows */
}
static u32 mid_kind, mid_done, mid_late, mid_row, mid_from;
static void mid_hook(uc_engine *uc, uc_mem_type ty, uint64_t a, int size, int64_t v, void *arg) {
    (void)uc;(void)ty;(void)size;(void)v;(void)arg;
    u32 line=((u32)a-mid_from)/PITCH;
    if (mid_done) ++mid_late;
    if (!mid_done && line>=ROWS/2) {
        mid_done=1;
        if (mid_kind==1) go_away(get(POOL+56*mid_row));
        else if (mid_kind==2) put8(0x399b348,1);
        else if (mid_kind==5) put(0x01cbf4d8,~0x2008u);
        else { put8(0x3b9fde7,1); put(0x1878010,7); }
    }
    if (mid_done==1 && mid_kind==4 && line>=ROWS/4*3) { mid_done=2; put(0x1878010,1); }
}

/* at: memory goes away while our save works on it. 1 as the gain map is encoded, 2 with the first byte behind the picture,
 * 3 with the last one, 4 before we start, 5 in the gray picture, 6 in the middle of the encoder, 7 with the saved header,
 * 8 in the middle behind the picture, 9 with the new header. take: 1 the JPEG's row, 2 stock's mark, 3 the row of our own block.
 * raw_at: our block goes at the RAW release, 1 in the middle of the grid, 2 with its head.
 * busy, late_busy: which of our requests for the lock gets none, at the RAW release and at the save. ~0: the last one, -60: 59 before it.
 * waits, late_waits: that many requests get it only after 190 ms. */
static u32 take_kind, take_done, take_id[2];
static void take_hook(void) {
    if (take_done++) return;
    if (take_kind==2) put(0x01cbf4d8,~0x2008u); else go_away(take_id[take_kind==3]);
}

static u32 sof(const u8 *j, u32 set_wh, u8 *edit) {
    for (u32 o=2;;) {
        if (j[o+1]>=0xc0 && j[o+1]<=0xc2) {
            u32 was=(u32)j[o+7]<<24|(u32)j[o+8]<<16|(u32)j[o+5]<<8|j[o+6];
            if (set_wh) { edit[o+5]=set_wh>>8; edit[o+6]=set_wh; edit[o+7]=set_wh>>24; edit[o+8]=set_wh>>16; }
            return was;
        }
        o+=2+(j[o+2]<<8|j[o+3]);
    }
}
/* Stock hands blocks out from the top. With older shots holding all of those above, the low ones are used. */
static void fill_high(void) {
    for (u32 pass=0,n=0,i=0;pass<2;++pass) for (i=0;pass ? i<n : 1;++i) {
        put(CTX+0x400,9+i/200); put(CTX+0x404,0); put(CTX+0x408,4);
        if (!pass) {
            if (call(0x2293644,CTX+0x400,KIND,i%200,1<<24,1,call(0x2293b3c,CTX+0x400,KIND,0,0,0,0,0,0),0,0)!=1) break;
            ++n;
        } else {
            u32 e=call(0x2291b7c,CTX+0x400,KIND,i%200,0,0,0,0,0);
            REQUIRE(e && n>300);
            if (!get(e+12) && get(e+8)<0x7e000000u) call(0x229263c,CTX+0x400,KIND,i%200,1<<24,0,0,0,0);
        }
    }
}

/* Which of the two JPEGs of a job stock saves: 0 made after CLARITY, block 0x22. 1 straight from the RAW, block 0x21. */
static u32 part;
#define PART (JOB+0x270*part)

/* Stock's data. Each case starts from the same, so what one leaves behind in stock's lists cannot reach the next. */
enum { DATA=0x2720000 };
static u8 *fresh;

static void scenario(const Case *t, u32 hdr_out, const char *out) {
    name=t->name; memcpy(phys+DATA,fresh,RAM_SIZE-DATA); check(uc_ctl_flush_tb(cpu));
    u32 real_wh=sof(jpeg,t->size_wh,jpeg);
    for (int i=0;i<16;++i) if (win[i].size) drop(win[i].va,win[i].size);
    static u8 zero[0x8000]; check(uc_mem_write(cpu,JOB,zero,sizeof zero));
    u32 before=menu_value; (void)before;
    put8(menu_addr,t->menu);
    /* Pool and lease state as stock leaves them after start. */
    static u8 pool[0x7200]; check(uc_mem_write(cpu,POOL,pool,0x7000));
    put(0x39a6d3c,0); put(0x01cbf4d8,0x2000);
    for (u32 i=0;i<86;++i) for (u32 k=0;k<8;++k) put(0x34e1768+32*i+4*k,0);
    for (u32 i=0;i<85;++i) put(HANDLES+4*i,0);
    put(0x34e1768,2);
    for (u32 i=0;i<field_count;++i) for (u32 k=0;k<fields[i].size;++k) put8(JOB+fields[i].off+k,fields[i].value>>(8*k));
    /* A RAW of group 0 comes from stock's allocator, because our code looks for its row in stock's table. */
    u32 raw_pa=RAW_PA;
    static u32 all_takes[2];                                       /* requests for the lock in a whole photo */
    put(CLOCK,1000); held=naked=after_free=gone_id=take_part=take_any=takes=0; memset(gone_size,0,sizeof gone_size); REQUIRE(!dirty_lines);
    own_id=(get(JOB+0x2c)&0xffff)|SUB<<24|KIND<<16;
    put8(0x399b348,0); put8(0x2fecd64,9); put(0x1878010,0); put8(0x3b9fde7,0);
    jva=0; submits=work_writes=work_clean=work_freed=work_dirty=0;
    if (t->group==4) {
        put(JOB+0x30,0); put(JOB+0x34,0);
        REQUIRE(call(0x2293644,JOB+0x2c,0x1b,1,8921*PITCH,1,0,0,0)==1);
        for (u32 i=0;i<512;++i) if (get(POOL+56*i)==((get(JOB+0x2c)&0xffff)|0x011b0000)) raw_pa=get(POOL+56*i+16);
        put(JOB+0x34,4);
        REQUIRE(raw_pa<0x80000000u);
    }
    u32 v[13]={t->group ? t->group&3 : 1,0,raw_pa+71*PITCH,0,raw_pa,0,ROWS*PITCH,PITCH,23328,ROWS,0x50000001,0,0};
    check(uc_mem_write(cpu,JOB+0x38,v,48));
    memcpy(phys+raw_pa+71*PITCH,raw,raw_len);
    if (t->coarse) for (u32 i=0;i<raw_len/2;++i) ((u16 *)(void *)(phys+raw_pa+71*PITCH))[i]&=0xfffc;
    if (t->blank) for (u32 i=0;i<raw_len/2;++i) ((u16 *)(void *)(phys+raw_pa+71*PITCH))[i]=5000;
    if (t->away) { put(0x1878010,t->away==1 ? 7 : 1); put8(0x3b9fde7,1); }     /* Playback's full layout: in, or gone again */
    if (t->adapter) { put8(JOB+0x944,1); put8(JOB+0x5d68,1); put8(JOB+(t->adapter==1 ? 0x5d69 : 0x5d72),1); }
    if (t->size) for (u32 k=0;k<t->size;++k) put8(JOB+t->off+k,t->val>>(8*k));
    /* Stock hands blocks out from the top, above 4 GB and behind a mapping
     * window as in the camera recordings. With older shots holding all of
     * those, the low blocks are used, which stock leaves identity mapped. */
    if (t->low && t->low!=3) fill_high();
    if (t->raw_only && log_at[slot_now]) {                         /* the photo before had HDR and no JPEG: RAW only, same tag */
        u32 at=log_at[slot_now]; put(at+4,1); put(at+16,get(JOB+0x2c)); put(at+20,UHDR_MADE); put(at+24,0);
    }
    /* Stock maps the RAW as owner 12. Conversion itself is not modelled. */
    u32 va=CTX+0x100, h=CTX+0x104;
    REQUIRE(!call(0x2312f18,12,0,raw_pa,0,RAW_MAP,1,va,h));
    put(JOB+0x3c,get(va)+(t->shifted ? 71*PITCH : 0));
    u32 raw_handle=get(h), raw_va=get(va), base_leases=leases();
    REQUIRE(raw_va==(t->group==4 ? raw_pa : 0x86000000u) && (base_leases || t->group==4));
    allocs_seen=0; fail_alloc=t->fail_alloc; fail_map=t->map_at_raw; insns=0; allocs_seen=0;
    u32 produce=0; uc_hook mh;
    mid_kind=t->mid; mid_done=mid_late=0; mid_from=raw_pa+71*PITCH;
    if (t->mid) {
        for (mid_row=0;mid_row<512 && get(POOL+56*mid_row)!=((get(JOB+0x2c)&0xffff)|0x011b0000);++mid_row) {}
        REQUIRE(t->group==4 && mid_row<512);
        check(uc_hook_add(cpu,&mh,UC_HOOK_MEM_READ,(void *)mid_hook,NULL,mid_from,mid_from+ROWS*PITCH-1));
        check(uc_ctl_flush_tb(cpu));
    }
    late=t->waits; waited=0; busy_at=t->busy==~0u ? all_takes[0] : t->busy; take_kind=3; take_id[1]=own_id; take_done=0;
    if (t->raw_at) { take_part=1; take_pa=t->raw_at==1 ? 0x1000+546*1456 : 0; }
    watching=1;
    for (u32 again=0;again<=t->twice;++again) {
        /* Patched stock call site, with the registers stock holds there. */
        if (again) { REQUIRE(!call(0x2312f18,12,0,raw_pa,0,RAW_MAP,1,va,h));
                     put(JOB+0x3c,get(va)+(t->shifted ? 71*PITCH : 0)); raw_handle=get(h); }
        put(CTX+0x200,JOB);
        for (int r=UC_ARM_REG_R4;r<=UC_ARM_REG_R9;++r) set(r,0xabc00000u+r);
        set(UC_ARM_REG_R4,CTX+0x200); set(UC_ARM_REG_R5,raw_handle);
        set(UC_ARM_REG_R0,raw_handle); set(UC_ARM_REG_R1,JOB+0x3c); set(UC_ARM_REG_SP,STACK);
        set(UC_ARM_REG_R11,STACK+0xe8);
        u64 start=insns; min_stack=STACK;
        check(uc_emu_start(cpu,0x230471c,0x2304720,0,0));
        produce=(u32)(insns-start);
        REQUIRE(reg(UC_ARM_REG_PC)==0x2304720 && !reg(UC_ARM_REG_R0) && reg(UC_ARM_REG_SP)==STACK);
        REQUIRE(reg(UC_ARM_REG_R4)==CTX+0x200 && reg(UC_ARM_REG_R5)==raw_handle &&
                reg(UC_ARM_REG_R6)==0xabc00000u+UC_ARM_REG_R6 && reg(UC_ARM_REG_R11)==STACK+0xe8);
        /* Stock's unmap clears the address of a window. A low RAW has none, and its address stays, with the menu on STOCK as well. */
        REQUIRE(get(JOB+0x3c)==(t->group==4 ? raw_va+(t->shifted ? 71*PITCH : 0) : 0) && !leases());
    }
    u32 deep=STACK-min_stack;
    watching=take_part=busy_at=0; REQUIRE(!held && !dirty_lines && (!t->raw_at || take_done) && (t->waits!=5 || !late)); late=0;
    if (naked || after_free) { fprintf(stderr,"%s: %u writes outside the lock, first at %x, %u to freed memory\n",name,naked,naked_pc,after_free); exit(1); }
    if (!all_takes[0]) all_takes[0]=takes;
    takes=0; memset(gone_size,0,sizeof gone_size);
    if (t->mid) {
        check(uc_hook_del(cpu,mh)); put8(0x399b348,0);
        printf("    gone halfway: %u reads of the photo after it, codes %s\n",mid_late,find(KIND,SUB) ? "kept" : "dropped");
        REQUIRE(mid_done && mid_late<=1456*8 && !find(KIND,SUB));   /* at most the rest of one line */
    }
    REQUIRE(!work_dirty && (t->wrote!=1 || work_freed));            /* a dark photo gives its block back clean */
    work_freed=0;
    drop(raw_va,RAW_MAP);
    fail_alloc=0; fail_map=0;
    if (t->low==3) fill_high();                                    /* our block came before the high ones ran out */
    if (log_at[slot_now] && t->fill) {                             /* other photos of a long burst are noted meanwhile */
        u32 at=log_at[slot_now], n=get(at+4);
        for (u32 k=0;k<t->fill;++k,++n) { put(at+16+32*(n&7),0x7000+k); put(at+16+32*(n&7)+4,1); }
        put(at+4,n);
    }
    u32 live=find(KIND,SUB)!=0;
    if (!t->menu) REQUIRE(!live && !allocs_seen);
    if (t->stale) { u32 e=find(KIND,SUB); phys[(get(e+8)|(u64)get(e+12)<<32)+4]^=1; }
    /* Stock encoder output buffer: same allocator, mapper and size routine. */
    u32 cap=call(0x12dca44,get8(JOB+0xd46),get8(JOB+0x8e1),get8(JOB+0x8da),0,0,0,0,0);
    REQUIRE(cap>=jpeg_len);
    REQUIRE(call(0x2293644,JOB+0x2c,KIND,0x22-part,cap,1,call(0x2293b3c,JOB+0x2c,KIND,0,0,0,0,0,0),0,0)==1);
    u32 e=find(KIND,0x22-part); REQUIRE(e);
    u32 lo=get(e+8), hi=get(e+12);
    REQUIRE(!call(0x2312f18,0xf,0,lo,hi,cap,1,va,h));
    jva=get(va); base_leases=leases();
    if (getenv("UHDR_VERBOSE")) printf("    JPEG pa %x%08x va %08x cap %x\n",hi,lo,jva,cap);
    REQUIRE(t->low ? jva==lo && !hi : jva>=0x86000000u && (hi || lo>=0x86000000u));   /* after a RAW of group 0 stock takes 0xEA000000 */
    u8 *mem=phys+(lo|(u64)hi<<32);
    memset(mem,0x5a,cap); memcpy(mem,jpeg,jpeg_len);
    put(PART+0x41a8,jva); put(PART+0x41b0,lo); put(PART+0x41b4,hi); put(PART+0x41b8,jpeg_len);
    put(CTX+0x1c+4,CONTROL); put8(CTX+0x1c,0);
    /* The other part still describes the last photo that used it, as in the camera. Its block is long gone. */
    u32 other=JOB+0x270*!part; put(other+0x41a8,0x86000000); put(other+0x41b0,0x69000000); put(other+0x41b4,1); put(other+0x41b8,0x2c70546);
    if (t->late_size) for (u32 k=0;k<t->late_size;++k) put8((t->late_off>=0x41a8 && t->late_off<0x4290 ? PART : JOB)+t->late_off+k,t->late_val>>(8*k));
    if (t->crop_jpeg) mem[t->crop_jpeg]^=1;
    submits=events=waits=0; wrote_lo=tail_lo=~0u; wrote_hi=tail_hi=0; card_error=t->error;
    if (t->conv) { free_row(own_id); put8(JOB+0x935,1); }          /* a conversion after a RAW-only photo: stock has emptied its table */
    if (t->low==2) put8(0x399b348,1);                              /* a memory mode change has begun */
    purges=0; fail_map=t->map_at_save; leave_kind=t->leave; late_writes=late_calls=0;
    static u32 grown;                                              /* length of the first photo with its map */
    take_kind=t->take; take_done=0; late=t->late_waits; waited=0; busy_at=t->late_busy>>31 ? all_takes[1]+1+t->late_busy : t->late_busy;
    take_id[0]=(get(JOB+0x2c)&0xffff)|(0x22-part)<<24|KIND<<16; take_id[1]=(get(JOB+0x2c)&0xffff)|SUB<<24|KIND<<16;
    if (t->at) {
        u64 own=row_pa(own_id), at=lo|(u64)hi<<32; u32 more=grown-jpeg_len;
        REQUIRE(own && grown>jpeg_len+8192 && (t->low ? !hi && own<0x86000000u : own>=0x86000000u));
        take_pa=t->at==1 ? own+0x400000 : t->at==5 ? own+0x200000+546*1456 : t->at==6 ? own+0x400000+more/2 : t->at==7 ? own+0x700000 :
            t->at==2 ? at+jpeg_len : t->at==8 ? at+jpeg_len+more/2 : t->at==3 ? at+grown-1 : at;
        if (t->at==4) take_hook(); else take_part=t->at==9 ? 3 : 2;
    }
    u32 fp=STACK+0x80, status=fp-0x15, listed=get(PART+0x41b8);
    put(status&~3u,0xffffffff);
    set(UC_ARM_REG_SP,STACK); set(UC_ARM_REG_R11,fp); set(UC_ARM_REG_R4,CTX); set(UC_ARM_REG_R5,part); set(UC_ARM_REG_R0,JOB);
    u64 start=insns; min_stack=STACK; watching=1;
    check(uc_emu_start(cpu,0x22fa6e8,0x22fa6f8,0,0));
    watching=take_part=busy_at=0; REQUIRE(!held && !dirty_lines && (t->late_waits!=5 || !late)); late=0;
    if (naked || after_free) { fprintf(stderr,"%s: %u writes outside the lock at the save, first at %x, %u to freed memory\n",name,naked,naked_pc,after_free); exit(1); }
    if (!all_takes[1]) all_takes[1]=takes;
    u32 save=(u32)(insns-start), result=reg(UC_ARM_REG_R0);
    REQUIRE(reg(UC_ARM_REG_PC)==0x22fa6f8 && reg(UC_ARM_REG_SP)==STACK && reg(UC_ARM_REG_R4)==CTX && reg(UC_ARM_REG_R5)==part);
    if (t->at) {
        u32 n=0; for (u32 i=jpeg_len;i<cap;++i) if (mem[i]!=0x5a) n=i-jpeg_len+1;
        printf("    gone during the save: %u bytes behind the picture\n",n);
        REQUIRE(take_done && (t->at==1 || (t->at>=4 && t->at<7) ? !n : t->at==2 || t->at==7 ? n && n<=2048 :
            t->at==8 ? n>=(grown-jpeg_len)/2 && n<=(grown-jpeg_len)/2+0x8000 : n==grown-jpeg_len));
    }
    fail_map=0; leave_kind=0; put8(0x34e1768,2); if (t->low==2) put8(0x399b348,0);
    REQUIRE(open_at_card==base_leases && !late_writes && !late_calls);   /* ours are closed, and nothing follows the write */
    u32 want=get8(JOB+0x4195)==2 ? 2 : 1;
    REQUIRE(submits==want && submitted_pa[0]==(lo|(u64)hi<<32));   /* one stock save, never retried */
    REQUIRE(get(PART+0x41b8)==saved_len && leases()==base_leases && !find(KIND,SUB));
    REQUIRE(get(other+0x41b0)==0x69000000 && get(other+0x41b8)==0x2c70546);
    u32 grew=saved_len!=listed;
    if (grew && !grown) grown=saved_len;
    if (grew!=t->expect && log_at[slot_now]) { u32 at=log_at[slot_now], k=at+16+32*((get(at+4)-1)&7);
        fprintf(stderr,"%s: photos %u, made %u, saved %u, value %x, lit %u\n",name,get(at+4),get(k+4),get(k+8),get(k+12),get(k+16)); }
    REQUIRE(grew==t->expect && (!grew || purges));
    u32 why=0;
    if (log_at[slot_now]) {                                        /* the build says for every photo why it has a map or not */
        u32 at=log_at[slot_now], n=get(at+4), shot=at+16+32*((n-1)&7);
        if (t->conv) REQUIRE(n==1 && get(shot+4)==1 && !get(shot+8) && !get(at+8) && !get(at+12));      /* no line, no message */
        else if (t->menu==3) {
            REQUIRE(n && get(shot)==get(JOB+0x2c)); why=get(shot+8);
            REQUIRE(why && (why==UHDR_DONE)==grew && (!grew || get(shot+24)==saved_len));
            REQUIRE(get(at+8)+get(at+12)+(why==UHDR_DONE)==1);     /* one message at most */
            if (t->why && (why!=t->why || (t->value && get(shot+12)!=t->value))) {
                fprintf(stderr,"%s: reason %u value %x, wanted %u value %x\n",name,why,get(shot+12),t->why,t->value); exit(1); }
        } else REQUIRE(n==t->raw_only && !get(at+8) && !get(at+12));    /* and no message */
        u32 tick[UHDR_TIMES], last=0, row=at+272+4*UHDR_TIMES*((n-1)&7);
        for (u32 k=0;k<UHDR_TIMES;++k) { tick[k]=get(row+4*k); if (tick[k]) { REQUIRE(tick[k]>=last); last=tick[k]; } }
        if (grew) for (u32 k=t->fill ? UHDR_T_SAVE : 0;k<UHDR_TIMES;++k) REQUIRE(tick[k]);       /* a time for every step */
        if (t->menu==3 && !t->conv) REQUIRE(get(shot+28)>=last);
        for (u32 k=4;k<272+32*UHDR_TIMES;k+=4) put(at+k,0);
    }
    REQUIRE(!work_dirty && (!(grew || t->wrote==2) || work_freed));  /* our work memory went back without changed lines */
    if (t->crop_jpeg) mem[t->crop_jpeg]^=1;
    if (grew) REQUIRE(!memcmp(mem,saved,saved_len) && saved[saved_len-2]==0xff && saved[saved_len-1]==0xd9);
    else REQUIRE(!memcmp(mem,jpeg,jpeg_len));                      /* memory, size and file always agree */
    static u8 *last; static u32 last_len;
    if (t->same) REQUIRE(last && saved_len==last_len && !memcmp(saved,last,last_len));      /* every value of the gain map */
    free(last); last=malloc(saved_len); REQUIRE(last); memcpy(last,saved,saved_len); last_len=saved_len;
    if (t->again) {                                                /* stock saves the same job once more */
        u8 *first=malloc(saved_len); REQUIRE(first); memcpy(first,saved,saved_len); u32 n=saved_len;
        submits=events=waits=0; wrote_lo=tail_lo=~0u; wrote_hi=tail_hi=0; card_error=0;
        put(status&~3u,0xffffffff);
        set(UC_ARM_REG_SP,STACK); set(UC_ARM_REG_R11,fp); set(UC_ARM_REG_R4,CTX); set(UC_ARM_REG_R5,part); set(UC_ARM_REG_R0,JOB);
        check(uc_emu_start(cpu,0x22fa6e8,0x22fa6f8,0,0));
        REQUIRE(submits==want && saved_len==n && !memcmp(first,saved,n) && !wrote_hi && !tail_hi && get(PART+0x41b8)==n);
        free(first); wrote_hi=1; wrote_lo=0; tail_hi=n;            /* for the check of the first save below */
    }
    if (!grew) { if (!t->crop_jpeg) REQUIRE(!memcmp(saved,jpeg,listed)); REQUIRE(wrote_hi==0); }
    if (t->gain_wh) { u32 g=sof(saved+jpeg_len,0,0);
        if (g!=t->gain_wh) { fprintf(stderr,"%s gain %ux%u\n",name,g>>16,g&65535); exit(1); } }
    if (t->size_wh) sof(jpeg,real_wh,jpeg);
    printf("  %-34s %s produce %.1fM save %.1fM instructions, stack %u/%u, result %u status %u, reason %u%s\n",name,
           grew ? "ULTRA HDR" : "ordinary ",produce/1e6,save/1e6,deep,STACK-min_stack,result,get8(status),why,live ? "" : " (no codes)");
    if (hdr_out && grew) { FILE *f=fopen(out,"wb"); REQUIRE(f && fwrite(saved,1,saved_len,f)==saved_len && !fclose(f)); }
    if (grew && !t->low) REQUIRE(tail_hi==saved_len && wrote_hi>wrote_lo);
    call(0x22926e0,JOB+0x2c,0,0,0,0,0,0,0);
    REQUIRE(!find(KIND,0x22-part) && !find(KIND,SUB));
    for (u32 i=9;t->low && i<11;++i) { put(CTX+0x400,i); call(0x22926e0,CTX+0x400,0,0,0,0,0,0,0); }
    if (!t->at && t->mid!=1 && get(0x39a6d3c)) { fprintf(stderr,"%s: %u blocks were not given back\n",name,get(0x39a6d3c)); exit(1); }
}

int main(int argc, char **argv) {
    /* ram tramp dispatch slot_a slot_b menu_addr fields raw jpg out_a out_b quick log_a log_b */
    REQUIRE(argc==15); log_at[0]=(u32)strtoul(argv[13],0,0); log_at[1]=(u32)strtoul(argv[14],0,0); setbuf(stdout,NULL);
    phys=mmap(0,0x240000000ull,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON|MAP_NORESERVE,-1,0);
    dirty=calloc(1,0x240000000ull>>9); REQUIRE(phys!=MAP_FAILED && dirty);
    u32 n; image=slurp(argv[1],&n); REQUIRE(n==RAM_SIZE); memcpy(phys,image,n);
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    set(UC_ARM_REG_C1_C0_2,0xf00000); set(UC_ARM_REG_FPEXC,0);    /* any VFP use traps */
    check(uc_mem_map_ptr(cpu,0,0x86000000,UC_PROT_ALL,phys));
    load(argv[2],0x898000); load(argv[3],0x899000); load(argv[4],0xe80000); load(argv[5],0xf80000);
    for (int i=0;i<2;++i) {
        char path[4096]; u32 at=room_image(argv[4+i],0xe80000u+0x100000u*(u32)i,path,sizeof path);
        if (at) load(path,at);
    }
    menu_addr=(u32)strtoul(argv[6],0,0);
    u32 fb; fields=(Field *)(void *)slurp(argv[7],&fb); field_count=fb/sizeof(Field);
    raw=slurp(argv[8],&raw_len); REQUIRE(raw_len==ROWS*PITCH);
    jpeg=slurp(argv[9],&jpeg_len);
    put(0x230471c,HOOK_RAW); put(0x22fa6f4,HOOK_SAVE);
    for (u32 i=0;i<2;++i) { put(0x19d6f9c+4*i,i); put(0x19d7270+4*i,DRIVER+0x100*i);
                            put(DRIVER+0x100*i+0xd0,FIRST+4*i); put(DRIVER+0x100*i+0xd4,FIRST+4*i); }
    static const u32 stubs[]={0x2293644,0x2312f18,0x2313520,0x229263c,0x12b6834,0x12b6884,0x12b7148,0x23221c8,0x2310e70,0x2311644,0x12e40f4,
        0x12b931c,0x59224,0x12b6094,0x12b65ac,0x12b6534,0x12b4594,0x12b1c9c,0x2295254,0x2312128,0x12b6624,0x129d2d8,
        0x2311548,FIRST,FIRST+4,COMPLETE};
    static uc_hook hooks[64]; u32 k=0;
    for (;k<sizeof stubs/sizeof *stubs;++k) check(uc_hook_add(cpu,&hooks[k],UC_HOOK_CODE,(void *)stub,NULL,stubs[k],stubs[k]));
    check(uc_hook_add(cpu,&hooks[k++],UC_HOOK_BLOCK,(void *)block,NULL,1,0));
    check(uc_hook_add(cpu,&hooks[k++],UC_HOOK_MEM_WRITE,(void *)write_hook,NULL,0x86000000,0xffffffff));
    check(uc_hook_add(cpu,&hooks[k++],UC_HOOK_MEM_WRITE,(void *)work_hook,NULL,0x86000000,0xffffffff));
    check(uc_hook_add(cpu,&hooks[k++],UC_HOOK_MEM_WRITE,(void *)work_hook,NULL,0x1a69c000,0x7effffff));
    check(uc_hook_add(cpu,&hooks[k++],UC_HOOK_MEM_WRITE,(void *)ours_hook,NULL,0x86000000,0xffffffff));
    check(uc_hook_add(cpu,&hooks[k++],UC_HOOK_MEM_WRITE,(void *)ours_hook,NULL,0x1a69c000,0x7effffff));
    check(uc_hook_add(cpu,&hooks[k++],UC_HOOK_MEM_WRITE,(void *)stack_hook,NULL,STACK-0x4000,STACK));
    static const Case cases[]={
        {.name="menu ULTRA HDR",.expect=1,.menu=3},
        {.name="HDR off after a RAW-only photo",.menu=0,.raw_only=1},
        {.name="JPEG in a low block",.expect=1,.menu=3,.low=1},
        {.name="JPEG in a low block, taken away",.why=UHDR_LATE_JPEG,.menu=3,.low=2},
        {.name="JPEG in a low block, ours above",.why=UHDR_LATE_LOW,.menu=3,.low=3},
        {.name="low JPEG, no mark of a photo",.why=UHDR_LATE_MARK,.menu=3,.low=1,.at=4,.take=2},
        {.name="low JPEG freed while encoding",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=1,.take=1},
        {.name="low JPEG, mark gone while encoding",.why=UHDR_LATE_MARK,.menu=3,.low=1,.at=1,.take=2},
        {.name="our low block freed while encoding",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=1,.take=3},
        {.name="low JPEG freed at the first byte",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=2,.take=1},
        {.name="low JPEG freed before the header",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=3,.take=1},
        {.name="mark gone before the header",.why=UHDR_LATE_MARK,.menu=3,.low=1,.at=3,.take=2},
        {.name="our block freed in the gray picture",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=5,.take=3},
        {.name="our block freed halfway the encoder",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=6,.take=3},
        {.name="our block freed with the saved header",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=7,.take=3},
        {.name="our block freed at the first byte",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=2,.take=3},
        {.name="our block freed halfway behind it",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=8,.take=3},
        {.name="our block freed before the header",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=3,.take=3},
        {.name="our block freed with the header",.expect=1,.menu=3,.low=1,.at=9,.take=3},
        {.name="JPEG freed in the gray picture",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=5,.take=1},
        {.name="JPEG freed halfway the encoder",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=6,.take=1},
        {.name="JPEG freed with the saved header",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=7,.take=1},
        {.name="JPEG freed halfway behind it",.why=UHDR_LATE_GONE,.menu=3,.low=1,.at=8,.take=1},
        {.name="JPEG freed with the header",.expect=1,.menu=3,.low=1,.at=9,.take=1},
        {.name="our block freed in the gray picture, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=5,.take=3},
        {.name="our block freed as encoding starts, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=1,.take=3},
        {.name="our block freed halfway the encoder, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=6,.take=3},
        {.name="our block freed with the saved header, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=7,.take=3},
        {.name="our block freed at the first byte, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=2,.take=3},
        {.name="our block freed halfway behind it, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=8,.take=3},
        {.name="our block freed before the header, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=3,.take=3},
        {.name="our block freed with the header, no low memory",.expect=1,.menu=3,.at=9,.take=3},
        {.name="JPEG freed in the gray picture, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=5,.take=1},
        {.name="JPEG freed as encoding starts, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=1,.take=1},
        {.name="JPEG freed halfway the encoder, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=6,.take=1},
        {.name="JPEG freed with the saved header, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=7,.take=1},
        {.name="JPEG freed at the first byte, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=2,.take=1},
        {.name="JPEG freed halfway behind it, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=8,.take=1},
        {.name="JPEG freed before the header, no low memory",.why=UHDR_LATE_GONE,.menu=3,.at=3,.take=1},
        {.name="JPEG freed with the header, no low memory",.expect=1,.menu=3,.at=9,.take=1},
        {.name="our block freed in the grid",.why=UHDR_GONE,.menu=3,.raw_at=1,.wrote=1},
        {.name="our block freed with its head",.why=UHDR_LATE_BLOCK,.menu=3,.raw_at=2},
        {.name="RAW low, our block freed in the grid",.why=UHDR_GONE,.menu=3,.group=4,.raw_at=1,.wrote=1},
        {.name="RAW low, our block freed with its head",.why=UHDR_LATE_BLOCK,.menu=3,.group=4,.raw_at=2},
        {.name="lock busy at the first line",.why=UHDR_LOCK,.menu=3,.busy=1},
        {.name="lock busy in the grid",.why=UHDR_LOCK,.menu=3,.busy=500,.wrote=1},
        {.name="lock busy at the head",.why=UHDR_LOCK,.menu=3,.busy=~0u,.wrote=1},
        {.name="lock busy at the save",.why=UHDR_LATE_LOCK,.menu=3,.late_busy=1},
        {.name="lock busy in the encoder",.why=UHDR_LATE_LOCK,.menu=3,.late_busy=-60u,.wrote=2},
        {.name="lock busy before the header",.why=UHDR_LATE_LOCK,.menu=3,.late_busy=~0u,.wrote=2},
        {.name="lock late five times in the grid",.expect=1,.menu=3,.waits=5},
        {.name="lock late every time in the grid",.why=UHDR_LOCK,.menu=3,.waits=~0u,.wrote=1},
        {.name="lock late five times at the save",.expect=1,.menu=3,.late_waits=5},
        {.name="lock late every time at the save",.why=UHDR_LATE_LOCK,.menu=3,.late_waits=~0u},
        {.name="conversion after a RAW-only photo",.menu=3,.conv=1},
        {.name="ten photos later",.expect=1,.menu=3,.fill=10},
        {.name="codes of another job",.why=UHDR_LATE_HEAD,.menu=3,.stale=1},
        {.name="JPEG buffer too small",.menu=3,.late_off=0x8e1,.late_size=1,.late_val=0},
        {.name="both cards",.expect=1,.menu=3,.late_off=0x4195,.late_size=1,.late_val=2},
        {.name="same shot rendered twice",.expect=1,.menu=3,.twice=1},
        {.name="card error, one attempt",.expect=1,.menu=3,.error=3},
        {.name="card error, stock saves again",.expect=1,.menu=3,.error=3,.again=1},
        {.name="leaving shooting while storing",.expect=1,.menu=3,.leave=1},
        {.name="JPEG also listed for a computer",.why=UHDR_COMPUTER,.value=1,.menu=3,.off=0x958,.size=1,.val=1,.late_off=0x958,.late_size=1,.late_val=0},
        {.name="RAW in memory group 0, menu STOCK",.menu=0,.group=4},
        {.name="RAW in memory group 0",.expect=1,.menu=3,.group=4},
        {.name="group 0 after Playback",.expect=1,.menu=3,.group=4,.away=2},
        {.name="group 0, Playback has the memory",.why=UHDR_GONE,.menu=3,.group=4,.away=1},
        {.name="group 0, freed halfway",.why=UHDR_GONE,.menu=3,.group=4,.mid=1,.wrote=1},
        {.name="group 0, mark gone halfway",.why=UHDR_MARK,.menu=3,.group=4,.mid=5,.wrote=1},
        {.name="group 0, mode change halfway",.why=UHDR_GONE,.menu=3,.group=4,.mid=2,.wrote=1},
        {.name="group 0, Playback halfway",.why=UHDR_GONE,.menu=3,.group=4,.mid=3,.wrote=1},
        {.name="group 0, Playback in and out",.why=UHDR_GONE,.menu=3,.group=4,.mid=4,.wrote=1},
        {.name="RAW in memory group 2",.expect=1,.menu=3,.group=2},
        {.name="RAW in memory group 3",.expect=1,.menu=3,.group=3},
        {.name="size L 4:3",.expect=1,.menu=3,.size_wh=(11648u<<16|8736),.gain_wh=(1456u<<16|1092)},
        {.name="size L 16:9",.expect=1,.menu=3,.size_wh=(11648u<<16|6552),.gain_wh=(1456u<<16|819)},
        {.name="size L 1:1",.expect=1,.menu=3,.size_wh=(8736u<<16|8736),.gain_wh=(1092u<<16|1092)},
        {.name="size L 65:24",.expect=1,.menu=3,.size_wh=(11648u<<16|4304),.gain_wh=(1456u<<16|538)},
        {.name="size L 5:4",.expect=1,.menu=3,.size_wh=(10928u<<16|8736),.gain_wh=(1366u<<16|1092)},
        {.name="size L 7:6",.expect=1,.menu=3,.size_wh=(10192u<<16|8736),.gain_wh=(1274u<<16|1092)},
        {.name="size M 4:3",.expect=1,.menu=3,.size_wh=(8256u<<16|6192),.gain_wh=(1456u<<16|1092)},
        {.name="size M 3:2",.expect=1,.menu=3,.size_wh=(8256u<<16|5504),.gain_wh=(1456u<<16|971)},
        {.name="size S 4:3",.expect=1,.menu=3,.size_wh=(4000u<<16|3000),.gain_wh=(1456u<<16|1092)},
        {.name="size S 1:1",.expect=1,.menu=3,.size_wh=(2992u<<16|2992),.gain_wh=(1092u<<16|1092)},
        {.name="35 mm crop",.why=UHDR_LATE_FORMAT,.menu=3,.size_wh=(9552u<<16|6368)},
        {.name="unknown size",.why=UHDR_LATE_FORMAT,.menu=3,.size_wh=(1920u<<16|1080)},
        {.name="job holds the row address",.expect=1,.menu=3,.shifted=1},
        {.name="DR400 photo",.expect=1,.menu=3,.off=0xe1c,.size=1,.val=3},
        {.name="DR800 photo",.expect=1,.menu=3,.off=0xe1c,.size=1,.val=4},
        {.name="adapter distortion",.why=UHDR_ADAPTER,.menu=3,.adapter=1},
        {.name="adapter falloff only",.expect=1,.menu=3,.adapter=2},
        {.name="other row offset",.why=UHDR_ROW,.menu=3,.off=0x48,.size=4,.val=0x1000},
        {.name="menu STOCK",.menu=0}, {.name="menu Q98",.menu=1}, {.name="menu Q99",.menu=2},
        {.name="no free block",.why=UHDR_NO_BLOCK,.menu=3,.fail_alloc=1},
        {.name="no map window at RAW",.why=UHDR_NO_WINDOW,.menu=3,.map_at_raw=1},
        {.name="no codes window at save",.why=UHDR_LATE_WINDOW,.menu=3,.map_at_save=1},
        {.name="no JPEG window at save",.why=UHDR_LATE_JPEG_WINDOW,.menu=3,.map_at_save=2},
        {.name="no highlight above white",.why=UHDR_DARK,.menu=3,.blank=1,.wrote=1},
        {.name="pixel shift / special drive",.why=UHDR_DRIVE,.value=0x1d,.menu=3,.off=0x8cc,.size=1,.val=0x1d},
        {.name="special geometry",.why=UHDR_GEOMETRY,.value=4,.menu=3,.off=0x8d8,.size=1,.val=4},
        {.name="other RAW pitch",.why=UHDR_SHAPE,.value=23552,.menu=3,.off=0x54,.size=4,.val=23552},
        {.name="other RAW height",.why=UHDR_SHAPE,.value=8748,.menu=3,.off=0x5c,.size=4,.val=8748},
        {.name="other sensor",.why=UHDR_SENSOR,.value=2,.menu=3,.off=0xe8c,.size=4,.val=2},
        {.name="unknown sample depth",.why=UHDR_DEPTH,.value=7,.menu=3,.off=0xe90,.size=1,.val=7},
        /* Stock keeps a 14-bit photo on the 16-bit scale in memory and moves it down only for the file (0x022983D0). */
        {.name="16-bit photo in steps of four",.expect=1,.menu=3,.coarse=1},
        {.name="the same photo in 14 bits",.expect=1,.menu=3,.coarse=1,.same=1,.off=0xe90,.size=1,.val=0x15},
        {.name="12-bit photo",.why=UHDR_DEPTH,.value=0x29,.menu=3,.off=0xe90,.size=1,.val=0x29},
        {.name="black level that cannot be right",.why=UHDR_BLACK,.value=1024,.menu=3,.off=0xed0,.size=4,.val=1024<<9},
        {.name="broken lens table",.why=UHDR_LENS,.menu=3,.off=0x3830,.size=4,.val=0},
        {.name="JPEG length one short",.why=UHDR_LATE_HEADER,.menu=3,.late_off=0x41b8,.late_size=4,.late_val=0},
        {.name="JPEG SOI damaged",.why=UHDR_LATE_HEADER,.menu=3,.crop_jpeg=1},
        {.name="no blank room in the XMP packet",.why=UHDR_LATE_XMP,.menu=3,.crop_jpeg=~0u,.wrote=2},
        {.name="XMP packet damaged",.why=UHDR_LATE_HEADER,.menu=3,.crop_jpeg=65478},
    };
    u32 quick=(u32)atoi(argv[12]), count=sizeof cases/sizeof *cases, brief=0;
    while (brief<count && !cases[brief].raw_only) ++brief;
    for (u32 slot=0;slot<2;++slot) {
        put(0x898ff8,0x899000+0x400*slot);
        slot_now=slot; printf("Slot %c\n",'A'+(char)slot);
        put(0x34e1768,2); call(0x898000+8*TRAMP_RAW,0,0,0,0,0,0,0,0);   /* first menu read sets defaults */
        if (!fresh) { fresh=malloc(RAM_SIZE-DATA); REQUIRE(fresh); }
        memcpy(fresh,phys+DATA,RAM_SIZE-DATA);
        for (u32 pass=0;pass<2;++pass) for (u32 i=0;i<(quick==1 ? brief+1 : count);++i) {
            part=!pass;                             /* CLARITY 0 first */
            if (!i) printf(" JPEG %s\n",part ? "straight from the RAW (CLARITY 0)" : "after CLARITY");
            Case t=cases[i];
            if (quick==2 && i && !t.low && t.group!=4 && !t.at && !t.raw_at && !t.busy && !t.late_busy && !t.waits && !t.late_waits) continue;     /* what lies in low memory or goes away */
            if (t.late_off==0x41b8) t.late_val=jpeg_len-1;
            if (t.crop_jpeg==~0u) {                 /* refused only after the work memory was written */
                static const char end[]="<?xpacket end="; u32 o=0;
                while (o+sizeof end<jpeg_len && memcmp(jpeg+o,end,sizeof end-1)) ++o;
                REQUIRE(o>64 && o+sizeof end<jpeg_len); t.crop_jpeg=o-32;
            }
            scenario(&t,!i && part,argv[10+slot]);
        }
    }
    printf("longest with the lock: %llu instructions\n",(unsigned long long)longest);
    puts("PASS ultra hdr live replay, slots A and B");
    return 0;
}

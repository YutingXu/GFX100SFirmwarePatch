/* SPDX-License-Identifier: GPL-2.0-only */
/* Live Ultra HDR JPEG for GFX100S 2.13. Included by pro_hdr_heif_neon.c.
 *
 * Step 1 runs where stock releases the RAW mapping after rendering a shot.
 * It reduces the green samples of that frame to 1/8 size gain codes, placed
 * with the lens table stock put in the same job. The codes live in a block
 * taken from the stock still pool under the shot's own tag, so they follow
 * the job through a burst and stock frees them with the job.
 *
 * Step 2 runs where stock saves the JPEG of the same tag. It adds the gain
 * JPEG behind the image, inside the allocation stock made for it, and swaps
 * blank XMP padding for the metadata. Image data stays where it was.
 * Every check comes before the first changed byte. A failed check leaves the
 * ordinary JPEG, and the stock writer is called exactly once either way.
 * That call is the last thing step 2 does. The new header and the longer size
 * stay in the job: the camera can leave shooting during the card write, and a
 * later write could then land in Playback's memory. Stock frees this JPEG once
 * the save is reported. Until then it only looks for the end marker at the
 * job's size, which the longer file has too. */

#ifndef UHDR_LIVE_HOST
#define UHDR_FN(ret, addr, ...) ((ret (*)(__VA_ARGS__))(uptr)(addr))
#include "pro_memory.h"
#define uhdr_map      UHDR_FN(u32, 0x02312F18u, u32, u64, u32, u32, u32 *, u32 *)
#define uhdr_unmap    UHDR_FN(u32, 0x02313520u, u32, u32 *)
#define uhdr_block    UHDR_FN(const u8 *, 0x02291B7Cu, const u8 *, u32, u32)
#define uhdr_jpeg_cap UHDR_FN(u32, 0x012DCA44u, u32, u32, u32)
#define uhdr_stored   UHDR_FN(u32, 0x0129D578u, u32)
#define uhdr_clean    UHDR_FN(void, 0x00059224u, const void *, u32)
#define uhdr_lock     UHDR_FN(i32, 0x012B6834u, u32, i32)      /* 0: ours. The limit is in ms */
#define uhdr_unlock   UHDR_FN(i32, 0x012B6884u, u32)
#endif

enum {
    LIVE_MIB16=0x1000000, LIVE_KIND=0x2b, LIVE_SUB=0x5f, LIVE_JPEG_SUB=0x22, LIVE_PART=0x270, LIVE_OWNER=0x13,
    LIVE_MAGIC=0x31524448, LIVE_PITCH=23616, LIVE_ROWS=8749, LIVE_W=1456, LIVE_H=1092,
    LIVE_GRID=0x1000, LIVE_GRAY=0x200000, LIVE_GAIN=0x400000, LIVE_GAIN_CAP=0x200000,
    LIVE_SAVED=0x700000, LIVE_USED=LIVE_SAVED+0x20000, LIVE_WHITE=12288,
    LIVE_LOCK=0x79, LIVE_WAIT=20, LIVE_WAITS=100     /* in 10 ms: for one piece, and for all pieces of one step */
};

typedef struct { u32 magic, job, raw_pa, lit; u8 tag[4]; } LiveHead;

/* The last eight photos. The two steps of a photo run one after the other, in two tasks of stock's. */
volatile ProUhdrLog g_pro_uhdr_log={.magic=0x474f4c55};

static u32 live_now(void) { return *(volatile const u32 *)(uptr)0x0005C104u; }
static void live_time(volatile ProUhdrShot *s, u32 step) { g_pro_uhdr_log.time[s-g_pro_uhdr_log.shot][step]=live_now(); }

static volatile ProUhdrShot *live_shot(u32 tag) {
    u32 n=g_pro_uhdr_log.photos;
    for (u32 i=0;i<8 && i<n;++i) if (g_pro_uhdr_log.shot[(n-1u-i)&7u].tag==tag) return &g_pro_uhdr_log.shot[(n-1u-i)&7u];
    return 0;
}

static volatile ProUhdrShot *live_new(u32 tag) {
    const u32 n=__atomic_fetch_add(&g_pro_uhdr_log.photos,1u,__ATOMIC_ACQ_REL)&7u;
    volatile ProUhdrShot *s=&g_pro_uhdr_log.shot[n];
    for (u32 i=0;i<UHDR_TIMES;++i) g_pro_uhdr_log.time[n][i]=0;
    s->made=s->saved=s->value=s->lit=s->group=s->bytes=0;
    s->tag=tag;
    return s;
}

/* The end of one photo, with or without its map. The message on the screen follows the two counts. */
static void live_end(volatile ProUhdrShot *s, u32 why) {
    s->stop=live_now();
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (why==UHDR_DARK || why==UHDR_LATE_DARK) ++g_pro_uhdr_log.dark;
    else if (why!=UHDR_DONE) ++g_pro_uhdr_log.skipped;
}

/* The memory of a photo is ours only while its rows stand in stock's table. Stock removes a row under lock 0x79, and before
 * anyone else can get the place. So every write of ours into a photo's memory is a piece of its own: take the lock, look,
 * write at most 32 KB or one line, write it out of the cache, give the lock back. Nothing waits in between. No stock function
 * that takes this lock waits for anything while it has it, so whatever else our task may hold cannot block it.
 * One change comes without the lock: a memory mode change empties the whole table (0x02293CF8). It writes 0x0399B348 first,
 * and pro_mem_row_there looks at that under the lock. Only a mode change in the middle of one piece is not seen.
 * Each of the two steps of a photo waits at most 1 s for the lock in all, or its many pieces could add up to minutes.
 * What lies below 0x86000000 also needs stock's mark of a photo in work, which keeps Playback's full layout away. */
struct LiveHold { u32 n, low, why, waited; ProMemRow r[2]; };
static u32 live_gone(LiveHold *l) {
    if (l->low && !(*(volatile const u32 *)(uptr)0x01CBF4D8u&0x2008u)) return UHDR_MARK;
    for (u32 i=0;i<l->n;++i) if (!pro_mem_row_there(&l->r[i])) return UHDR_GONE;
    return 0;
}
static u32 live_take(LiveHold *l) {
    const u32 from=live_now(), left=l->waited<LIVE_WAITS ? LIVE_WAITS-l->waited : 0;
    if (!left || uhdr_lock(LIVE_LOCK,(i32)(left<LIVE_WAIT ? left : LIVE_WAIT)*10)) return l->why=UHDR_LOCK;
    l->waited+=live_now()-from;
    l->why=live_gone(l);
    if (l->why) uhdr_unlock(LIVE_LOCK);
    return l->why;
}
static void live_put(const u8 *p, u32 n) {
    if (n) uhdr_clean(p,n);
    uhdr_unlock(LIVE_LOCK);
}
/* Rows only move down, so a search from the top misses none. */
static void live_row(LiveHold *l, const u8 *tag, u32 cls, u32 sub, u64 pa) {
    ProMemRow r={511,(hdr_rd32(tag)&0xffffu)|cls<<16|sub<<24,0,(u32)pa,(u32)(pa>>32)};
    for (u32 n=512;n--;) {
        volatile const u32 *row=(volatile const u32 *)(uptr)(0x0399FBD0u+n*56u);
        if (row[0]==r.id && row[4]==r.pa && row[5]==r.pa_hi) { r.group=row[2]&255u; r.at=n; break; }
    }
    if (pa<0x86000000u) l->low=1;
    l->r[l->n++]=r;
}

/* Ordinary full-frame stills only. Returns 0, or why not. DR400 and DR800 use the same rule as DR100: only what is
 * in the last stop of the RAW is brightened, and that is close to white in the JPEG with either curve. */
static u32 live_job(const u8 *job, u32 *value) {
    static const struct { u16 at; u8 why; } zero[]={{0x8d8,UHDR_GEOMETRY},{0x935,UHDR_FLAG_935},{0x4171,UHDR_FLAG_4171},
        {0x4197,UHDR_FLAG_4197},{0x4198,UHDR_FLAG_4198}};
    /* A mount adapter's distortion moves the picture, and its shape is not in the job's lens table. */
    *value=job[0x5d69];
    if (job[0x944]==1 && job[0x5d68] && job[0x5d69]) return UHDR_ADAPTER;
    /* 1 for a photo that goes to a computer. Stock tells it the size before the card write (0x02325728). */
    *value=1;
    if (job[0x958]==1) return UHDR_COMPUTER;
    *value=hdr_rd32(job+0xe8c);
    if (*value!=1) return UHDR_SENSOR;
    for (u32 i=0;i<sizeof zero/sizeof *zero;++i) if ((*value=job[zero[i].at])!=0) return zero[i].why;
    *value=hdr_rd32(job+0xe64);
    if (*value&(1u<<10)) return UHDR_FLAG_E64;
    *value=job[0x8cc];
    return *value==0x19 || *value==0x1a || *value==0x1d || *value==0x1f || *value==0x20 ? UHDR_DRIVE : 0;
}

/* 85 codes per stop. Within half a code of log2 without floating point. */
static u32 live_code(u32 net, u32 white8) {
    u32 q=net*4096u/white8;               /* net < 8*65536 */
    if (q<=4096u) return 0;
    u32 e=31u-(u32)__builtin_clz(q), f=(q<<(15u-e))-32768u;   /* Q15 fraction */
    u32 log=((e-12u)<<15)+f+((f*(32768u-f)>>15)*11240u>>15);
    u32 code=(log*85u+16384u)>>15;
    return code>255u ? 255u : code;
}

/* Stock distortion factor in 16.16. Knots are uniform in squared radius. */
static i32 live_lens(const u8 *job, u32 r2) {
    u32 t=(u32)((u64)(r2>>4)*31119u>>16), i=t>>16;
    if (i>29u) return (i32)hdr_rd32(job+0x3814+30*4);
    i32 a=(i32)hdr_rd32(job+0x3814+i*4), b=(i32)hdr_rd32(job+0x3818+i*4);
    return a+(((b-a)*(i32)((t&65535u)>>2))>>14);
}

typedef struct { u32 black, floor, white8, lit; } LiveLevel;

/* Eight neighbouring cells. Two of the eight rows, every green in them. */
__attribute__((noinline))
static void live_cells(const u8 *row, i32 sx, i32 dx, u8 *out, LiveLevel *v) {
    const u16 *line=(const u16 *)(const void *)(row+5828*2);
    for (u8 *end=out+8;out!=end;++out,sx+=dx) {
        const u16 *a=line+((sx>>16)&~1), *b=a+3*LIVE_PITCH/2;
        u32 sum=(u32)a[0]+a[2]+a[4]+a[6]+b[1]+b[3]+b[5]+b[7], code=0;
        if (sum>v->floor) {
            code=live_code(sum-v->black,v->white8);
            v->lit+=code!=0;
        }
        *out=(u8)code;
    }
}

static i32 live_edge(i32 v) {
    return v<-(5828<<16) ? -(5828<<16) : v>(5828<<16) ? 5828<<16 : v;
}

/* The black level stock took from this frame, chosen as at 0x02321EB0. Both the RAW and these
 * words are on the 16-bit scale at every depth. Stock moves them down by two bits only for a
 * 14-bit file (0x022983D0, 0x02321EFC). Returns the sum of the four, or 0 for an odd one. */
static u32 live_black(const u8 *job, u32 *value) {
    u32 sum=0;
    for (u32 i=0;i<4;++i) {
        i32 w=(i32)hdr_rd32(job+0xed0+i*4);
        u32 v=job[0xd45] ? ((u32)(w>0 ? w : 0)+256u)>>9 : uhdr_stored(0x1fc35u+i*2u);
        if (v<3900u || v>4400u) { *value=i<<16|v; return 0; }
        sum+=v;
    }
    return sum;
}

/* A line is one piece. hold: the block of out, and a RAW in memory group 0. */
static u32 live_grid(const u8 *job, const u8 *raw, u8 *out, LiveHold *hold, u32 *why, u32 *value) {
    LiveLevel v;
    *why=UHDR_BLACK;
    v.black=live_black(job,value)*2u;     /* eight samples */
    if (!v.black) return 0;
    v.white8=8u*LIVE_WHITE;
    v.floor=v.black+v.white8;
    v.lit=0;
    for (u32 i=0;i<31;++i) {
        i32 d=(i32)hdr_rd32(job+0x3814+i*4)-65536;
        if (d<-9830 || d>9830) { *why=UHDR_LENS; *value=(u32)d+65536u; return 0; }
    }
    /* Stock scales the corrected image so 0.6 of the half diagonal stays. */
    i32 mid=live_lens(job,19079424u);
    for (i32 gy=0;gy<LIVE_H;++gy) {
        if ((*why=live_take(hold))!=0) return 0;
        i32 y=8*gy+4-4368, x=4-5824, sx=0, sy=0;
        for (i32 node=0;node<=LIVE_W;node+=8,x+=64) {
            i32 m=65536+(live_lens(job,(u32)(x*x+y*y))-mid)*65536/mid;
            i32 nx=live_edge(x*m), ny=y*m;
            if (node) {
                i32 cy=(((sy>>1)+(ny>>1))>>16)+4368+6-4;
                cy=cy<0 ? 0 : cy>8740 ? 8740 : cy&~1;
                live_cells(raw+(u32)(cy+2)*LIVE_PITCH,sx,(nx-sx)>>3,out,&v);
                out+=8;
            }
            sx=nx; sy=ny;
        }
        live_put(out-LIVE_W,LIVE_W);
    }
    *why=v.lit ? UHDR_MADE : UHDR_DARK;
    return v.lit;
}

/* The job holds the address of the mapped window, while its physical address is already that of the
 * first picture row, 71 rows further in (measured, docs/GND_MAPPING.md). Accept either form. */
static const u8 *live_first_row(const u8 *job, const u8 *raw) {
    u32 va=(u32)(uptr)raw&0xffffffu, pa=hdr_rd32(job+0x40), base=hdr_rd32(job+0x48);
    if (!raw || pa-base!=71u*LIVE_PITCH) return 0;
    if (va==(base&0xffffffu)) return raw+(pa-base);
    return va==(pa&0xffffffu) ? raw : 0;
}

/* Returns UHDR_MADE, or why there are no codes. */
static u32 live_produce(const u8 *job, const u8 *raw, u32 *value, u32 *lits) {
    const u8 *tag=job+0x2c;
    const u32 why_job=live_job(job,value);
    if (why_job) return why_job;
    *value=(u32)(uptr)raw;
    raw=live_first_row(job,raw);
    u32 depth=job[0xe90], lit=0, why=UHDR_LOW;
    ProMemBlock b;
    ProMemWindow w;
    /* job+0x38: the RAW's memory group, 0 to 3. Stock takes the next one for each photo. */
    u32 group=hdr_rd32(job+0x38);
    if (!raw || ((uptr)raw&1u)) return UHDR_ROW;
    *value=group;
    if (group>3u) return UHDR_GROUP;
    static const struct { u16 at; u16 low; u16 high; } shape[]={{0x54,LIVE_PITCH,0},{0x58,11664*2,0},{0x5c,LIVE_ROWS,0},{0x60,1,0x5000}};
    for (u32 i=0;i<4;++i) {
        *value=hdr_rd32(job+shape[i].at);
        if (*value!=((u32)shape[i].high<<16|shape[i].low)) return UHDR_SHAPE;
    }
    *value=depth;
    if (depth!=1 && depth!=0x15) return UHDR_DEPTH;
    /* A second render of one shot replaces the first. */
    *value=*(volatile const u32 *)(uptr)0x039A6D3Cu;           /* rows in stock's table */
    if (!pro_mem_shot_take(PRO_MEM_UHDR,tag,LIVE_SUB,&b)) return UHDR_NO_BLOCK;
    *value=(u32)b.pa;
    /* A low RAW has no window of stock's. pro_mem_shot_take then asks for a low block. Without one the photo stays ordinary. */
    if (hdr_rd32(job+0x4c) || hdr_rd32(job+0x48)>=0x86000000u || b.pa<0x86000000u) {
      why=UHDR_NO_WINDOW;
      if (pro_mem_open(PRO_MEM_UHDR,&b,LIVE_USED,LIVE_OWNER,&w)) {
        u8 *p=(u8 *)(uptr)w.va;
        /* A low RAW that stock took away in the meantime gives no highlights. */
        LiveHold hold={0};
        live_row(&hold,tag,LIVE_KIND,LIVE_SUB,b.pa);
        if (!group) live_row(&hold,tag,0x1b,1,hdr_rd32(job+0x48));
        lit=live_grid(job,raw,p+LIVE_GRID,&hold,&why,value);
        if (why==UHDR_MADE || why==UHDR_DARK) {
            LiveHead h={LIVE_MAGIC,(u32)(uptr)job,hdr_rd32(job+0x40),lit,{0}};
            hdr_copy(h.tag,tag,4);
            const u32 gone=live_take(&hold);
            if (gone) { lit=0; why=gone; }
            else {
                if (lit) hdr_copy(p,(const u8 *)&h,sizeof(h));
                live_put(p,lit ? sizeof(h) : 0);
            }
        }
        pro_mem_close(PRO_MEM_UHDR,&b,LIVE_USED,&w);
      }
    }
    if (!lit) pro_mem_shot_give(PRO_MEM_UHDR,tag,LIVE_SUB);
    *lits=lit;
    return why;
}

/* 0x0230471C. r1 is &job->raw.va, or 4 when stock no longer owns the RAW. */
u32 gfx_pro_tramp_uhdr_raw_release(u32 handle, u32 *slot) {
    const u32 on=uhdr_menu_enabled();
    if ((uptr)slot>0x10000u && !((uptr)slot&3u)) {
      const u8 *job=(const u8 *)slot-0x3c;
      u32 tag=hdr_rd32(job+0x2c), value=0, lit=0, n;
      volatile ProUhdrShot *s=live_shot(tag);           /* a second render of one shot replaces the first */
      if (!on) {
        /* Single photos all have the same tag. One without a JPEG (RAW only) must not speak for this one. */
        if (s && !s->saved) s->tag=~0u;
      } else {
        if (!s || s->saved) s=live_new(tag);
        s->group=hdr_rd32(job+0x38);
        s->bytes=0;
        live_time(s,UHDR_T_RAW);
        n=live_produce(job,(const u8 *)(uptr)*slot,&value,&lit);
        live_time(s,UHDR_T_MADE);
        s->value=value; s->lit=lit; s->made=n;
      }
    }
    return uhdr_unmap(handle,slot);
}

/* Full field of view only: L, M and S of the seven still aspect ratios.
 * The 35 mm crop (9552x6368) and unknown sizes stay ordinary. */
static int live_size(u32 w, u32 h) {
    return (w==11648 && h<=8736) || (w==8256 && h<=6192) || (w==4000 && h<=3000) ||
           (h==8736 && w<11648) || (h==6192 && w<8256) || (h==3000 && w<4000) ||
           (w==2992 && h==2992);
}

static u32 live_sof(const u8 *j) {        /* header already validated */
    for (u32 o=2;;) {
        if (j[o+1]==0xff) { ++o; continue; }
        if (j[o+1]>=0xc0 && j[o+1]<=0xc2)
            return ((u32)j[o+7]<<24)|((u32)j[o+8]<<16)|((u32)j[o+5]<<8)|j[o+6];
        o+=2u+(((u32)j[o+2]<<8)|j[o+3]);
    }
}

static u32 live_late(u32 gone) { return gone==UHDR_MARK ? UHDR_LATE_MARK : gone==UHDR_LOCK ? UHDR_LATE_LOCK : UHDR_LATE_GONE; }

/* Returns the new length, or 0 with the JPEG untouched and why. hold: the blocks of j and work. */
static u32 live_package(u8 *j, u32 len, u32 room, u8 *work, UhdrXmp *x, LiveHold *hold, volatile ProUhdrShot *s, u32 *why) {
    u32 gone;
    *why=UHDR_LATE_HEADER;
    if (len<65536u || j[0]!=255 || j[1]!=216 || j[len-2]!=255 || j[len-1]!=217 ||
        !uhdr_jpeg_header(j,len,0,0,0,x) || !x->end) return 0;
    u32 wh=live_sof(j), w=wh>>16, h=wh&65535u;
    *why=UHDR_LATE_FORMAT;
    if (!live_size(w,h)) return 0;
    u32 gw=LIVE_W, gh=LIVE_H;
    if (w*3u>=h*4u) gh=(LIVE_W*h+w/2)/w; else gw=(LIVE_H*w+h/2)/h;
    /* The crop is centred, so an odd remainder falls between two cells. */
    u32 ox=LIVE_W-gw, oy=LIVE_H-gh, ax=ox&1, ay=(oy&1)*LIVE_W, lit=0;
    const u8 *src=work+LIVE_GRID+(oy/2)*LIVE_W+ox/2;
    u8 *gray=work+LIVE_GRAY, *out=gray;
    for (u32 y=0;y<gh;++y,src+=LIVE_W) {
        if ((gone=live_take(hold))!=0) { *why=live_late(gone); return 0; }
        for (u32 k=0;k<gw;++k) {
            u32 v=((u32)src[k]+src[k+ax]+src[k+ay]+src[k+ay+ax]+2u)>>2;
            lit|=v;
            *out++=(u8)v;
        }
        live_put(out-gw,gw);
    }
    live_time(s,UHDR_T_GRAY);
    if ((gone=live_gone(hold))!=0) { *why=live_late(gone); return 0; }     /* an emptied map must not pass for a dark photo */
    *why=UHDR_LATE_DARK;
    if (!lit) return 0;
    *why=UHDR_LATE_ENCODE;
    const UltraHdrGainMapMeta meta={.gain_max_q16=3<<16,.gamma_q16=1<<16,
        .hdr_cap_max_q16=3<<16,.gm_w=(u16)gw,.gm_h=(u16)gh,.hdr_pixel_count=1};
    u8 *gain=work+LIVE_GAIN;
    u32 glen=uhdr_encode_gray(gray,(int)gw,(int)gh,gain,LIVE_GAIN_CAP,1,hold), dry=0x7fffffffu;
    if (!glen) { if (hold->why) *why=live_late(hold->why); return 0; }
    live_time(s,UHDR_T_JPEG);
    u32 full=emit_iso21496_app2(0,emit_gm_xmp(0,glen,dry,&meta),dry,&meta,0);
    *why=UHDR_LATE_ROOM;
    if (full>room) return 0;
    *why=UHDR_LATE_XMP;
    /* Blank packet padding pays for the description and both APP2 segments. */
    u32 grow=emit_pri_description(0,0,dry,full), app2=36+90, marker=x->marker, end=x->end;
    const u8 *t=uhdr_find(j+x->close,end-x->close,"<?xpacket end=");
    if (!t) return 0;
    u32 trail=(u32)(t-j), pad=trail;
    while (pad>x->close && (j[pad-1]==' ' || j[pad-1]=='\n' || j[pad-1]=='\r' || j[pad-1]=='\t')) --pad;
    if (trail-pad<grow+app2) return 0;

    u8 *old=work+LIVE_SAVED;
    if ((gone=live_take(hold))!=0) { *why=live_late(gone); return 0; }
    hdr_copy(old,j+marker,end-marker);
    u32 p=append_bytes(j,len,len+room,gain,2);
    p=emit_gm_xmp(j,p,len+room,&meta);
    p=emit_iso21496_app2(j,p,len+room,&meta,0);
    uhdr_clean(old,end-marker);
    live_put(j+len,p-len);
    *why=UHDR_LATE_ROOM;
    for (u32 at=2,n,was;at<glen && p<=len+room;at+=n) {
        n=glen-at<0x8000u ? glen-at : 0x8000u;
        if ((gone=live_take(hold))!=0) { *why=live_late(gone); return 0; }
        was=p;
        p=append_bytes(j,p,len+room,gain+at,n);
        live_put(j+was,p-was);
    }
    live_time(s,UHDR_T_TAIL);
    if (p!=len+full) return 0;                            /* only bytes behind the image changed */

    if ((gone=live_take(hold))!=0) { *why=live_late(gone); return 0; }
    u32 cut=end-app2, tail=end-trail, body=pad-x->close, o=x->close;
    put_be16(j+marker+2,(u16)(cut-marker-2));
    o=emit_pri_description(j,o,cut,full);
    hdr_copy(j+o,old+(x->close-marker),body);
    for (o+=body;o<cut-tail;++o) { j[o]=' '; __asm__ volatile("" ::: "memory"); }
    hdr_copy(j+o,old+(trail-marker),tail);
    o=emit_iso21496_app2(j,cut,end,&meta,1);
    emit_mpf_app2(j,o,end,len,full,len-(o+8));
    live_put(j+marker,end-marker);
    live_time(s,UHDR_T_HEAD);
    *why=UHDR_DONE;
    return p;
}

/* Returns the new length, or 0 and why. Stock keeps the finished JPEG in one of two parts of the job: 0 after CLARITY,
 * whose block is 0x22, and 1 for a photo without it, straight from the first conversion, whose block is 0x21.
 * Camera, 22 December 2026: a photo with CLARITY +5 was part 0, one with CLARITY 0 part 1. */
static u32 live_add(u8 *job, u32 part, volatile ProUhdrShot *s, u32 *why, u32 *value) {
    u8 *at=job+part*LIVE_PART;
    const u8 *tag=job+0x2c;
    ProMemBlock b, jb={0};
    ProMemWindow w={0,0}, jw={0,0};
    u32 added=0;
    /* 0x906, 0x959, 0x53F4 and 0x3FD4 are set on every real shot. They pick
     * the open mode, directory creation and a diagnostic, not JPEG bytes. */
    *why=UHDR_LATE_JOB;
    if (live_job(job,value) || (*value=job[0x8ca])!=0) return 0;
    *why=UHDR_LATE_PART;
    *value=hdr_rd32(at+UHDR_JOB_NEXT)|hdr_rd32(at+UHDR_JOB_NEXT+4)|hdr_rd32(at+UHDR_JOB_NEXT+8);
    if (*value) return 0;
    *why=UHDR_LATE_BLOCK;
    if (!pro_mem_shot_find(tag,LIVE_SUB,&b)) return 0;
    const u8 *stock=uhdr_block(tag,LIVE_KIND,LIVE_JPEG_SUB-part);
    u32 len=hdr_rd32(at+UHDR_JOB_SIZE), cap=uhdr_jpeg_cap(job[0xd46],job[0x8e1],job[0x8da]);
    UhdrXmp x={0};
    *why=UHDR_LATE_JPEG;
    *value=hdr_rd32(at+UHDR_JOB_SOURCE);
    if (!stock || hdr_rd32(stock+8)!=*value || hdr_rd32(stock+12)!=hdr_rd32(at+UHDR_JOB_SOURCE+4)) return 0;
    jb.pa=*(const u64 *)(const void *)(stock+8);
    /* A JPEG below 0x86000000 has no window of stock's. Ours must not need one either then, because stock skips its
     * mapper reset when a mode change meets an open window. Stock can also take that place away at any time. */
    const u32 low=jb.pa<0x86000000u;
    LiveHold hold={0};
    live_row(&hold,tag,LIVE_KIND,LIVE_JPEG_SUB-part,jb.pa);
    live_row(&hold,tag,LIVE_KIND,LIVE_SUB,b.pa);
    *why=UHDR_LATE_LOW;
    if (low && b.pa>=0x86000000u) return 0;
    const u32 gone=live_gone(&hold);
    if (gone) { *why=live_late(gone); return 0; }
    *why=UHDR_LATE_SIZE;
    *value=len;
    if (cap>0x5000000u || len>=cap) return 0;
    *why=UHDR_LATE_WINDOW;
    if (!pro_mem_open(PRO_MEM_UHDR,&b,LIVE_USED,LIVE_OWNER,&w)) return 0;
    u8 *work=(u8 *)(uptr)w.va;
    LiveHead h;
    hdr_copy((u8 *)&h,work,sizeof(h));
    u32 room=cap-len, span;
    if (room>LIVE_GAIN_CAP) room=LIVE_GAIN_CAP;
    span=(len+room+LIVE_MIB16-1u)&~(LIVE_MIB16-1u);
    jb.size=span;
    *why=UHDR_LATE_HEAD;
    if (h.magic==LIVE_MAGIC && h.job==(u32)(uptr)job && h.lit && hdr_rd32(h.tag)==hdr_rd32(tag)) {
        *why=UHDR_LATE_JPEG_WINDOW;
        if (pro_mem_open(PRO_MEM_UHDR,&jb,span,LIVE_OWNER,&jw)) {
            live_time(s,UHDR_T_OPEN);
            /* The stock cache loop compares signed addresses. */
            *why=UHDR_LATE_SPAN;
            if (!((jw.va^(jw.va+span))>>31)) added=live_package((u8 *)(uptr)jw.va,len,room,work,&x,&hold,s,why);
        }
    }
    if (added) hdr_wr32(at+UHDR_JOB_SIZE,added);
    pro_mem_close(PRO_MEM_UHDR,&jb,span,&jw);
    pro_mem_close(PRO_MEM_UHDR,&b,LIVE_USED,&w);
    return added;
}

static u32 live_save(u8 *job, u32 part, u8 *media, u8 *status) {
    /* A RAW conversion in Playback (0x02304BEC). It has the tag of single photos, and so has the line of one saved as RAW only. */
    if (job[0x935]) return uhdr_stock_save(job,part,media,status);
    volatile ProUhdrShot *s=live_shot(hdr_rd32(job+0x2c));
    ProMemBlock b;
    /* In a long burst the record of a waiting photo can be gone. Its codes are not. After a card error stock
     * saves the same photo once more, and then nothing is left to do. */
    if ((!s || s->saved) && pro_mem_shot_find(job+0x2c,LIVE_SUB,&b)) {
        s=live_new(hdr_rd32(job+0x2c));
        s->made=UHDR_MADE;
    }
    if (s && !s->saved) {
        u32 why=s->made, value=s->value;
        if (why==UHDR_MADE) {
            live_time(s,UHDR_T_SAVE);
            s->bytes=live_add(job,part,s,&why,&value);
            s->value=value;
            pro_mem_shot_give(PRO_MEM_UHDR,job+0x2c,LIVE_SUB);
        }
        s->saved=why;
        live_end(s,why);
    }
    return uhdr_stock_save(job,part,media,status);   /* nothing of ours is open or left to do */
}

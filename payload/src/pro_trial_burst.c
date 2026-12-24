/* SPDX-License-Identifier: GPL-2.0-only */
/* Serial producer/consumer sequence, with no I/O or physical memory access.
 * ARM links the existing ring from imx461_pro_unlock. Host trials use the
 * same source without needing the rest of that translation unit. */
#if !defined(__arm__)
#define PRO_PRECAPTURE_RING_IMPL
#endif
#include "pro_precapture.h"
#include "pro_stack_ops.h"

int pro_pre_arm(ProPreCapture *s, unsigned generation, unsigned mode,
                uint64_t base, uint64_t bytes, ProPreFrame *frames, unsigned slots) {
    if (!s || !frames || !generation ||
        (s->generation && (int32_t)(generation-s->generation) <= 0) ||
        (s->state >= PRE_ROLLING && s->state <= PRE_DRAINING) ||
        !gfx_pro_preshot_init(&s->ring,mode,base,bytes) || s->ring.capacity > slots)
        return 0;
    s->generation = generation;
    s->frames = frames;
    s->sent = s->remaining = 0;
    s->state = PRE_ROLLING;
    return 1;
}

int pro_pre_cancel(ProPreCapture *s, unsigned generation) {
    if (!s || s->generation != generation ||
        (s->state != PRE_ROLLING && s->state != PRE_POST)) return 0;
    s->state = PRE_CANCELLED;
    s->remaining = 0;
    return 1;
}

/* distance=0 for the most recent completion, never the active writer. */
static int deliver(ProPreCapture *s, unsigned index, unsigned distance, unsigned pre) {
    const ProPreFrame *f = s->frames + index;
    if (index == s->ring.write_idx || f->id != s->last_id-distance || !f->pixels) {
        s->state = PRE_DISCONTINUITY;
        return 0;
    }
    s->state = PRE_DRAINING;
    if (!s->sink(s->context,f,pre)) {
        s->state = PRE_SINK_FAILURE;
        return 0;
    }
    s->sent++;
    s->state = s->remaining ? PRE_POST : PRE_DONE;
    return 1;
}

int pro_pre_complete(ProPreCapture *s, unsigned generation, unsigned id, unsigned us) {
    if (!s || s->generation != generation ||
        (s->state != PRE_ROLLING && s->state != PRE_POST)) return 0;
    PreShotRing *r = &s->ring;
    unsigned index = r->write_idx;
    ProPreFrame *f = s->frames + index;
    if (!f->pixels || (r->count &&
        (id != s->last_id+1 || (int32_t)(us-s->last_us) <= 0))) {
        s->state = PRE_DISCONTINUITY;
        return 0;
    }
    f->id = s->last_id = id;
    f->time_us = s->last_us = us;
    uint64_t next = gfx_pro_preshot_push_irq(r);
    if (r->write_idx >= r->capacity || r->write_idx == index ||
        next != r->base_pa + (uint64_t)r->write_idx*r->frame_bytes) {
        s->state = PRE_DISCONTINUITY;
        return 0;
    }
    if (s->state == PRE_ROLLING) return 1;
    s->remaining--;
    return deliver(s,index,0,0);
}

int pro_pre_trigger(ProPreCapture *s, unsigned generation, unsigned post,
                    ProPreSink sink, void *ctx) {
    if (!s || generation != s->generation || s->state != PRE_ROLLING || !sink)
        return 0;
    PreShotRing *r = &s->ring;
    unsigned keep = r->count < r->pre_frames ? r->count : r->pre_frames;
    if (!post && !keep) return 0;
    s->sink = sink;
    s->context = ctx;
    s->remaining = post;
    unsigned i = r->write_idx + r->capacity - keep;
    while (keep) {
        if (i >= r->capacity) i -= r->capacity;
        if (!deliver(s,i++,--keep,1)) return 0;
    }
    s->state = post ? PRE_POST : PRE_DONE;
    return 1;
}

/* Private 2x2 RGGB samples. Real slot footprints determine rollover,
 * but all sample data lives in this one serialized scratch area. */
enum { SLOTS = 23 };
typedef struct {
    ProPreCapture s;
    ProPreFrame frames[SLOTS];
    uint16_t tile[SLOTS][4];
    unsigned option, first, pre, accepted_pre, accepted_post, checks;
    unsigned offset;
    const uint8_t *strip;
} BurstWork;
static BurstWork burst_work;

static unsigned timestamp(unsigned mode, unsigned id) {
    return mode==8 ? (id*1000000u)/30u : id*(mode==3 ? 84100u : 115000u);
}

static int sample(BurstWork *w, unsigned id) {
    ProPreCapture *s = &w->s;
    unsigned slot = s->ring.write_idx;
    uint16_t *tile = w->tile[slot];
    for (unsigned c = 0; c < 4; ++c)
        tile[c] = (uint16_t)(256*s->generation + 4*id + c);
    w->frames[slot].pixels = tile;
    return pro_pre_complete(s,s->generation,id,timestamp(s->ring.mode_slot,id));
}

static int dng_bytes(void *ctx, const void *block, unsigned n) {
    BurstWork *w = ctx;
    const uint8_t *p = block;
    while (n--) {
        unsigned i = w->offset++;
        if (i >= 424 || (i >= 416 && *p != w->strip[i-416])) return 0;
        ++p;
    }
    return 1;
}

static int consume(void *ctx, const ProPreFrame *f, unsigned before) {
    BurstWork *w = ctx;
    ProPreCapture *s = &w->s;
    unsigned id = w->first + s->sent;
    if (f == &w->frames[s->ring.write_idx] || f->id != id ||
        f->time_us != timestamp(s->ring.mode_slot,id) ||
        before != (s->sent < w->pre)) return 0;
    for (unsigned c = 0; c < 4; ++c)
        if (f->pixels[c] != ((s->generation<<8) | (id<<2) | c)) return 0;
    if (w->option == 7 && s->sent == 3) {
        if (!pro_pre_cancel(s,s->generation) &&
            !pro_pre_complete(s,s->generation,id+1,f->time_us+1) &&
            !pro_pre_trigger(s,s->generation,1,consume,ctx)) w->checks = 3;
        return 0;
    }
    if (w->option == 8) {
        w->offset = 0;
        w->strip = (const uint8_t *)f->pixels;
        if (pro_stack_dng(f->pixels,2,2,2,dng_bytes,w) != 424 || w->offset != 424)
            return 0;
        w->checks += w->offset;
    }
    if (before) ++w->accepted_pre;
    else ++w->accepted_post;
    return 1;
}

/* The base is a number for the slot arithmetic. The samples live in burst_work.tile, and nothing maps
 * or writes 0x1_0000_0000, which belongs to stock. */
static int arm(BurstWork *w, unsigned gen, unsigned mode) {
    return pro_pre_arm(&w->s,gen,mode,0x100000000ULL,
                       (mode==8 ? 320ULL : 1024ULL)<<20,w->frames,SLOTS);
}

/* Detail: slot, capacity, pre/post accepted, first/last accepted IDs,
 * elapsed microseconds, stride bytes (faults: checked refusals, DNG: bytes). */
uint32_t pro_trial_burst(uint32_t opt, uint32_t *d) {
    if (!d || opt < 1 || opt > 8) return 0;
    BurstWork *w = &burst_work;
    ProPreCapture *s = &w->s;
    unsigned mode = opt==2 ? 3 : opt==3 ? 2 : 8;
    unsigned cap = mode==8 ? 23 : mode==3 ? 9 : 6;
    unsigned pre = mode==8 ? 20 : mode==3 ? 4 : 2;
    unsigned post = mode==8 ? 10 : 3;
    unsigned count = cap+7;
    s->state = PRE_IDLE;
    s->generation = w->accepted_pre = w->accepted_post = 0;
    w->option = opt;
    unsigned stride = mode==8 ? 14270464 : mode==3 ? 112263168 : 155975680;
    if (!arm(w,1,mode) || s->ring.capacity != cap || s->ring.pre_frames != pre ||
        s->ring.frame_bytes != stride || s->ring.mode_slot != mode)
        return 0;
    w->checks = opt==8 ? 0 : s->ring.frame_bytes;
    if (opt==4 || opt==5) count = pre = post = 2;
    if (opt==5 || opt==6) {
        if (!sample(w,1) || !sample(w,2)) return 0;
        if (opt==5) {
            if (!pro_pre_cancel(s,1) || s->state != PRE_CANCELLED ||
                pro_pre_trigger(s,1,1,consume,w)) return 0;
        } else if (sample(w,4) || s->state != PRE_DISCONTINUITY ||
                   s->ring.count != 2 || pro_pre_complete(s,1,3,100000)) return 0;
        if (arm(w,1,mode) || !arm(w,2,mode) || pro_pre_complete(s,1,3,100000) ||
            s->ring.count || s->ring.write_idx) return 0;
        w->checks = opt==5 ? 3 : 4;
    }
    for (unsigned id = 1; id <= count; ++id)
        if (!sample(w,id)) return 0;
    if (s->ring.write_idx != count%cap ||
        s->ring.count != (count < cap ? count : cap-1)) return 0;
    w->pre = pre;
    w->first = count-pre+1;
    int ok = pro_pre_trigger(s,s->generation,post,consume,w);
    if (opt == 7) {
        if (ok || w->checks != 3 || s->state != PRE_SINK_FAILURE ||
            pro_pre_complete(s,s->generation,count+1,1100000)) return 0;
        pre = 3;
        post = 0;
    } else {
        if (!ok) return 0;
        for (unsigned i = 1; i <= post; ++i)
            if (!sample(w,count+i)) return 0;
        if (s->state != PRE_DONE || s->remaining ||
            (opt==8 && w->checks != 30*424)) return 0;
    }
    if (s->sent != pre+post || w->accepted_pre != pre || w->accepted_post != post)
        return 0;
    d[0] = mode; d[1] = cap; d[2] = w->accepted_pre; d[3] = w->accepted_post;
    d[4] = w->first; d[5] = w->first + s->sent - 1;
    d[6] = timestamp(mode,d[5]) - timestamp(mode,d[4]);
    d[7] = w->checks;
    unsigned interval = opt==7 ? 66667 : opt==4 || opt==5 ? 100000 :
                        mode==8 ? 966667 : mode==3 ? 504600 : 460000;
    return d[6] == interval;
}

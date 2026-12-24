/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_live_nd_owner.h"

static uint32_t reserve(uint32_t count, ProLiveNdLease *lease, void *arg) {
    ProNdOwner *o = arg;
    if (o->serial || o->held_job) return 0;
    const ProLiveNdProducer *p = &o->allocator->burst;
    uint32_t id = p->reserve(count, lease, p->user);
    if (!id) return 0;
    o->pitch = lease->pitch;
    o->height = lease->height;
    o->target = count;
    o->next = o->failed = 0;
    o->serial = id;
    return id;
}

static void clean(const void *raw, uint32_t bytes, void *arg) {
    const ProLiveNdProducer *p = &((ProNdOwner *)arg)->allocator->burst;
    p->clean(raw, bytes, p->user);
}

/* The processor calls release on the final image BEFORE returning to the
 * stock compressor. Publish the result only. The owner retires both leases
 * after the consumer completion, including on cancellation or replacement. */
static void signal_release(uint32_t serial, uint32_t result, void *arg) {
    ProNdOwner *o = arg;
    if (serial && serial == o->serial)
        __atomic_store_n(&o->result, result, __ATOMIC_RELEASE);
}

uint32_t pro_nd_owner_bind(ProNdOwner *o, const ProNdAllocator *a) {
    if (!o || !a || !a->burst.reserve || !a->burst.release || !a->burst.clean ||
        !a->return_raw || o->serial || o->held_job || o->allocator) return 0;
    o->allocator = a;
    o->bridge = (ProLiveNdProducer){reserve, signal_release, clean, o};
    if (gfx_pro_live_nd_bind(&o->bridge)) return 1;
    o->allocator = 0;
    return 0;
}

uint32_t pro_nd_owner_collect(ProNdOwner *o) {
    if (!o || !o->serial || o->held_job) return 0;
    uint32_t result = __atomic_load_n(&o->result, __ATOMIC_ACQUIRE);
    if (!result) return 0;
    if (o->failed && result == PRO_ND_COMPLETE) result = PRO_ND_CANCELLED;
    const ProLiveNdProducer *p = &o->allocator->burst;
    __atomic_store_n(&o->result, 0, __ATOMIC_RELAXED);
    p->release(o->serial, result, p->user);
    o->serial = 0;
    return result;
}

static uint32_t matches(const ProNdOwner *o, const ProNdCapture *f,
                        const void *job, uint32_t bytes) {
    if (!f || !job || ((uintptr_t)job & 3u) || bytes <= PRO_JOB_DEPTH_OFF ||
        (uintptr_t)job > UINTPTR_MAX - PRO_JOB_DEPTH_OFF ||
        !f->generation || (o->generation && (f->generation == o->generation ||
        f->generation - o->generation >= 0x80000000u))) return 0;
    const ProLiveNdTicket *t = &f->ticket;
    if (t->job != job || t->sequence_id != o->serial || t->index != o->next ||
        t->count != o->target || !t->raw || ((uintptr_t)t->raw & 1u) ||
        t->raw_samples < (o->pitch >> 1)*o->height || !t->exposure_id ||
        t->gain_q8 != 256 || t->hcg > 1) return 0;
    const uint8_t *j = job;
    const ProRawBufDesc *d = (const ProRawBufDesc *)(const void *)(j+0x38);
    uint32_t depth = j[PRO_JOB_DEPTH_OFF];
    uint32_t tag = j[0x2c] | ((uint32_t)j[0x2d] << 8);
    if (!tag || tag > 0x7fff || f->tag != tag || !f->descriptor_class ||
        f->descriptor_class != (d->meta0 & 255u) || j[PRO_JOB_GEOMETRY_OFF] == 4 ||
        (d->meta1 ? d->meta1 != (uint32_t)(uintptr_t)t->raw : !f->stock) ||
        t->is_16b != (depth != 0x15 && depth != 0x29) ||
        d->pitch != o->pitch || d->width_bytes != d->pitch || d->height != o->height ||
        d->pa_lo != t->pa_lo || d->pa_hi != t->pa_hi || (d->pa_lo & 1u)) return 0;
    uint64_t pa = ((uint64_t)d->pa_hi << 32) | d->pa_lo;
    if (pa < 0x10000000ULL || pa > 0x1000000000ULL - d->pitch*d->height) return 0;
    return !f->stock || (f->stock->job_tag == tag &&
                         f->stock->descriptor_class == f->descriptor_class);
}

uint32_t pro_nd_owner_handoff(ProNdOwner *o, const ProNdCapture *f,
                              const void *job, uint32_t bytes) {
    if (!o || !o->serial || __atomic_load_n(&o->result, __ATOMIC_ACQUIRE)) return 0;
    if (!o->held_job && matches(o, f, job, bytes)) {
        uint32_t accepted = f->stock ? gfx_pro_live_nd_publish_stock(&f->ticket, f->stock)
                                     : gfx_pro_live_nd_publish(&f->ticket);
        if (accepted) {
            o->held_job = job;
            o->generation = f->generation;
            return 1;
        }
    }
    gfx_pro_lnd_dgo_cancel_sequence();
    return 0;
}

uint32_t pro_nd_owner_return(ProNdOwner *o, const void *job,
                            uint32_t generation, uint32_t stock_ok) {
    if (!o || !job || !o->serial || o->held_job != job || generation != o->generation ||
        stock_ok > 1) return 0;
    uint32_t result = __atomic_load_n(&o->result, __ATOMIC_ACQUIRE);
    ++o->next;
    if (!stock_ok || (!result && (o->next == o->target ||
        __atomic_load_n(&g_pro_lnd_dgo_state.frames_done, __ATOMIC_ACQUIRE) != o->next))) {
        o->failed = 1;
        if (!result) gfx_pro_lnd_dgo_cancel_sequence();
    }
    o->allocator->return_raw(o->serial, generation, stock_ok, o->allocator->burst.user);
    o->held_job = 0;
    pro_nd_owner_collect(o);
    return 1;
}

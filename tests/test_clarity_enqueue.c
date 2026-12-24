/* SPDX-License-Identifier: GPL-2.0-only
 * cc -Ipayload/src tests/test_clarity_enqueue.c payload/src/pro_clarity_async.c -o /tmp/test_clarity_enqueue
 */
#include <assert.h>
#include <string.h>
#include "pro_clarity_async.h"

uint32_t gfx_pro_native_menus_get_val(uint32_t id) { (void)id; return 0; }

typedef struct {
    ProClarityAsyncState pool;
    uint8_t src[4096], staged[4096];
    uint32_t copies, submits, frame;
    int fail_copy, fail_submit, inline_worker;
} Worker;

static int32_t copy(uint64_t dest, uint64_t source, uint32_t n, void *ctx) {
    Worker *w = ctx;
    assert(source == 0x16b012000ULL && dest == PRO_CLARITY_UPPER_BASE);
    assert(n == sizeof(w->staged));
    assert(pro_clarity_set_preshot_active(&w->pool, 1) == PRO_CLARITY_ERR_BUSY);
    assert(pro_clarity_mark_slot_running(&w->pool, 0, w->frame) == PRO_CLARITY_ERR_BUSY);
    assert(!pro_clarity_hook_early_unlock(&w->pool, 2, 0, w->frame));
    ++w->copies;
    if (w->fail_copy) return -1;
    memcpy(w->staged, w->src, n);
    return 0;
}

static int32_t submit(ProClarityAsyncState *st, uint32_t slot, uint32_t frame, void *ctx) {
    Worker *w = ctx;
    assert(st == &w->pool && slot == 0 && frame == w->frame);
    ++w->submits;
    const ProClarityYcDesc *dst = &st->slots[slot].input;
    assert(dst->pa_hi == 1 && dst->pa_lo == 0x30000000);
    assert(dst->total_bytes == 4096 && dst->height_lines == 32);
    assert(dst->width_bytes == 120 && dst->stride_bytes == 128);
    assert(dst->flags == 0x01000000 && !dst->meta0 && !dst->resv10);
    assert(!memcmp(w->staged, w->src, sizeof(w->src)));
    if (w->inline_worker) {
        assert(!pro_clarity_mark_slot_running(st, slot, frame));
        assert(!pro_clarity_release_slot(st, slot, frame));
    }
    return w->fail_submit ? -1 : 0;
}

int main(void) {
    Worker w = {0};
    ProClarityAsyncState *st = &w.pool;
    ProClarityYcDesc image = {
        .meta0 = 99, .resv10 = 123, .flags = 0x01000010, .pa_hi = 1, .pa_lo = 0x6b012000,
        .width_bytes = 120, .stride_bytes = 128, .height_lines = 32, .total_bytes = sizeof(w.src)
    };
    ProClarityWorkerOps ops = {copy, submit, &w};
    assert(pro_clarity_async_init(st, PRO_CLARITY_UPPER_BASE, PRO_CLARITY_SLOT_BYTES) == 1);
    assert(pro_clarity_enqueue(st, 0, 0, &image, &ops) == PRO_CLARITY_ERR_RANGE);
    ProClarityYcDesc bad = image;
    --bad.total_bytes;
    assert(pro_clarity_enqueue(st, 1, 2, &bad, &ops) == PRO_CLARITY_ERR_RANGE);
    bad = image;
    bad.pa_lo = 0x2ffffffc;
    assert(pro_clarity_enqueue(st, 2, 2, &bad, &ops) == PRO_CLARITY_ERR_CONFLICT);
    assert(!w.copies && !w.submits);
    w.fail_copy = 1;
    w.frame = 3;
    assert(pro_clarity_enqueue(st, 3, 2, &image, &ops) == PRO_CLARITY_ERR_COPY);
    assert(w.copies == 1 && !w.submits && pro_clarity_free_slots(st) == 1);
    w.fail_copy = 0;
    w.fail_submit = 1;
    w.frame = 4;
    assert(pro_clarity_enqueue(st, 4, 2, &image, &ops) == PRO_CLARITY_ERR_QUEUE);
    assert(w.submits == 1 && pro_clarity_free_slots(st) == 1);
    w.fail_submit = 0;
    w.frame = 5;
    memset(w.src, 71, sizeof(w.src));
    assert(pro_clarity_enqueue(st, 5, 2, &image, &ops) == 0);
    memset(w.src, 255, sizeof(w.src));
    assert(w.staged[0] == 71 && !pro_clarity_free_slots(st));
    assert(!pro_clarity_hook_early_unlock(st, 2, 0, 5));
    assert(!pro_clarity_mark_slot_running(st, 0, 5));
    assert(pro_clarity_hook_early_unlock(st, 2, 0, 5));
    assert(pro_clarity_enqueue(st, 6, 2, &image, &ops) == PRO_CLARITY_ERR_BUSY);
    assert(!pro_clarity_release_slot(st, 0, 5));
    w.frame = 7;
    w.inline_worker = 1;
    assert(pro_clarity_enqueue(st, 7, -2, &image, &ops) == 0);
    assert(pro_clarity_free_slots(st) == 1 && st->stat_async_completed == 2);
    return 0;
}

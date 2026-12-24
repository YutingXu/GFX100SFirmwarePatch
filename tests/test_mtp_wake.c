/* SPDX-License-Identifier: GPL-2.0-only
 * cc -Ipayload/src tests/test_mtp_wake.c payload/src/pro_{stock_boot_math_turbo,usb_mtp_fast,usbc_dwc3_uvc}.c -o /tmp/test_mtp_wake
 */
#include <assert.h>
#include "pro_stock_boot_math_turbo.h"
#include "pro_usb_mtp_fast.h"

static ProLensWakeCache cache;
static uint8_t catalog[2048];
static unsigned loads;
static int32_t reload(void *ctx) {
    ++loads;
    if (ctx) pro_lens_wake_cache_invalidate_on_detach(&cache);
    return 0;
}

static int32_t fail(void *ctx) {
    (void)ctx;
    return -255;
}

static int32_t sd(uint32_t slot, uint64_t offset, uint32_t bytes, uint64_t pa, void *ctx) {
    (void)ctx;
    assert(offset == slot * 1024 && bytes == (slot ? 1012 : 1024));
    assert(pa == 4096 + slot * 4096);
    return 0;
}

static int32_t usb(uint32_t slot, const GfxProDwc3Trb *trbs, uint32_t n, void *ctx) {
    (void)ctx;
    assert(n == 2);
    assert(trbs[0].size == (slot ? 1012 : 12));
    assert(trbs[1].size == (slot ? 0 : 1024));
    return 0;
}

typedef struct {
    ProMtpFastEngine engine;
    ProMtpFastIoOps ops;
    uint64_t read, sent;
    uint32_t depth, max_depth;
    uint32_t fail_usb;
    const GfxProDwc3Trb *deferred;
    uint32_t inline_ack;
} Transfer;

static void enter(Transfer *t) {
    ++t->depth;
    if (t->max_depth < t->depth) t->max_depth = t->depth;
}

static int32_t submit_sd(uint32_t slot, uint64_t off, uint32_t len, uint64_t pa, void *ctx) {
    Transfer *t = ctx;
    enter(t);
    assert(t->read == off && pa == t->engine.pp.buf_pa[slot]);
    t->read += len;
    if (t->inline_ack) {
        gfx_pro_mtp_fast_sd_ack(&t->engine, slot, t->engine.sd_ticket[slot], len, 0, &t->ops);
    }
    --t->depth;
    return 0;
}

static int32_t submit_usb(uint32_t slot, const GfxProDwc3Trb *trb, uint32_t n, void *ctx) {
    Transfer *t = ctx;
    enter(t);
    assert(trb == t->engine.trbs && n >= 1 && n <= 3);
    assert(trb[n-1].ctrl & PRO_DWC3_TRB_CTRL_IOC);
    uint32_t first = !t->sent;
    if (first) assert(trb[0].size == 12);
    for (uint32_t i = first; i < n; ++i) {
        assert(trb[i].ctrl & PRO_DWC3_TRB_CTRL_HWO);
        t->sent += trb[i].size;
    }
    t->deferred = trb;
    if (t->inline_ack && !t->fail_usb) {
        gfx_pro_mtp_fast_usb_ack(&t->engine, slot, t->engine.usb_ticket[slot], 0, &t->ops);
    }
    --t->depth;
    return t->fail_usb ? -1 : 0;
}

static void begin(Transfer *t, uint64_t bytes, uint32_t chunk) {
    *t = (Transfer){0};
    t->ops = (ProMtpFastIoOps){.sd_read_submit=submit_sd, .usb_tx_submit=submit_usb, .ctx=t};
    assert(!gfx_pro_mtp_fast_begin(&t->engine,0x1000000,0x2000000,64,0,0,0,chunk,bytes,0x1009,2));
}

static void test_streams(void) {
    const uint64_t sizes[] = {0, 1, 1012, 1024, 1025, 2036, 1024*20000ULL, 0x100000001ULL};
    Transfer t;
    ProMtpFastEngine *e = &t.engine;
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(*sizes); ++i) {
        uint64_t bytes = sizes[i];
        begin(&t, bytes, bytes > UINT32_MAX ? PRO_MTP_FAST_CHUNK_4M : 1024);
        t.inline_ack = 1;
        gfx_pro_mtp_fast_pump(e, &t.ops);
        assert(gfx_pro_mtp_fast_is_done(e) && gfx_pro_mtp_fast_is_quiescent(e));
        assert(e->stats.total_bytes_sent == bytes && e->stats.total_bytes_read == bytes);
        assert(t.sent == bytes && t.read == bytes && t.max_depth == 1);
        assert(e->stats.zlps_emitted == ((bytes + 12) % 1024 == 0));
        assert(!e->stats.errors);
    }
    assert(gfx_pro_mtp_fast_begin(e,4096,8192,64,0,0,0,1024,UINT64_MAX,0x1009,1));
    assert(gfx_pro_mtp_fast_begin(e,4096,8192,64,64,128,0,1024,2036,0x1009,1));
    assert(gfx_pro_mtp_fast_begin(e,4096,8192,64,0,0,UINTPTR_MAX-1,1024,2036,0x1009,1));

    begin(&t, 4096, 1024);
    assert(gfx_pro_mtp_fast_pump(e, &t.ops) == 1);
    uint64_t old_sd = e->sd_ticket[0];
    gfx_pro_mtp_fast_sd_ack(e,0,old_sd,1024,0,&t.ops);
    uint64_t old_usb = e->usb_ticket[0];
    assert(t.deferred[1].size == 1024 && e->sd_in_flight[1]);
    gfx_pro_mtp_fast_abort(e);
    assert(!gfx_pro_mtp_fast_is_quiescent(e) && !gfx_pro_mtp_fast_is_done(e));
    gfx_pro_mtp_fast_usb_ack(e,0,old_usb,-1,&t.ops);
    assert(!gfx_pro_mtp_fast_is_quiescent(e));
    gfx_pro_mtp_fast_sd_ack(e,1,e->sd_ticket[1],0,-1,&t.ops);
    assert(gfx_pro_mtp_fast_is_quiescent(e));

    begin(&t, 1024, 1024);
    gfx_pro_mtp_fast_pump(e, &t.ops);
    gfx_pro_mtp_fast_sd_ack(e,0,old_sd,1024,0,&t.ops);
    assert(e->sd_in_flight[0] && !e->stats.sd_completions);
    gfx_pro_mtp_fast_sd_ack(e,0,e->sd_ticket[0],1024,0,&t.ops);
    gfx_pro_mtp_fast_usb_ack(e,0,old_usb,0,&t.ops);
    assert(e->usb_in_flight[0] && !e->stats.usb_completions);
    gfx_pro_mtp_fast_usb_ack(e,0,e->usb_ticket[0],0,&t.ops);
    assert(gfx_pro_mtp_fast_is_done(e));

    begin(&t, 4096, 1024);
    t.fail_usb = 1;
    gfx_pro_mtp_fast_pump(e, &t.ops);
    gfx_pro_mtp_fast_sd_ack(e,0,e->sd_ticket[0],1024,0,&t.ops);
    assert(e->pp.aborted && e->stats.errors == 1 && !gfx_pro_mtp_fast_is_quiescent(e));
    gfx_pro_mtp_fast_sd_ack(e,1,e->sd_ticket[1],1024,0,&t.ops);
    assert(gfx_pro_mtp_fast_is_quiescent(e));
}

static int32_t swap_lens(void *p) {
    ++((ProLensIdentity *)p)->serial_hash;
    return 0;
}

static void test_wake_generation(void) {
    ProLensIdentity id = {12,34,1,2,1};
    pro_lens_wake_cache_init(&cache);
    assert(!pro_lens_wake_load(&cache,&id,catalog,2048,0,0,swap_lens,&id));
    assert(!cache.valid);
    cache.seq = 3; /* Interrupted commit before power loss */
    assert(pro_lens_wake_cache_commit(&cache,&id,catalog,2048,0));
    assert(!(cache.seq & 1) && pro_lens_wake_cache_try_reuse(&cache,&id,catalog,2048,1,0));
    pro_lens_wake_cache_invalidate_on_detach(&cache);
    assert(!pro_lens_wake_cache_try_reuse(&cache,&id,catalog,2048,1,0));
    assert(!pro_lens_wake_cache_commit(&cache,&id,catalog,2048,1));
    assert(!pro_lens_wake_cache_commit(&cache,&id,catalog,2047,0));
    assert(pro_lens_wake_cache_commit(&cache,&id,catalog,2048,0));
    ++id.fw_bcd_minor;
    assert(!pro_lens_wake_cache_try_reuse(&cache,&id,catalog,2048,1,0));
    assert(cache.last_miss_reason == PRO_LENS_MISS_IDENTITY);
}

int main(void) {
    test_streams();
    test_wake_generation();
    ProLensIdentity id = {12, 34, 1, 2, 1};
    pro_lens_wake_cache_init(&cache);
    assert(!pro_lens_wake_load(&cache,&id,catalog,2048,0,0,reload,0));
    assert(!pro_lens_wake_load(&cache,&id,catalog,2048,1,0,reload,0));
    assert(cache.hit_count == 1 && loads == 1);
    catalog[512] ^= 1;
    assert(!pro_lens_wake_load(&cache,&id,catalog,2048,1,0,reload,0));
    assert(loads == 2 && cache.valid);
    ++id.serial_hash;
    assert(!pro_lens_wake_load(&cache,&id,catalog,2048,1,0,reload,&id));
    assert(loads == 3 && !cache.valid);
    assert(pro_lens_wake_load(&cache,&id,catalog,2048,0,0,fail,0) == -255 && !cache.valid);
    id.lens_id = 0;
    assert(!pro_lens_wake_cache_commit(&cache,&id,catalog,2048,0));

    assert(gfx_pro_mtp_dcfg_value(0) == 0x00420004);
    assert(gfx_pro_mtp_dcfg_value(1) == 0x005e0004);
    assert(gfx_pro_mtp_dcfg_value(2) == 0x00420004);
    assert(gfx_pro_mtp_fast_arm_arena(0x1000000,0x2000000,PRO_MTP_FAST_CHUNK_4M));
    assert(gfx_pro_mtp_fast_chunk_size_hook() == 1048576);
    ProMtpFastEngine e;
    ProMtpFastIoOps ops = {.sd_read_submit=sd, .usb_tx_submit=usb};
    assert(gfx_pro_mtp_fast_begin(&e,4096,4160,64,0,0,0,1024,2036,0x1009,1));
    assert(!gfx_pro_mtp_fast_begin(&e,4096,8192,64,0,0,0,1024,2036,0x1009,1));
    assert(gfx_pro_mtp_fast_pump(&e,&ops)==1);
    gfx_pro_mtp_fast_on_sd_done(&e,0,1024,0,&ops);
    assert(e.sd_in_flight[1] && e.usb_in_flight[0]);
    gfx_pro_mtp_fast_on_sd_done(&e,1,1012,0,&ops);
    gfx_pro_mtp_fast_on_usb_done(&e,0,0,&ops);
    gfx_pro_mtp_fast_on_usb_done(&e,1,0,&ops);
    assert(gfx_pro_mtp_fast_is_done(&e) && e.stats.total_bytes_sent==2036);
    assert(e.stats.zlps_emitted==1 && e.stats.overlap_events==1);
    assert(!gfx_pro_mtp_fast_begin(&e,4096,8192,64,0,0,0,1024,2036,0x1009,1));
    gfx_pro_mtp_fast_pump(&e,&ops);
    gfx_pro_mtp_fast_on_sd_done(&e,0,1023,0,&ops);
    assert(!e.active && e.pp.aborted && !e.stats.usb_submits);
    return 0;
}

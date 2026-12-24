/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <string.h>
#include "pro_lsraw_watch.h"
#include "pro_hil_bridge.h"

enum { CFG=0x02a1d6a8u, RESULT=0x02a1d680u };
static uint32_t job[]={CFG,RESULT}, flags=0x20001, status=1, bytes=500, ret=1;
static uint32_t start,stop,reads,called,epoch_reads,torn,reload,clock_reads;
#define watch g_pro_lsraw_watch

uint32_t lsraw_test_read(uint32_t a) {
    ++reads;
    uint32_t t=called?stop:start;
    switch(a) {
        case PRO_HIL_HW_TICK10MS_ADDR: return t/10000u + (++epoch_reads==torn);
        case PRO_HIL_HW_TMR7_RELOAD_ADDR: ++clock_reads; return reload;
        case PRO_HIL_HW_TMR7_CUR_ADDR: return 539999u-(t%10000u)*54u;
        case CFG: return flags;
        case CFG+4: return 4096;
        case CFG+8: return 3840;
        case CFG+0x10: return 3840;
        case CFG+0x14: return 2160;
        case CFG+0x20: case CFG+0x24: return (flags&1)?0:3072;
        case CFG+0x28: return 500;
        case RESULT: assert(called); return status|0xafff0000;
        case RESULT+0x18: assert(called); return bytes;
        default: assert(0); return 0;
    }
}

uint32_t lsraw_test_submit(uint32_t ctx,const uint32_t *p) {
    assert(ctx==711 && p==job && !called);
    ++called;
    return ret;
}

static void run(uint32_t duration) {
    epoch_reads=clock_reads=reads=called=0;
    stop=start+duration;
    assert(gfx_pro_lsraw_observe_submit(711,job)==ret && called==1);
    assert(job[0]==CFG && job[1]==RESULT && clock_reads==2 && epoch_reads==4);
    assert(watch.calls==watch.successes+watch.failures);
    assert(watch.calls==watch.lossless_calls+watch.lossy_calls);
}

int main(void) {
    reload=539999;
    start=8899;
    run(33367);
    assert(watch.seq==2 && watch.version==1 && watch.successes==1);
    assert(watch.result_ok_byte && watch.stock_return==1 && watch.last_bytes==500);
    assert(watch.mode==2 && watch.lossless && watch.width==3840 && watch.height==2160);
    assert(watch.pitch_lanes==4096 && watch.coded_width==3840 && watch.capacity==500);
    assert(watch.clock_valid && watch.last_us==33367 && watch.min_us==33367 && watch.max_us==33367);
    flags=0x10000;
    start=UINT32_MAX-1800;
    bytes=399;
    run(2048);
    assert(watch.last_us==2048 && watch.min_us==2048 && watch.max_us==33367);
    assert(watch.mode==1 && !watch.lossless && watch.lossless_calls==1 && watch.lossy_calls==1);
    assert(watch.budget_even==3072 && watch.budget_odd==3072);
    start=5000;
    for (torn=1;torn<=4;++torn) {
        run(200);
        assert(!watch.clock_valid && !watch.last_us);
    }
    torn=0;
    reload=0;
    run(60000);
    assert(!watch.clock_valid && !watch.last_us);
    reload=539999;
    run(0);
    assert(!watch.clock_valid && !watch.last_us);
    run(30000001);
    assert(!watch.clock_valid && !watch.last_us);
    ret=0; run(34);
    ret=1; status=0; run(55000);
    status=1; bytes=501; run(4000);
    bytes=0; run(1000);
    assert(watch.failures==4 && watch.successes==9 && watch.max_bytes==500);
    assert(watch.min_us==2048 && watch.max_us==33367 && watch.seq==26);
    ++watch.seq;
    ProLsrawWatch before=watch;
    run(33);
    assert(!memcmp(&before,&watch,sizeof before));
    for (int i=0;i<2;++i) {
        job[i]++;
        called=reads=0;
        assert(gfx_pro_lsraw_observe_submit(711,job)==ret && called==1 && !reads);
        job[i]--;
        assert(!memcmp(&before,&watch,sizeof before));
    }
    return 0;
}

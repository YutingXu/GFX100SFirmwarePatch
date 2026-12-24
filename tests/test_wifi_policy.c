/* SPDX-License-Identifier: GPL-2.0-only
 * Compiled by test_wifi_sleep.py. The firmware wrappers call only local
 * counters, byte arrays and callbacks. No SDIO, radio or OS socket calls. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define PRO_WIFI_HOST_TEST
#include "pro_wifi_bcm43438_accel.h"

static u32 ticks, attempts, waits, failures, permanent;
static u32 counters[12], sd[64], reply;
static _Alignas(64) u8 bounce[65536], arena[150000];
static i32 delay(u32 n) { ticks = n; return 0; }
static i32 hw_dhd_send_bridge(void *iface, void *pkt, u32 n, u32 off, void *ctx) {
    assert(iface == sd && pkt == arena && n == 128 && off == 0 && !ctx);
    ++attempts;
    return permanent ? -2 : attempts <= failures ? -1 : 0;
}
static i32 hw_sleep_bridge(u32 n, void *ctx) {
    assert(n == 1 && !ctx && ++waits == attempts);
    return 0;
}

static unsigned locked, locks, block_fail, block_sets;
static struct Transfer {
    u8 *start;
    u32 length, write, fn, inc, reg, progress, calls, fail_at, zc;
} t;

static void lock_sd(void *p, u32 op) {
    assert(p == sd && !sd[0xe0/4]);
    assert(op == (locked ? 2u : 1u));
    locked ^= 1;
    ++locks;
}
static i32 set_block(void *p, i32 f, i32 n) {
    assert(p == sd && locked && sd[0xe0/4] && f == 2);
    ++block_sets;
    if (block_fail) return -1;
    sd[0x5c/4+f] = n;
    return 0;
}
static u8 pattern(unsigned i) { return (u8)(i*53 + (i>>8)*41 + 7); }
static i32 hw_sdioh_cmd53_bridge(u32 cmd, u32 arg, void *buf, void *rsp, void *ctx) {
    assert(cmd == 53 && rsp == &reply && !ctx && locked && sd[0xe0/4]);
    assert((arg>>31) == t.write && ((arg>>28)&7) == t.fn && ((arg>>26)&1) == t.inc);
    assert(((arg>>9)&0x1ffff) == ((t.reg + t.inc*t.progress)&0x1ffff));
    unsigned block = t.fn == 2 ? sd[0x5c/4+2] : 64;
    if (!block) block = 64;
    unsigned count = arg&511, bytes = (arg&(1u<<27)) ? block*count : count;
    assert(count && bytes <= 65536 && t.progress+bytes <= t.length);
    if (buf != bounce) {
        assert(buf == t.start+t.progress && !((uintptr_t)buf&63) && !(bytes&7));
        ++t.zc;
    }
    if (++t.calls == t.fail_at) return -7;
    for (unsigned i = 0; i < bytes; ++i) {
        if (t.write) assert(((u8 *)buf)[i] == pattern(t.progress+i));
        else ((u8 *)buf)[i] = pattern(t.progress+i);
    }
    t.progress += bytes;
    return 0;
}

#undef GFX_WLAN_SLEEP_THUNK_ADDR
#undef GFX_KASAGO_WLAN_STATS_ADDR
#undef GFX_SDIOH_BOUNCE_BUF_ADDR
#define GFX_WLAN_SLEEP_THUNK_ADDR ((uintptr_t)delay)
#define GFX_KASAGO_WLAN_STATS_ADDR ((uintptr_t)counters)
#define GFX_SDIOH_LOCK_FN_ADDR ((uintptr_t)lock_sd)
#define GFX_SDIOH_SET_BLKSZ_ADDR ((uintptr_t)set_block)
#define GFX_SDIOH_BOUNCE_BUF_ADDR ((uintptr_t)bounce)
#define GFX_SDIOH_RSP_BUF_ADDR ((uintptr_t)&reply)
#include "wifi.inc"

static void timing(void) {
    const unsigned input[] = {0,9999,10000,19999,20000,99999,100000,100001,UINT32_MAX};
    for (unsigned mode = 0; mode < 2; ++mode) {
        gfx_pro_wifi_set_bench_mode(mode);
        gfx_pro_wifi_reset_stats(&g_pro_wifi_stats);
        for (unsigned i = 0; i < sizeof input/sizeof input[0]; ++i) {
            unsigned us = input[i];
            ticks = 0;
            gfx_pro_wifi_hook_osl_delay(us);
            assert(ticks == ((mode && us == 100000) || us < 10000 ? 1 : us/10000));
        }
        assert(g_pro_wifi_stats.wl_delays_trimmed == mode);
        assert(g_pro_wifi_stats.wl_us_saved == 90000*mode);
        memset(counters,0,sizeof counters);
        for (unsigned n = 0; n <= 6; ++n) {
            failures = n;
            permanent = n == 6;
            attempts = waits = 0;
            unsigned limit = mode ? 4 : 0;
            i32 expected = permanent ? -2 : n > limit ? -1 : 0;
            assert(gfx_pro_wifi_hook_kasago_tx(sd,arena,128) == expected);
            assert(waits == (permanent ? 0 : n > limit ? limit : n));
            assert(attempts == waits+1);
        }
        assert(counters[10] == 7 && counters[11] == (mode ? 2u : 6u));
        assert(g_pro_wifi_stats.kasago_tx_ok == 1+4*mode);
        assert(g_pro_wifi_stats.kasago_tx_recovered == 4*mode);
        assert(g_pro_wifi_stats.kasago_tx_dropped == counters[11]);
    }
}

static void transfer(unsigned fn, unsigned n, unsigned unaligned, unsigned write,
                     unsigned inc, unsigned fail_at, unsigned chunks, unsigned direct) {
    t = (struct Transfer){.start=arena+64+unaligned,.length=n,.write=write,
                          .fn=fn,.inc=inc,.reg=0x1ff80,.fail_at=fail_at};
    memset(arena,0xe7,sizeof arena);
    if (write) for (unsigned i = 0; i < n; ++i) t.start[i] = pattern(i);
    gfx_pro_wifi_reset_stats(&g_pro_wifi_stats);
    unsigned old = sd[(write ? 0xcc : 0xc8)/4];
    locks = 0;
    assert(gfx_pro_wifi_hook_sdioh_req_buf(sd,0,inc,write,fn,t.reg,1,n,t.start,NULL) == !!fail_at);
    assert(!locked && locks == 2 && !sd[0xe0/4] && sd[(write ? 0xcc : 0xc8)/4] == old+1);
    assert(t.calls == chunks && (!!fail_at || t.progress == n) && t.zc == direct);
    assert(g_pro_wifi_stats.sdio_f2_transfers == (fn == 2 ? chunks-!!fail_at : 0));
    assert(g_pro_wifi_stats.sdio_zero_copy_hits == direct);
    assert(g_pro_wifi_stats.sdio_bounce_fallbacks == chunks-!!fail_at-direct);
    assert(t.start[-1] == 0xe7 && t.start[n] == 0xe7);
    for (unsigned i = 0; i < n; ++i)
        assert(t.start[i] == (write || i < t.progress ? pattern(i) : 0xe7));
}

static void transfers(void) {
    gfx_pro_wifi_set_bench_mode(1);
    sd[0x5c/4+2] = 64;
    transfer(2,131083,0,1,1,0,3,2);
    assert(block_sets == 1 && sd[0x5c/4+2] == 512);
    assert(g_pro_wifi_stats.sdio_blocks_saved == 1792);
    transfer(2,65544,0,0,0,0,2,2);
    transfer(2,65543,1,0,1,0,2,0);
    transfer(2,65543,1,0,1,2,2,0);
    assert(t.progress == 65536);
    transfer(1,32768,0,1,0,0,2,2); /* 511 + 1 blocks */
    sd[0x5c/4+2] = 64;
    block_fail = 1;
    transfer(2,576,1,1,1,0,1,0);
    assert(sd[0x5c/4+2] == 64 && block_sets == 2);
    block_fail = 0;
    sd[0x5c/4+2] = 0;
    transfer(2,128,0,0,0,0,1,1);
    assert(block_sets == 2);
    sd[0x5c/4+2] = 512;
    gfx_pro_wifi_set_bench_mode(0);
    transfer(2,128,0,0,0,0,1,0);
    assert(block_sets == 3 && sd[0x5c/4+2] == 64);
    unsigned before = locks;
    assert(!gfx_pro_wifi_hook_sdioh_req_buf(sd,0,0,0,2,0,0,0,arena,NULL));
    assert(gfx_pro_wifi_hook_sdioh_req_buf(sd,0,0,0,8,0,0,1,arena,NULL) == 1);
    assert(locks == before);
    assert(gfx_pro_wifi_sdio_cmd53_transfer(NULL,NULL,0,2,0,0,arena+1,512,
        bounce,511,NULL,hw_sdioh_cmd53_bridge,NULL) == -2);
}

static void observed(ProWifiCacheOpKind op, u32 addr, void *ctx) {
    unsigned *count = ctx;
    unsigned index = (*count)++;
    if (index == 3) {
        assert(!addr && op == PRO_CACHE_OP_DSB);
        return;
    }
    assert(index < 3 && addr == (u32)(uintptr_t)(arena+64*index));
    assert(op == (index == 1 ? PRO_CACHE_OP_DCIMVAC : PRO_CACHE_OP_DCCIMVAC));
}

static void observed_tx(ProWifiCacheOpKind op, u32 addr, void *ctx) {
    unsigned index = (*(unsigned *)ctx)++;
    if (index == 2) assert(op == PRO_CACHE_OP_DSB && !addr);
    else assert(op == PRO_CACHE_OP_DCCMVAC && addr == (u32)(uintptr_t)(arena+64*index));
}

/* Record option values in memory. No socket is created. */
typedef struct { unsigned calls, fail, snd, rcv, scale, timeout; } Options;
static i32 record(i32 id, i32 level, i32 name, const void *value, u32 size, void *ctx) {
    Options *o = ctx;
    assert(id == 91 && (level == KASAGO_IPPROTO_TCP || level == KASAGO_SOL_SOCKET));
    /* Option 0x80 means linger at socket level and window scaling at TCP level. */
    assert(size == (level == KASAGO_SOL_SOCKET && name == KASAGO_SO_LINGER ? 8u : 4u));
    unsigned v;
    memcpy(&v,value,sizeof v);
    if (level == KASAGO_IPPROTO_TCP && name == KASAGO_TCP_WND_SCALE) o->scale = v;
    if (level == KASAGO_IPPROTO_TCP && name == KASAGO_TCP_RTO_DEF) o->timeout = v;
    if (level == KASAGO_SOL_SOCKET && name == KASAGO_SO_SNDBUF) o->snd = v;
    if (level == KASAGO_SOL_SOCKET && name == KASAGO_SO_RCVBUF) o->rcv = v;
    return ++o->calls == o->fail ? 222 : 0;
}

static void options(void) {
    for (unsigned mode = 0; mode < 2; ++mode) {
        gfx_pro_wifi_set_bench_mode(mode);
        for (unsigned image = 0; image < 2; ++image) {
            for (unsigned fail = 0; fail <= 9; ++fail) {
                Options o = {.fail=fail};
                int rc = image ? gfx_pro_wifi_tune_image_socket(&g_pro_wifi_cfg,91,record,&o)
                               : gfx_pro_wifi_tune_ctrl_socket(&g_pro_wifi_cfg,91,record,&o);
                assert(rc == (fail ? 222 : 0) && o.calls == (fail ? fail : 9));
                if (fail) continue;
                assert(o.scale == mode && o.timeout == (mode ? 200u : 400u));
                assert(o.snd == (image ? (mode ? 262144u : 131072u) : (mode ? 131072u : 98304u)));
                assert(o.rcv == (image ? (mode ? 32768u : 2048u) : 0));
            }
        }
    }
}

int main(void) {
    timing();
    transfers();
    options();
    ProWifiAccelStats st = {0};
    unsigned trace = 0;
    assert(gfx_pro_wifi_sdio_cache_sync(arena+1,130,1,&st,observed,&trace) == 3);
    assert(trace == 4 && st.cache_dcimvac_inner == 1 && st.cache_dccimvac_edges == 2);
    trace = 0;
    assert(gfx_pro_wifi_sdio_cache_sync(arena,128,0,&st,observed_tx,&trace) == 2);
    assert(trace == 3 && st.cache_mva_syncs == 2 && st.cache_dccmvac_tx == 2);
    puts("Mock Wi-Fi delay, retries, SDIO block negotiation, transfer tails, error cleanup and cache policy passed");
}

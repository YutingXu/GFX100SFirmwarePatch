/* SPDX-License-Identifier: GPL-2.0-only */
/* cc -std=c11 -Wall -Wextra -Werror -Ipayload/src tests/test_live_nd_dgo.c \
 *    payload/src/pro_live_nd_dgo_hook.c -o /tmp/test_live_nd_dgo && /tmp/test_live_nd_dgo */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "pro_live_nd_dgo_hook.h"
#ifdef LND_THREAD_TEST
#include <pthread.h>
static pthread_mutex_t mutex=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t stage_changed=PTHREAD_COND_INITIALIZER;
static unsigned stage;
static void wait_for_replacement(void) {
    pthread_mutex_lock(&mutex);
    if (stage==1) {
        stage=2;
        pthread_cond_signal(&stage_changed);
        while (stage==2) pthread_cond_wait(&stage_changed, &mutex);
    }
    pthread_mutex_unlock(&mutex);
}
#endif

_Static_assert(sizeof(ProRawBufDesc) == 48, "stock descriptor size");
_Static_assert(offsetof(ProRawBufDesc, pitch) == 0x1c, "stock stride");
_Static_assert(offsetof(ProRawBufDesc, height) == 0x24, "stock height");
_Static_assert(sizeof(ProLiveNdDgoState) == 24*4, "fixed shared telemetry ABI");
_Static_assert(sizeof(ProGndMapTrace) == 43*4, "slot-local GND trace ABI");

static uint8_t job[0x1000];
static uint16_t raw[16];
static uint32_t scratch[16];
static ProRawBufDesc desc = {.pa_lo=0x20000000, .pitch=8, .width_bytes=8, .height=4};
static ProLndFrame frame = {.sequence_id=1, .count=2, .gain_q8=256,
                            .raw=raw, .scratch=scratch, .scratch_words=16, .raw_samples=16,
                            .shutter_mode=PRO_LND_PURE_ES, .exposure_id=1};
static uint32_t menu_gain, maps, unmaps, valid = 1, shutter = PRO_LND_PURE_ES;
static uint32_t cancel_during_callback, inside_provider, replace_during_callback;
static uint32_t cancel_during_reserve, check_manual_gain, cancel_during_clean;
static uint32_t reenter_during_callback, cancel_during_map;

static void check_gain_blocked(void) {
    uint32_t ov=9;
    menu_gain=PRO_DUAL_GAIN_FORCE_HCG;
    assert(!gfx_pro_hook_imx461_hcg(800,0,0,&ov) && ov==9);
    menu_gain=PRO_DUAL_GAIN_AUTO;
}

static void clean(const void *va,uint32_t size,void *user) {
    (void)va; (void)size; (void)user;
    if (cancel_during_clean) {
        inside_provider=1;
        gfx_pro_lnd_dgo_disarm();
        check_gain_blocked();
        inside_provider=0;
    }
}
static uint32_t read_shutter(void *user) { (void)user; return shutter; }

uint32_t gfx_pro_native_menus_get_dual_gain(void) { return menu_gain; }

static void *map(uint32_t win, uint32_t lo, uint32_t hi, uint32_t size, void *user) {
    (void)lo; (void)hi; (void)size; (void)user;
    assert(g_pro_gnd_map_trace.sequence & 1u);
    maps++;
    if (cancel_during_map) gfx_pro_lnd_dgo_disarm();
    return win == PRO_LND_VA_SRC_WIN ? raw : NULL;
}

static void unmap(void *va, uint32_t size, void *user) {
    (void)size; (void)user;
    assert(g_pro_gnd_map_trace.sequence & 1u);
    assert(va == raw);
    unmaps++;
}

static uint32_t provide(const void *j, const ProRawBufDesc *d, uint32_t mode,
                        ProLndFrame *out, void *user) {
    (void)mode; (void)user;
    assert(j == job && d == &desc);
    *out = frame;
#ifdef LND_THREAD_TEST
    wait_for_replacement();
#endif
    inside_provider=1;
    if (cancel_during_callback) gfx_pro_lnd_dgo_cancel_sequence();
    if (replace_during_callback) gfx_pro_lnd_dgo_set_ops(NULL);
    if (reenter_during_callback) assert(!gfx_pro_hook_recbf_compress_raw(job,1,&desc));
    inside_provider=0;
    return valid;
}

static void capture(uint32_t depth16) {
    assert(gfx_pro_hook_recbf_compress_raw(job, depth16, &desc) == PRO_RECBF_HOOK_PASSTHROUGH);
    assert(!g_pro_lnd_dgo_state.busy);
    assert(!g_pro_lnd_dgo_state.last_swallow_cnt);
}

static void test_gnd(void) {
    const ProGndMapTrace *t = &g_pro_gnd_map_trace;
    assert(!t->sequence);
    assert(gfx_pro_lnd_dgo_arm_live_gnd(1));
    raw[0]=4096; raw[1]=8192; raw[3]=9000; raw[15]=8192;
    desc.width_bytes=6;
    capture(1);
    assert(raw[0]==4096 && raw[1]==6144 && raw[3]==9000 && raw[15]==8192);
    assert(t->sequence==2 && t->result==PRO_GND_MAP_APPLIED);
    assert(t->option==1 && t->width_bytes==6 && t->pitch==8 && t->height==4);
    assert(t->pa_lo==desc.pa_lo && t->pa_hi==desc.pa_hi && t->required==24);
    assert(t->windows[0].status==PRO_GND_MAPPED && !t->windows[1].status);
    desc.width_bytes=8;
    raw[0]=1024; raw[1]=2048;
    capture(0);
    assert(raw[0]==1024 && raw[1]==1536);
    job[PRO_JOB_GEOMETRY_OFF]=4;
    capture(0);
    assert(!g_pro_lnd_dgo_state.last_samples && !g_pro_lnd_dgo_state.last_hl_recov);
    assert(t->sequence==4); /* Geometry bypasses make no mapping attempt. */
    job[PRO_JOB_GEOMETRY_OFF]=0;
    desc.pitch=9;
    capture(0);
    desc.pitch=PRO_LND_MAX_PITCH+2;
    capture(0);
    /* The wider full-sensor exception requires the complete known layout. */
    desc.pitch=desc.width_bytes=11808u*2u;
    desc.height=8753;
    capture(1);
    desc.height=8754;
    desc.width_bytes-=2;
    capture(1);
    desc.pitch=12288u*2u;
    desc.width_bytes=11808u*2u;
    capture(1);
    assert(maps==2 && unmaps==2);
    /* The second window fails. No earlier window may have been modified. */
    desc.pitch=desc.width_bytes=PRO_LND_MAX_PITCH;
    desc.height=PRO_LND_MAX_ROWS;
    capture(0);
    assert(raw[1]==1536 && maps==4 && unmaps==3 && g_pro_lnd_dgo_state.last_map_fail==1);
    assert(t->sequence==6 && t->result==PRO_GND_MAP_BYPASS);
    assert(t->windows[0].status==PRO_GND_MAPPED && t->windows[1].status==PRO_GND_PROVIDER_ERROR);
    assert(t->windows[0].release==PRO_GND_PROVIDER_RELEASE && !t->windows[1].release);
    assert(t->windows[1].planned==4*PRO_LND_SUPERSEC_BYTES && !t->windows[1].stock_len);
    assert(t->windows[2].status==PRO_GND_PLANNED);
    desc.pitch=desc.width_bytes=8;
    desc.height=4;
    cancel_during_map=1;
    capture(0);
    cancel_during_map=0;
    assert(!g_pro_lnd_dgo_state.armed && g_pro_lnd_dgo_state.last_map_fail==1);
    assert(raw[1]==1536 && t->result==PRO_GND_MAP_CANCELLED);
    assert(!t->windows[1].status && t->windows[0].release==PRO_GND_PROVIDER_RELEASE);
    capture(0);
    assert(t->sequence==8 && maps==5 && unmaps==4);
}

static void first(uint32_t dgo) {
    frame.index=0;
    frame.sequence_id++;
    frame.hcg=0;
    frame.gain_q8=256;
    raw[0]=dgo ? 4096 : 6000;
    raw[1]=5120;
    if (dgo) assert(gfx_pro_lnd_dgo_arm_sw_dgo(1024,0));
    else assert(gfx_pro_lnd_dgo_arm_live_nd(2));
    capture(1);
    assert(raw[0]==(dgo ? 4096 : 6000) && g_pro_lnd_dgo_state.frames_done==1);
    frame.index=1;
    frame.hcg=dgo;
    frame.gain_q8=dgo ? 1024 : 256;
    raw[0]=12000;
}

static void test_sequences(void) {
    assert(!gfx_pro_lnd_dgo_arm_live_nd(3));
    for (shutter=0; shutter<=4; shutter++) {
        if (shutter == PRO_LND_PURE_ES) continue;
        assert(!gfx_pro_lnd_dgo_can_arm_sw_dgo());
        assert(!gfx_pro_lnd_dgo_arm_sw_dgo(1024,0));
    }
    shutter=PRO_LND_PURE_ES;
    assert(gfx_pro_lnd_dgo_can_arm_sw_dgo());
    first(1); frame.shutter_mode=2; capture(1);
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    frame.shutter_mode=PRO_LND_PURE_ES;
    first(1); shutter=1; capture(1); shutter=PRO_LND_PURE_ES;
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    first(1); frame.scratch_words=7; capture(1); frame.scratch_words=16;
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    first(0); reenter_during_callback=1; capture(1); reenter_during_callback=0;
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    first(0); frame.exposure_id++; capture(1);
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    first(0); frame.raw_samples--; capture(1); frame.raw_samples++;
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    first(0); cancel_during_callback=1; capture(1); cancel_during_callback=0;
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    first(0); gfx_pro_lnd_dgo_cancel_sequence(); capture(1);
    assert(raw[0]==12000 && !gfx_pro_lnd_dgo_active_mode());
    first(0); capture(1);
    assert(raw[0]==9000 && !g_pro_lnd_dgo_state.armed);
    first(0); frame.sequence_id++; capture(1);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
    first(0); capture(0);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
    first(0); valid=0; capture(1); valid=1; capture(1);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
    first(0); frame.index=0; capture(1);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
    first(1); frame.hcg=0; capture(1);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
    first(1); frame.gain_q8=256; capture(1);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
    first(1);
    uint32_t ov=9;
    menu_gain=PRO_DUAL_GAIN_FORCE_HCG;
    assert(!gfx_pro_hook_imx461_hcg(1,0,0,&ov));
    menu_gain=PRO_DUAL_GAIN_AUTO;
    capture(1);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
    first(1); raw[0]=4096; raw[1]=8192; capture(1);
    assert(raw[0]==4096 && raw[1]==5120 && !g_pro_lnd_dgo_state.armed);
    first(1); gfx_pro_lnd_dgo_set_ops(NULL); capture(1);
    assert(raw[0]==12000 && !g_pro_lnd_dgo_state.armed);
}

/* Every row of every filter against a wide reference: no sum may wrap, the gain never falls, and the
 * largest step of a full-height soft fade stays far below what an 8-bit JPEG can show. */
static void test_gnd_fade(void) {
    static const uint32_t heights[] = {4, 5, 7, 40, 100, 1000, 2160, 4096, 5832, 8736, 8749, 8754, 11648, 11662, 65535};
    static const uint32_t least[] = {0, 16384, 8192, 4096, 8192, 4096};
    for (uint32_t opt = 1; opt <= PRO_LIVE_GND_8_HARD; opt++)
        for (unsigned i = 0; i < sizeof heights / sizeof *heights; i++) {
            uint32_t h = heights[i], half = opt > PRO_LIVE_GND_8_SOFT ? h / 20 : h * 3 / 10;
            if (half < 2) half = 2;
            uint64_t lo = h / 2 > half ? h / 2 - half : 0, hi = h / 2 + half < h ? h / 2 + half : h - 1;
            uint32_t last = least[opt];
            assert(pro_live_gnd_gain_q15_for_row(0, h, opt) == last && pro_live_gnd_gain_q15_for_row(h - 1, h, opt) == 32768);
            for (uint32_t y = 0; y < h; y++) {
                uint64_t t = y <= lo ? 0 : y >= hi ? 4096 : ((y - lo) << 12) / (hi - lo);
                uint64_t s = t * t * (12288 - 2 * t), want = least[opt] + ((32768 - least[opt]) * (s >> 21) + 16384) / 32768;
                uint32_t gain = pro_live_gnd_gain_q15_for_row(y, h, opt);
                assert(gain >= last && gain <= 32768 && llabs((int64_t)gain - (int64_t)want) <= 1);
                if (h >= 8736 && h < 9000) assert((uint64_t)gain * 10000 <= (uint64_t)last * (opt > PRO_LIVE_GND_8_SOFT ? 10092 : 10013));
                last = gain;
            }
        }
}

/* Optional full-size map test (-DLND_FULL_FRAME). Starts two bytes before a
 * supersection boundary and checks every sample across all three windows. */
#ifdef LND_FULL_FRAME
static void *map_full(uint32_t win, uint32_t lo, uint32_t hi, uint32_t size, void *user) {
    static const uint32_t windows[] = {0x80000000u, 0x82000000u, 0xDB000000u};
    assert(maps < 3 && win == windows[maps++]);
    assert(hi == desc.pa_hi && lo >= desc.pa_lo);
    assert(lo - desc.pa_lo + size <= desc.pitch * desc.height);
    return (uint8_t *)user + (lo - desc.pa_lo);
}

static void test_full_frame(uint32_t pitch, uint32_t rows) {
    desc.pa_hi = 1;
    desc.pa_lo = 0x20FFFFFEu;
    desc.pitch = desc.width_bytes = pitch;
    desc.height = rows;
    uint32_t width = desc.pitch / 2u;
    uint16_t *pixels = malloc(desc.pitch * desc.height);
    assert(pixels);
    ProLndDgoOps ops = {.map_pa=map_full, .user=pixels};
    gfx_pro_lnd_dgo_set_ops(&ops);
    for (uint32_t opt = 1; opt <= PRO_LIVE_GND_8_HARD; opt++) {
        maps = 0;
        for (uint32_t i = 0; i < width * desc.height; i++) pixels[i] = 36864;
        assert(gfx_pro_lnd_dgo_arm_live_gnd(opt) == opt);
        capture(1);
        assert(maps == 3);
        for (uint32_t y = 0; y < desc.height; y++) {
            uint32_t expected = 4096 + pro_live_gnd_gain_q15_for_row(y, desc.height, opt);
            for (uint32_t x = 0; x < width; x++) assert(pixels[y * width + x] == expected);
        }
    }
    gfx_pro_lnd_dgo_set_ops(NULL);
    free(pixels);
}
#endif

/* Independent wide-integer reference covers the entire HCG code range.
 * Force residuals on either side of the motion veto and sub-black values. */
static void test_fusion(uint32_t ob, uint32_t sat, uint32_t gain) {
    static uint16_t low[65536], high[65536], expected[65536];
    uint32_t span=sat-ob, lo=span*3/4, hi=span*15/16;
    for (uint32_t h=0; h<=sat; h++) {
        high[h]=h;
        int64_t signed_signal=(int64_t)h-ob;
        int64_t mag=llabs(signed_signal);
        int64_t scaled=(mag*256+gain/2)/gain;
        int64_t normalized=ob + (signed_signal<0 ? -scaled : scaled);
        int64_t delta=(int64_t)(h%31u)-15;
        int64_t l=h%7u==0 ? sat : normalized+delta;
        low[h]=(uint16_t)l;
        if (signed_signal>=hi || llabs(l-normalized)*128 > (int64_t)((span+127)/128)*128)
            expected[h]=low[h];
        else if (signed_signal<=lo) expected[h]=(uint16_t)normalized;
        else {
            int64_t w=signed_signal-lo;
            expected[h]=(uint16_t)((normalized*(hi-lo-w)+l*w+(hi-lo)/2)/(hi-lo));
        }
    }
    ProSwDgoParams p={sat+1u,ob,sat,gain,0,0,0};
    pro_dgo_fuse_bayer16(low,high,high,&p);
    for (uint32_t i=0;i<=sat;i++) assert(high[i]==expected[i]);
    /* A moving edge should retain both sides of the LCG reference. */
    uint16_t l[4]={ob,ob+1000,ob,ob}, h[4]={ob+4000,ob,ob-4,ob+4};
    p.num_samples=4;
    p.ev_gain_q8=1024;
    pro_dgo_fuse_bayer16(l,h,h,&p);
    assert(h[0]==ob && h[1]==ob+1000 && h[2]==ob-1 && h[3]==ob+1);
}

static void test_shadow_noise_weights(void) {
    enum { N=16384, OB=1024 };
    static uint16_t low[N], high[N], result[N];
    ProSwDgoParams p={N,OB,16383,1024,0,0,0};
    uint32_t seed=42;
    for (unsigned i=0; i<N; i++) {
        seed=seed*1664525u+1013904223u;
        low[i]=OB+112+(seed>>27);
        seed=seed*1664525u+1013904223u;
        high[i]=OB+4*(112+(seed>>27));
    }
    assert(!pro_dgo_shadow_weight(low,high,0,&p));
    assert(!pro_dgo_shadow_weight(low,high,127,&p));
    p.lcg_weight_q8=pro_dgo_shadow_weight(low,high,128,&p);
    assert(p.lcg_weight_q8==128);
    pro_dgo_fuse_bayer16(low,high,result,&p);
    for (unsigned i=0; i<N; i++) {
        assert(result[i]==(low[i]+OB+(high[i]-OB)/4+1)/2);
        high[i]=OB+4*(low[i]-OB);
    }
    assert(!pro_dgo_shadow_weight(low,high,128,&p));
    for (unsigned i=0; i<N; i++) high[i]+=4*512;
    assert(!pro_dgo_shadow_weight(low,high,128,&p));
}

static void test_nd_reference(void) {
    uint32_t seed=123;
    for (uint32_t count=2;count<=64;count*=2) {
        uint32_t total[16]={0};
        frame.sequence_id++;
        frame.count=count; frame.gain_q8=256; frame.hcg=0;
        assert(gfx_pro_lnd_dgo_arm_live_nd(count)==count);
        for (frame.index=0;frame.index<count;frame.index++) {
            for (unsigned i=0;i<16;i++) {
                seed=seed*1664525u+1013904223u;
                raw[i]=i==0 ? 65535 : seed>>16;
                total[i]+=raw[i];
            }
            capture(1);
        }
        for (unsigned i=0;i<16;i++) assert(raw[i]==(total[i]+count/2)/count);
        assert(!gfx_pro_lnd_dgo_active_mode());
    }
    frame.count=2;
}

static void test_id_wrap(ProLndDgoOps ops) {
    gfx_pro_lnd_dgo_set_ops(&ops);
    frame.sequence_id=UINT32_MAX-1u;
    first(0);
    capture(1);
    assert(raw[0]==9000);
    frame.sequence_id=0;
    first(0);
    capture(1);
    assert(raw[0]==9000);
    for (unsigned i=0; i<2; i++) {
        frame.sequence_id=i ? UINT32_MAX : 1u;
        frame.index=0;
        assert(gfx_pro_lnd_dgo_arm_live_nd(2));
        capture(1);
        assert(!gfx_pro_lnd_dgo_active_mode());
    }
    frame.sequence_id=1u;
    first(0);
    gfx_pro_lnd_dgo_cancel_sequence();
    frame.index=0;
    assert(gfx_pro_lnd_dgo_arm_live_nd(2));
    capture(1);
    assert(!gfx_pro_lnd_dgo_active_mode());
}

static unsigned requests, releases, prior_shutter, reject, fail_es;
static uint32_t reserve(uint32_t mode, uint32_t count, uint32_t gain, void *user) {
    (void)user;
    if (reject) return 0;
    assert(requests == releases && count == 2);
    prior_shutter = shutter;
    if (mode == PRO_LND_DGO_MODE_SW_DGO) {
        assert(gain == 1024);
        if (!fail_es) shutter = PRO_LND_PURE_ES;
    } else {
        assert(mode == PRO_LND_DGO_MODE_LIVE_ND && !gain);
    }
    if (cancel_during_reserve) gfx_pro_lnd_dgo_cancel_sequence();
    if (check_manual_gain) check_gain_blocked();
    return ++requests;
}
static void release(uint32_t id, void *user) {
    (void)user;
    assert(!inside_provider);
    if (check_manual_gain) check_gain_blocked();
    assert(id == requests && requests == releases + 1);
    shutter = prior_shutter;
    ++releases;
}

#ifdef LND_THREAD_TEST
static void *capture_worker(void *arg) {
    (void)arg;
    capture(1);
    return NULL;
}

/* Force the replacement race without relying on scheduler timing. */
static void test_concurrent_replace(ProLndDgoOps ops) {
    pthread_t worker;
    gfx_pro_lnd_dgo_set_ops(&ops);
    frame.sequence_id=requests;
    first(1);
    stage=1;
    assert(pthread_create(&worker,NULL,capture_worker,NULL)==0);
    pthread_mutex_lock(&mutex);
    while (stage!=2) pthread_cond_wait(&stage_changed,&mutex);
    assert(gfx_pro_lnd_dgo_try_set_ops(NULL));
    assert(!gfx_pro_lnd_dgo_try_set_ops(&ops));
    assert(!gfx_pro_lnd_dgo_active_mode() && shutter==3 && requests==releases+1);
    stage=3;
    pthread_cond_signal(&stage_changed);
    pthread_mutex_unlock(&mutex);
    assert(pthread_join(worker,NULL)==0);
    assert(!gfx_pro_lnd_dgo_has_sequence() && shutter==1 && requests==releases);
    assert(raw[0]==12000);
}
#endif

static void test_reservations(ProLndDgoOps ops) {
    shutter = 1;
    ops.reserve = reserve;
    gfx_pro_lnd_dgo_set_ops(&ops);
    assert(!gfx_pro_lnd_dgo_has_sequence());
    ops.release = release;
    gfx_pro_lnd_dgo_set_ops(&ops);
    assert(gfx_pro_lnd_dgo_can_arm_sw_dgo() && !requests);
    reject = 1;
    assert(!gfx_pro_lnd_dgo_arm_sw_dgo(1024,0) && !requests);
    reject = 0;
    fail_es = 1;
    assert(!gfx_pro_lnd_dgo_arm_sw_dgo(1024,0) && releases == 1 && shutter == 1);
    fail_es = 0;
    assert(gfx_pro_lnd_dgo_arm_sw_dgo(1024,0) && shutter == 3);
    gfx_pro_lnd_dgo_cancel_sequence();
    gfx_pro_lnd_dgo_cancel_sequence();
    assert(releases == 2 && shutter == 1);
    frame = (ProLndFrame){.sequence_id=requests, .count=2, .raw=raw, .raw_samples=16,
        .scratch=scratch, .scratch_words=16, .exposure_id=9, .shutter_mode=3};
    first(1);
    assert(shutter == 3);
    capture(1);
    assert(releases == 3 && shutter == 1);
    assert(gfx_pro_lnd_dgo_arm_live_nd(2));
    frame.index=0;
    frame.hcg=0;
    frame.gain_q8=256;
    capture(1); /* Stale first shot from the preceding reservation. */
    assert(releases == 4 && !gfx_pro_lnd_dgo_active_mode());
    assert(gfx_pro_lnd_dgo_arm_sw_dgo(1024,0) && shutter == 3);
    gfx_pro_lnd_dgo_set_ops(NULL);
    assert(releases == 5 && shutter == 1);
    ops.clean_dcache=clean;
    gfx_pro_lnd_dgo_set_ops(&ops);
    cancel_during_reserve=1;
    assert(!gfx_pro_lnd_dgo_arm_sw_dgo(1024,0));
    assert(releases==6 && shutter==1 && !gfx_pro_lnd_dgo_active_mode());
    cancel_during_reserve=0;
    check_manual_gain=1;
    frame.sequence_id=requests;
    first(1);
    cancel_during_clean=1;
    capture(1);
    cancel_during_clean=check_manual_gain=0;
    assert(releases==7 && shutter==1 && !gfx_pro_lnd_dgo_active_mode());
    first(1);
    cancel_during_callback=1;
    capture(1);
    cancel_during_callback=0;
    assert(releases==8 && shutter==1 && raw[0]==12000);
    first(1);
    reenter_during_callback=1;
    capture(1);
    reenter_during_callback=0;
    assert(releases==9 && shutter==1 && raw[0]==12000);
    first(1);
    replace_during_callback=1;
    capture(1);
    replace_during_callback=0;
    assert(releases==10 && shutter==1 && raw[0]==12000);
    assert(!gfx_pro_lnd_dgo_has_sequence());
    gfx_pro_lnd_dgo_set_ops(&ops);
    first(1);
    gfx_pro_lnd_dgo_init();
    assert(releases==11 && shutter==1 && !gfx_pro_lnd_dgo_has_sequence());
#ifdef LND_THREAD_TEST
    test_concurrent_replace(ops);
#endif
}

int main(void) {
    ProLndDgoOps ops={.map_pa=map, .unmap_va=unmap};
    gfx_pro_lnd_dgo_init();
    gfx_pro_lnd_dgo_set_ops(&ops);
    assert(!gfx_pro_lnd_dgo_has_sequence());
    assert(!gfx_pro_lnd_dgo_arm_live_nd(2));
    assert(!gfx_pro_lnd_dgo_arm_sw_dgo(1024,0));
    raw[0]=6000; capture(1);
    raw[0]=12000; capture(1);
    assert(raw[0]==12000 && !maps);
    test_gnd();
    test_gnd_fade();
    ops.sequence_frame=provide;
    gfx_pro_lnd_dgo_set_ops(&ops);
    assert(gfx_pro_lnd_dgo_has_sequence());
    assert(!gfx_pro_lnd_dgo_can_arm_sw_dgo());
    ops.shutter_mode=read_shutter;
    gfx_pro_lnd_dgo_set_ops(&ops);
    test_fusion(1024,16383,1024);
    test_fusion(4096,65535,1024);
    test_fusion(4096,65535,857);
    test_shadow_noise_weights();
    test_nd_reference();
    test_sequences();
    test_id_wrap(ops);
    test_reservations(ops);
#ifdef LND_FULL_FRAME
    test_full_frame(PRO_LND_MAX_PITCH, PRO_LND_MAX_ROWS);
    test_full_frame(23616, 8754); /* GFX100S 2.13 measured LSRAW input */
#endif
    puts("Live GND, ND and DGO capture tests passed");
}

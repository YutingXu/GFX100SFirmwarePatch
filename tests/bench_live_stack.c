/* SPDX-License-Identifier: GPL-2.0-only */
/* Offline CPU kernel benchmark. No sensor, MMU, storage or firmware timings.
 * cc -O3 -std=c11 -Ipayload/src tests/bench_live_stack.c \
 *    payload/src/pro_live_nd_dgo_hook.c -lm -o /tmp/bench_live_stack && /tmp/bench_live_stack */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "pro_live_nd_dgo_hook.h"

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static const unsigned n = PRO_IMX461_FULL_SAMPLES;
static uint16_t *raw;
static uint32_t *acc;
static ProLndFrame frame;
static const uint8_t job[0x1000];
static ProRawBufDesc desc = {.pa_lo=0x20000000,.pitch=PRO_IMX461_FULL_W*2,
    .width_bytes=PRO_IMX461_FULL_W*2,.height=PRO_IMX461_FULL_H};

static uint32_t provide(const void *ctx, const ProRawBufDesc *d, uint32_t mode,
                        ProLndFrame *out, void *user) {
    (void)ctx; (void)d; (void)mode; (void)user;
    *out = frame;
    return 1;
}

static uint32_t rng = 42;
static int noise(void) {
    rng = rng * 1664525u + 1013904223u;
    return (int)(rng >> 25) - 64;
}

static void nd(unsigned count) {
    double elapsed = 0, sum = 0, base = 0, final = 0;
    uint32_t reference[1024]={0};
    frame.sequence_id++;
    frame.count=count;
    assert(gfx_pro_lnd_dgo_arm_live_nd(count)==count);
    for (unsigned k=0; k<count; k++) {
        /* Reproducible black + flat noisy patch and moving bright bar. */
        for (unsigned i=0; i<n; i++) raw[i] = 16000 + noise();
        for (unsigned x=0; x<64; x++) raw[x] = (x == k ? 65535 : 4096);
        raw[64] = 65535;
        if (!k) for (unsigned i=65; i<n; i++) base += pow((double)raw[i]-15999.5, 2);
        for (unsigned i=0;i<1024;i++) reference[i]+=raw[i*99181u];
        frame.index=k;
        double t = now();
        assert(gfx_pro_hook_recbf_compress_raw(job,1,&desc)==0);
        double cost=now()-t;
        if (k+1==count) final=cost;
        else elapsed+=cost;
    }
    assert(!gfx_pro_lnd_dgo_active_mode());
    assert(raw[64]==65535 && acc[64]==(count-1u)*65535u);
    for (unsigned i=0;i<1024;i++) assert(raw[i*99181u]==(reference[i]+count/2)/count);
    for (unsigned x=0; x<64; x++)
        assert(raw[x]==4096+(x<count ? (61439u+count/2)/count : 0));
    for (unsigned i=65; i<n; i++) {
        sum += pow((double)raw[i]-15999.5, 2);
    }
    double snr=10*log10(base/sum);
    assert(fabs(snr-10*log10(count))<0.15);
    printf("ND%u  %.2f ms/frame accumulation  %.2f ms last frame  %.2f ms total  %.2f dB noise reduction\n",
           count,elapsed*1000/(count-1),final*1000,(elapsed+final)*1000,snr);
}

static void dgo(unsigned ob, unsigned sat) {
    uint16_t *lcg=malloc(n*sizeof(uint16_t));
    assert(lcg);
    unsigned span=sat-ob;
    for (unsigned i=0; i<n; i++) {
        unsigned v=i%(span+1);
        lcg[i]=ob+v;
        raw[i]=(4*v>span ? sat : ob+4*v);
    }
    ProSwDgoParams p={n,ob,sat,1024,0,0,0};
    double t=now();
    pro_dgo_fuse_bayer16(lcg,raw,raw,&p);
    double elapsed=now()-t;
    for (unsigned i=0;i<n;i++) assert(raw[i]==lcg[i]);
    printf("DGO %u-bit  %.2f ms fusion  exact clipped ramp\n",sat==65535?16:14,elapsed*1000);
    free(lcg);
}

int main(void) {
    printf("host only %u x %u (%u samples)\n",PRO_IMX461_FULL_W,PRO_IMX461_FULL_H,n);
    raw=malloc(n*sizeof(uint16_t)); acc=malloc(n*sizeof(uint32_t));
    assert(raw && acc);
    ProLndDgoOps ops={.sequence_frame=provide};
    gfx_pro_lnd_dgo_set_ops(&ops);
    frame=(ProLndFrame){.raw=raw,.raw_samples=n,.scratch=acc,.scratch_words=n,
                        .gain_q8=256,.exposure_id=1};
    for (unsigned i=0;i<n;i++) ((volatile uint32_t *)acc)[i]=0; /* exclude page faults */
    nd(2); nd(8); nd(64);
    free(acc);
    dgo(1024,16383); dgo(4096,65535);
    free(raw);
}

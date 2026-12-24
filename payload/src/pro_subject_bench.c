/* SPDX-License-Identifier: GPL-2.0-only
 * Timing test for the subject networks. Only in test twins built with --subject-bench.
 *
 * Starts when SUBJECT HOLD is set to TIME and runs in the face task, where the real
 * detector runs, in the same slices, while SUBJECT DETECTION is stock. It measures time
 * only: the weights are read from stock code, because the arithmetic takes equally long
 * for any values. It writes to the idle detector buffer and to its record, nothing else. */
#include "pro_subject.h"
#include "pro_af_options.h"
#include "pro_hil_bridge.h"
#include "pro_soft_sleep.h"

#define REG16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
enum { TIME = 2, SMALL_RUNS = 21, LARGE_RUNS = 5, SLICE_US = 24000, LIMIT_MS = 30000, GAP_MS = 500, REPEATS = 5 };
enum { ST_IDLE, ST_RUN, ST_DONE, ST_STOPPED, ST_TIMER, ST_LIMIT, ST_CHANGED };
#define WEIGHTS  0x01300000u              /* stock code, read only */
#define WEIGHT_BYTES 0x00120000u          /* read in five parts, like the larger model's 1.1 MB */

/* The detector's layers (8.8 million multiply-adds), and a wide list that takes 14.6 million a round:
 * five rounds match the 69.8 million of the 128-pixel Animal model, which does not fit this memory. */
typedef struct { SnnHeader h; int32_t first[664]; } TimeNet;       /* the first block reads its weights behind the header */
static const TimeNet k_net[2] = {
    {.h = {.magic = 0x32435347u, .version = 2, .width = SNN_W, .height = SNN_H, .stem = 16, .blocks = 9, .outputs = 8, .classes = 4,
     .layer = {{24,3,2},{24,3,1},{24,3,1},{80,3,2},{80,5,1},{80,3,1},{80,5,1},{80,3,1},{96,5,1}}}},
    {.h = {.magic = 0x32435347u, .version = 2, .width = SNN_W, .height = SNN_H, .stem = 16, .blocks = 12, .outputs = 8, .classes = 4,
     .layer = {{24,3,2},{24,3,1},{24,3,1},{96,3,2},{96,3,1},{96,3,1},{96,3,1},{96,3,1},{96,3,1},{96,3,1},{96,3,1},{96,3,1}}}}};
uint32_t g_pro_subject_bench[16];
static uint32_t s_us[SMALL_RUNS], s_start, s_last, s_took;
static uint8_t s_armed, s_net, s_run, s_part, s_open;

static void record(uint32_t state) {
    uint32_t *b = g_pro_subject_bench, n = s_run;
    b[1]++;                                          /* odd: being written */
    __asm__ volatile("dmb sy" ::: "memory");
    b[0] = 0x48434E42u; b[2] = state; b[14] = 1000000u;
    b[3] = s_net ? SMALL_RUNS | n << 16 : n;
    for (uint32_t i = 1; i < n; ++i) for (uint32_t j = i; j && s_us[j - 1] > s_us[j]; --j) { uint32_t t = s_us[j]; s_us[j] = s_us[j - 1]; s_us[j - 1] = t; }
    if (n) { b[4 + 4*s_net + 1] = s_us[n/2]; b[4 + 4*s_net + 2] = s_us[n - 1]; }
    __asm__ volatile("dmb sy" ::: "memory");
    b[1]++;
}
static void stop(uint32_t state) { record(state); s_armed = 2; }
static uint32_t sum_of(const SnnWork *w) {           /* checksum of the raw answers */
    uint32_t h = 2166136261u;
    for (uint32_t k = 0; k < SNN_CLASSES; ++k) for (uint32_t i = 0; i < SNN_CELLS; ++i) h = (h ^ (uint32_t)w->raw[k][i])*16777619u;
    return h ? h : 1;
}

/* Called once per stock face pass while SUBJECT DETECTION is stock. */
void gfx_subject_bench(SnnWork *w) {
    uint32_t now = REG32(PRO_HIL_HW_TICK10MS_ADDR)*10u, scr = REG16(PRO_SS_FW_LAST_SCR_NO_ADDR);
    if (pro_af_option(AFOPT_SUBJ_HOLD) != TIME) { if (s_armed == 1) stop(ST_STOPPED); s_armed = 0; return; }
    if (s_armed == 2) return;
    if (!s_armed) {
        for (uint32_t i = 0; i < 16; ++i) if (i != 1) g_pro_subject_bench[i] = 0;
        g_pro_subject_bench[12] = (uint32_t)(uintptr_t)w; g_pro_subject_bench[13] = sizeof *w;
        s_armed = 1; s_net = s_run = s_part = s_open = 0; s_start = s_last = now;
        record(ST_RUN);
    }
    if (now - s_last > GAP_MS || scr == PRO_SS_SCR_MOVIE_REC || scr == PRO_HIL_SCR_S1 || scr == PRO_HIL_SCR_S1_ALT) { stop(ST_STOPPED); return; }
    if (now - s_start > LIMIT_MS) { stop(ST_LIMIT); return; }
    s_last = now;
    uint32_t t0 = (uint32_t)gfx_pro_hil_hw_now_us(), t = t0;
    for (uint32_t steps = 0; steps < 64u && t - t0 < SLICE_US; ++steps) {
        const uint32_t from = t;
        if (!s_open) {
            for (uint32_t i = 0; i < SNN_W*SNN_H; ++i) w->luma[i] = (uint8_t)(i*37u + (i >> 8)*11u);
            gfx_snn_begin(k_net + s_net, w);
            if (!s_part) s_took = 0;
            s_open = 1;
        }
        const int done = gfx_snn_step(k_net + s_net, w);
        if (w->block == 1 && !w->y) w->p = (const int32_t *)(uintptr_t)(WEIGHTS + s_part*(WEIGHT_BYTES/REPEATS));
        t = (uint32_t)gfx_pro_hil_hw_now_us();
        s_took += t - from;
        if (!done) continue;
        s_open = 0;
        if (++s_part < (s_net ? REPEATS : 1)) continue;
        s_part = 0;
        uint32_t *sum = g_pro_subject_bench + 7 + 4*s_net, now_sum = sum_of(w);
        if (*sum && *sum != now_sum) { stop(ST_CHANGED); return; }
        *sum = now_sum;
        if (!s_took) { stop(ST_TIMER); return; }
        s_us[s_run++] = s_took;
        if (s_run < (s_net ? LARGE_RUNS : SMALL_RUNS)) { record(ST_RUN); continue; }
        if (s_net) { stop(ST_DONE); return; }
        record(ST_RUN);
        s_net = 1; s_run = 0;
        record(ST_RUN);
    }
}

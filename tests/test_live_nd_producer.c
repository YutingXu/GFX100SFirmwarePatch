/* SPDX-License-Identifier: GPL-2.0-only
 * Host tests for the opt-in ND capture-task adapter. No camera I/O. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pro_live_nd_dgo_hook.h"

enum { PITCH = 26, HEIGHT = 7, N = PITCH/2 * HEIGHT };
typedef struct {
    uint8_t prefix[0x38];
    ProRawBufDesc input;
    uint8_t rest[0xc88];
} Job;
_Static_assert(offsetof(Job, input) == 0x38, "stock RAW descriptor offset");
static Job job, other;
static uint16_t raw[N+2];
static uint32_t scratch[N+2];
static uint32_t serial, requests, releases, cleans, reason, words, held;
static uint32_t drive = 41, saved, reserved_drive, clean_while_held, override_words;
static enum { NORMAL, REJECT, BAD_SCRATCH, SHORT, CANCEL_IN_RESERVE,
              DUPLICATE_SERIAL, CANCEL_IN_CLEAN, REPLACE_IN_CLEAN } scenario;
static ProLiveNdTicket ticket;

static uint32_t reserve(uint32_t count, ProLiveNdLease *lease, void *ctx) {
    assert(ctx == &job && !held && releases == requests);
    if (scenario == REJECT) return 0;
    ++requests;
    saved = drive;
    drive = reserved_drive = count;
    words = override_words ? override_words : gfx_pro_live_nd_scratch_words(PITCH, HEIGHT, count);
    assert(words && words <= N);
    lease->pitch = PITCH;
    lease->height = HEIGHT;
    lease->scratch = scenario == BAD_SCRATCH ? (uint32_t *)(UINTPTR_MAX-3u) : scratch;
    lease->scratch_words = words - (scenario == SHORT);
    scratch[words] = 0xabcdeff0;
    raw[N+1] = 0xa55a;
    if (scenario == CANCEL_IN_RESERVE) gfx_pro_lnd_dgo_cancel_sequence();
    clean_while_held = reason = 0;
    held = scenario == DUPLICATE_SERIAL ? serial : ++serial;
    return held;
}

static void release(uint32_t id, uint32_t result, void *ctx) {
    assert(ctx == &job && id && id == held && requests == releases+1);
    assert(clean_while_held == (result == PRO_ND_COMPLETE));
    assert(!gfx_pro_lnd_dgo_active_mode());
    /* Only restore the setting our simulated task still owns. */
    if (drive == reserved_drive) drive = saved;
    reason = result;
    held = 0;
    ++releases;
}

static void clean(const void *ptr, uint32_t size, void *ctx) {
    assert(ctx == &job && ptr == raw+1 && size == 2*N && held && !clean_while_held);
    ++cleans;
    ++clean_while_held;
    if (scenario == CANCEL_IN_CLEAN) gfx_pro_lnd_dgo_cancel_sequence();
    if (scenario == REPLACE_IN_CLEAN) {
        assert(gfx_pro_lnd_dgo_try_set_ops(NULL));
        assert(held && requests == releases+1);
    }
}
static const ProLiveNdProducer producer = {reserve, release, clean, &job};

static void begin(unsigned count) {
    assert(gfx_pro_lnd_dgo_arm_live_nd(count) == count && held);
    assert(g_pro_live_nd_trace.result == PRO_ND_RESERVED && drive == count);
    job.input = (ProRawBufDesc){.pitch=PITCH, .width_bytes=PITCH, .height=HEIGHT,
                                 .pa_lo=0x20000000, .pa_hi=1};
    other = job;
    ticket = (ProLiveNdTicket){.job=&job, .raw=raw+1, .raw_samples=N, .pa_lo=job.input.pa_lo,
            .pa_hi=job.input.pa_hi, .sequence_id=held, .count=count, .exposure_id=77,
            .gain_q8=256, .is_16b=1};
}

static void capture(const Job *j, const ProRawBufDesc *d) {
    assert(!gfx_pro_hook_recbf_compress_raw(j, 1, d));
    assert(raw[N+1] == 0xa55a && scratch[words] == 0xabcdeff0);
    assert(!g_pro_lnd_dgo_state.busy && !g_pro_lnd_dgo_state.last_swallow_cnt);
    assert(g_pro_live_nd_trace.sequence && !(g_pro_live_nd_trace.sequence & 1));
}

static void check_mean(unsigned count) {
    uint32_t sums[N] = {0}, seed = 0x98761234, old_cleans = cleans;
    uint16_t previous[N];
    begin(count);
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned j = 0; j < N; ++j) {
            seed = seed*1664525u+1013904223u;
            raw[j+1] = j == 0 ? 65535 : j == 1 ? (i & 1) : seed >> 16;
            sums[j] += raw[j+1];
            previous[j] = raw[j+1];
        }
        ticket.index = i;
        assert(gfx_pro_live_nd_publish(&ticket));
        ticket.index = 999; /* The adapter must own a copy. */
        capture(&job, &job.input);
        if (i+1 < count) {
            assert(held && cleans == old_cleans && !memcmp(raw+1, previous, sizeof previous));
        } else {
            for (unsigned j = 0; j < N; ++j) assert(raw[j+1] == (sums[j]+count/2)/count);
        }
    }
    assert(reason == PRO_ND_COMPLETE && cleans == old_cleans+1 && !held && drive == 41);
    assert(g_pro_live_nd_trace.accepted == count && g_pro_live_nd_trace.releases == releases);
    assert(!gfx_pro_live_nd_publish(&ticket));
}

static void bad_jobs(void) {
    for (unsigned fault = 0; fault < 17; ++fault) {
        begin(2);
        memset(raw+1, 0x11, N*2);
        assert(gfx_pro_live_nd_publish(&ticket));
        capture(&job, &job.input);
        assert(held && g_pro_live_nd_trace.accepted == 1);
        memset(raw+1, 0x88, N*2);
        ticket.index = 1;
        const Job *j = &job;
        const ProRawBufDesc *d = &job.input;
        switch (fault) {
        case 0: ticket.sequence_id++; break;
        case 1: ticket.index = 0; break;
        case 2: ticket.count *= 2; break;
        case 3: ticket.exposure_id++; break;
        case 4: ticket.gain_q8++; break;
        case 5: ticket.is_16b = 0; break;
        case 6: ticket.hcg = 1; break;
        case 7: ticket.raw_samples--; break;
        case 8: ticket.raw = (uint16_t *)(void *)scratch; break;
        case 9: ticket.raw = (uint16_t *)(UINTPTR_MAX-1u); break;
        case 10: ticket.pa_hi = 2; break;
        case 11: j = &other; d = &other.input; break;
        case 12: d = &other.input; break;
        case 13: job.input.pitch = job.input.width_bytes = PITCH-2; break;
        case 14: job.input.height--; break;
        case 15: job.input.pa_hi = 16; break;
        case 16: job.input.width_bytes -= 2; break;
        }
        assert(gfx_pro_live_nd_publish(&ticket) == (fault > 2));
        capture(j, d);
        assert(!held && !clean_while_held && releases == requests && drive == 41);
        for (unsigned k = 1; k <= N; ++k) assert(raw[k] == 0x8888);
        assert(reason == PRO_ND_BAD_TICKET || reason == PRO_ND_BAD_DESCRIPTOR || reason == PRO_ND_BAD_FRAME);
    }
}

int main(void) {
    gfx_pro_lnd_dgo_init();
    assert(!gfx_pro_lnd_dgo_arm_live_nd(2));
    assert(g_pro_live_nd_trace.result == PRO_ND_NO_PRODUCER);
    assert(!gfx_pro_live_nd_scratch_words(23616, 8753, 2));
    assert(!gfx_pro_live_nd_scratch_words(23616, 8754, 3));
    assert(!gfx_pro_live_nd_scratch_words(0xfffffffe, 8754, 8));
    assert(gfx_pro_live_nd_scratch_words(23616, 8754, 2) == 51683616);
    assert(gfx_pro_live_nd_scratch_words(23616, 8754, 64) == 77525424);
    ProLiveNdProducer invalid = producer;
    invalid.clean = NULL;
    assert(!gfx_pro_live_nd_bind(NULL) && !gfx_pro_live_nd_bind(&invalid));
    assert(!gfx_pro_lnd_dgo_has_sequence() && gfx_pro_live_nd_bind(&producer));
    assert(gfx_pro_lnd_dgo_has_sequence() && !gfx_pro_lnd_dgo_can_arm_sw_dgo());
    assert(!gfx_pro_live_nd_publish_stock(NULL, NULL));
    scenario = REJECT;
    assert(!gfx_pro_lnd_dgo_arm_live_nd(8) && !requests && !releases && drive == 41);
    for (scenario = BAD_SCRATCH; scenario <= CANCEL_IN_RESERVE; ++scenario) {
        unsigned old = releases;
        assert(!gfx_pro_lnd_dgo_arm_live_nd(8) && releases == old+1 && !held && drive == 41);
        assert(reason == (scenario == CANCEL_IN_RESERVE ? PRO_ND_CANCELLED : PRO_ND_BAD_LEASE));
    }
    scenario = NORMAL;
    /* A host has no camera allocation table. Neither missing nor synthetic
     * evidence can turn a host pointer into an approved stock mapping. */
    ProLiveNdStockProof proof = {37, 17, 211, 19, 42, 43, 0x70000000, 1};
    begin(2);
    assert(!gfx_pro_live_nd_publish_stock(&ticket, NULL));
    assert(reason == PRO_ND_BAD_TICKET && !held && requests == releases);
    begin(2);
    assert(!gfx_pro_live_nd_publish_stock(&ticket, &proof));
    assert(reason == PRO_ND_BAD_RAW_MAP && !held && requests == releases);
    for (unsigned count = 2; count <= 64; count *= 2) check_mean(count);
    override_words = N;
    check_mean(8);
    override_words = 0;
    scenario = DUPLICATE_SERIAL;
    assert(!gfx_pro_lnd_dgo_arm_live_nd(8) && !held && drive == 41);
    scenario = NORMAL;
    bad_jobs();
    begin(64);
    drive = 55; /* New independent setting must survive cancellation. */
    gfx_pro_lnd_dgo_cancel_sequence();
    gfx_pro_lnd_dgo_cancel_sequence();
    assert(drive == 55 && requests == releases && reason == PRO_ND_CANCELLED);
    drive = 41;
    scenario = CANCEL_IN_CLEAN;
    check_mean(2);
    scenario = REPLACE_IN_CLEAN;
    check_mean(8);
    assert(!gfx_pro_lnd_dgo_has_sequence() && requests == releases);
    assert(gfx_pro_live_nd_bind(&producer));
    scenario = NORMAL;
    begin(8);
    assert(gfx_pro_live_nd_publish(&ticket));
    gfx_pro_lnd_dgo_init();
    assert(!held && requests == releases && drive == 41 && !gfx_pro_lnd_dgo_has_sequence());
    printf("ND producer passed. %u reservations and releases, %u complete merges.\n", requests, cleans);
    return 0;
}

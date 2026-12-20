/* SPDX-License-Identifier: GPL-3.0-only */
#include "pro_af_worker.h"
#include <assert.h>
#include <string.h>

static AfStream stream;
static AfWorker worker;
static uint8_t y[AF_LUMA_BYTES];
static AfInput tick = {0, 3, 2048, 2048, 0};
static AfDisplay out;

static void step(uint32_t ms, uint32_t ticket, uint32_t source) {
    AfReply reply = { .ticket=ticket, .result={ .ms=source, .mode=tick.mode, .count=1,
        .boxes={{2048, 2048, 1100, 1100, 990}} } };
    tick.ms = ms;
    gfx_af_stream_step(&stream, &tick, y, ticket ? &reply : NULL, &out);
}

static void timing(void) {
    step(0,0,0);
    assert(out.request == 1 && !out.visible);
    step(40,1,2);
    assert(out.ignored && !out.received);
    step(80,1,0);
    assert(out.received == 1 && !out.visible);
    step(120,0,0);
    assert(out.request == 2);
    step(160,0,0);
    step(200,2,120);
    assert(out.received == 2 && out.visible && out.age_ms == 80 && out.shifts == 2);
    step(240,0,0);
    assert(out.request == 3 && out.visible && out.shifts == 1 && out.age_ms == 120);
    step(280,2,120);
    assert(out.ignored && out.visible && out.age_ms == 160);
    step(301,0,0);
    assert(!out.visible);
    step(321,3,240);
    assert(out.expired == 3 && out.ignored && !out.visible);
    step(360,0,0);
    assert(out.request == 4);
    tick.mode = 4;
    step(400,4,360);
    assert(out.ignored && out.request == 5 && !out.visible);
    tick.reselect = 1;
    step(440,5,400);
    assert(out.ignored && out.request == 6 && !out.visible);
    tick.reselect = 0;
    step(440,6,440);
    assert(out.ignored && !out.received);
    tick.mode = 2;
    step(480,6,440);
    assert(!stream.active && !out.visible && !out.request);
    tick.mode = 3;
    step(UINT32_MAX-79,0,0);
    step(0,7,UINT32_MAX-79);
    assert(out.received == 7);
    step(40,0,0);
    assert(out.request == 8);
    for (int i=1; i<=AF_HISTORY; ++i) step(40+i,0,0);
    assert(out.expired == 8 && !out.visible);
}

static void bind_modes(void) {
    static uint32_t blob[PRO_SUBJ_MODEL_EXACT_BYTES/4];
    uint8_t *bytes = (uint8_t *)blob;
    /* Only the header changes per mode. The zero filters never fire. */
    const uint8_t shape[] = {96,0,96,0,6,6,1,5,8,16,32,48,64,64,24,45};
    blob[0] = PRO_SUBJ_MODEL_MAGIC;
    blob[1] = 1;
    blob[2] = sizeof(blob);
    memcpy(bytes+16, shape, sizeof(shape));
    AfReply reply;
    for (unsigned mode=3; mode<=5; ++mode) {
        blob[offsetof(ProSubjModelHeader, flags)/sizeof(uint32_t)] = mode;
        blob[3] = gfx_pro_subject_cnn_crc32(bytes+16, sizeof(blob)-16);
        assert(gfx_af_bind(&worker, mode, bytes, sizeof(blob)));
        tick.mode = mode;
        bytes[100] = 1;
        assert(((uint8_t *)worker.model)[100] == 0);
        assert(gfx_af_recognize(&worker, &tick, 99, y, &reply));
        assert(reply.ticket == 99 && reply.result.count == 0);
        assert(!gfx_af_bind(&worker, mode, bytes, sizeof(blob)));
        assert(!gfx_af_recognize(&worker, &tick, 99, y, &reply));
        assert(!reply.ticket);
        bytes[100] = 0;
        assert(!gfx_af_bind(&worker, mode == 3 ? 4 : 3, bytes, sizeof(blob)));
    }
}
int main(void) { timing(); bind_modes(); }

/* SPDX-License-Identifier: GPL-3.0-only
 * Standalone simulator entry. Run each clip in a fresh zeroed arena.
 * Model inference is synchronous here. Delay the reply by two 40 ms frames to
 * exercise the same estimated latency as the host replay.
 */
#include "pro_af_worker.h"

typedef struct {
    AfStream stream;
    AfWorker worker;
    AfReply pending;
} Scratch;

typedef struct {
    AfInput tick;
    uint8_t luma[AF_LUMA_BYTES], y96[96*96];
} Sample;

int replay(Scratch *s, const Sample *frames, AfDisplay *outputs,
           const uint8_t *model, unsigned count) {
    if (!count || !gfx_af_bind(&s->worker, frames[0].tick.mode, model, PRO_SUBJ_MODEL_EXACT_BYTES))
        return 1;
    for (unsigned i = 0; i < count; ++i) {
        const Sample *frame = frames+i;
        int ready = s->pending.ticket && frame->tick.ms-s->pending.result.ms >= 80;
        gfx_af_stream_step(&s->stream, &frame->tick, frame->luma,
                           ready ? &s->pending : 0, outputs+i);
        if (ready) s->pending.ticket = 0;
        if (outputs[i].request && !gfx_af_recognize(&s->worker, &frame->tick,
            outputs[i].request, frame->y96, &s->pending)) return 2;
    }
    return 0;
}

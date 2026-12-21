/* SPDX-License-Identifier: GPL-3.0-only */
#include "pro_af_stream.h"

uint32_t gfx_af_stream_bytes(void) { return sizeof(AfStream); }

static void cancel(AfStream *s) {
    s->active = s->ticket = s->visible = s->steps = 0;
    s->track.active = s->track.hits = 0;
}

static unsigned advance(unsigned index) {
    return index+1 == AF_HISTORY ? 0 : index+1;
}

static void propagate(AfStream *s, unsigned start, AfDisplay *out) {
    for (unsigned i = start; i != s->index; i = advance(i)) {
        ++out->shifts;
        if (gfx_af_shift(s->history[i], s->history[advance(i)], &s->marker))
            ++out->applied;
    }
}

void gfx_af_stream_step(AfStream *s, const AfInput *in, const uint8_t *luma,
                        const AfReply *reply, AfDisplay *out) {
    if (!out) return;
    out->request = out->received = out->expired = out->ignored = 0;
    out->visible = out->age_ms = out->shifts = out->applied = 0;
    out->marker = (AfBox){0, 0, 0, 0, 0};
    if (!s) return;
    if (!in || !luma || in->mode < 3 || in->mode > 5 ||
        (unsigned)in->ax >= 4096 || (unsigned)in->ay >= 4096) {
        cancel(s);
        return;
    }
    const uint32_t dt = in->ms - s->now;
    if (s->active && (!dt || dt > 0x7fffffffu)) {
        out->ignored = 1;
        return;
    }
    if (!s->active || in->mode != s->mode || in->reselect ||
        in->ax != s->ax || in->ay != s->ay || dt > AF_HOLD_MS) {
        cancel(s);
        s->active = 1;
        s->mode = in->mode;
        s->ax = in->ax;
        s->ay = in->ay;
        s->next = in->ms;
    }
    s->now = in->ms;
    unsigned prior = s->index;
    s->index = advance(prior);
    for (unsigned i = 0; i < AF_LUMA_BYTES; ++i)
        s->history[s->index][i] = luma[i];

    if (s->ticket && (s->now-s->source > AF_DEADLINE_MS || ++s->steps >= AF_HISTORY)) {
        out->expired = s->ticket;
        s->ticket = s->visible = 0;
        s->track.active = s->track.hits = 0;
    }
    if (reply) {
        if (!s->ticket || reply->ticket != s->ticket || reply->result.ms != s->source ||
            reply->result.mode != s->mode) {
            out->ignored = 1;
        } else {
            AfFrame f;
            f.ms = s->source;
            f.mode = s->mode;
            f.count = reply->result.count;
            if (f.count > AF_MAX_BOXES || f.count < 0) f.count = -1;
            for (int i = 0; i < f.count; ++i) {
                f.boxes[i] = reply->result.boxes[i];
            }
            f.ax = s->ax;
            f.ay = s->ay;
            f.override = 0;
            AfDecision decision;
            gfx_af_follow(&s->track, &f, &decision);
            out->received = s->ticket;
            s->ticket = 0;
            s->visible = decision.state == AF_LOCKED;
            if (s->visible) {
                s->observed = s->source;
                s->marker = f.boxes[decision.picked-1];
                prior = s->origin;
            }
        }
    }
    if (s->visible && s->now-s->observed > AF_HOLD_MS) s->visible = 0;
    if (s->visible) {
        propagate(s, prior, out);
        out->visible = 1;
        out->age_ms = s->now-s->observed;
        out->marker = s->marker;
    }
    if (!s->ticket && s->now-s->next <= 0x7fffffffu) {
        if (++s->sequence == 0) ++s->sequence;
        out->request = s->ticket = s->sequence;
        s->source = s->now;
        s->origin = s->index;
        s->steps = 0;
        s->next = s->now + AF_PERIOD_MS;
    }
}

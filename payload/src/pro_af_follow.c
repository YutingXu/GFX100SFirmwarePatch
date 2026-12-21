/* SPDX-License-Identifier: GPL-3.0-only */
#include "pro_af_follow.h"

static int clip(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }
static int mag(int x) { return x < 0 ? -x : x; }
static int coord(int x) { return x >= 0 && x < 4096; }
static int predict(int x, int v, int ms) { return clip(x + v * ms / 100, 0, 4095); }

void gfx_af_follow(AfTrack *s, const AfFrame *f, AfDecision *o) {
    if (!o) return;
    o->ms = o->serial = 0;
    o->state = AF_IDLE;
    o->picked = o->x = o->y = o->next_x = o->next_y = 0;
    if (!s || !f) return;
    o->ms = f->ms;
    if (f->mode < 3 || f->mode > 5 || !coord(f->ax) || !coord(f->ay) ||
        f->count < 0 || f->count > AF_MAX_BOXES) {
        s->active = s->hits = 0;
        return;
    }
    uint32_t dt = f->ms - s->frame_ms;
    if (s->active && (!dt || dt > 0x7fffffffu)) {
        o->state = AF_STALE;
        return;
    }
    uint32_t age = f->ms - s->seen_ms;
    if (!s->active || s->mode != f->mode || f->override || age > AF_HOLD_MS)
        s->hits = 0;
    s->active = 1;
    s->mode = f->mode;
    s->frame_ms = f->ms;

    int px = f->ax, py = f->ay, gate = 960;
    if (s->hits) {
        px = predict(s->last.x, s->vx, (int)age);
        py = predict(s->last.y, s->vy, (int)age);
        gate = clip((s->last.w + s->last.h)/3 + (int)age*2, 240, 1024);
    }
    int best = -1, cost = 0, second = 0x7fffffff;
    for (int i = 0; i < f->count; i++) {
        const AfBox *b = &f->boxes[i];
        if (!coord(b->x) || !coord(b->y) || b->w < 1 || b->w > 4096 ||
            b->h < 1 || b->h > 4096 || b->score < 1 || b->score > 1000) continue;
        int dx = mag(px - b->x), dy = mag(py - b->y);
        int size_cost = 0;
        if (s->hits) {
            if (b->w > 2*s->last.w || s->last.w > 2*b->w ||
                b->h > 2*s->last.h || s->last.h > 2*b->h) continue;
            size_cost = (mag(s->last.w-b->w) + mag(s->last.h-b->h))/3;
        } else {
            /* Prefer a box covering the selected AF point even for a large subject. */
            dx = clip(dx - b->w/2, 0, 4095) + dx/4;
            dy = clip(dy - b->h/2, 0, 4095) + dy/4;
        }
        if (dx*dx + dy*dy > gate*gate) continue;
        int c = dx + dy + size_cost + (1000-b->score)/8;
        if (best < 0 || c < cost) {
            if (best >= 0) second = cost;
            cost = c;
            best = i;
        } else if (c < second) second = c;
    }
    /* A close tie at a crossing is insufficient evidence to move the lens. */
    if (best < 0 || (s->hits && second - cost < 32)) {
        if (s->hits >= 2) {
            s->hits = 3; /* held, require a second observation before resuming drive */
            o->state = AF_COAST;
            o->serial = s->serial;
            o->x = o->next_x = px;
            o->y = o->next_y = py;
        } else s->hits = 0;
        return;
    }
    const AfBox b = f->boxes[best];
    if (!s->hits) {
        if (++s->serial == 0) s->serial = 1;
        s->vx = s->vy = 0;
    } else {
        int vx = clip((b.x - s->last.x)*100 / (int)age, -2048, 2048);
        int vy = clip((b.y - s->last.y)*100 / (int)age, -2048, 2048);
        s->vx = s->hits == 1 ? vx : (2*s->vx + vx)/3;
        s->vy = s->hits == 1 ? vy : (2*s->vy + vy)/3;
    }
    s->last = b;
    s->seen_ms = f->ms;
    if (s->hits == 3) s->hits = 1;
    else if (s->hits < 2) ++s->hits;
    o->serial = s->serial;
    o->picked = best+1;
    o->state = s->hits == 2 ? AF_LOCKED : AF_PENDING;
    o->x = b.x;
    o->y = b.y;
    o->next_x = predict(b.x, s->vx, 40);
    o->next_y = predict(b.y, s->vy, 40);
}

static int halt(AfDrive *s) {
    int action = s->moving ? AF_STOP : AF_NO_MOVE;
    s->moving = s->direction = s->reversal = 0;
    return action;
}

int gfx_af_drive(AfDrive *s, const AfDecision *t, const AfFocus *f, int32_t *out) {
    if (!s) return AF_NO_MOVE;
    if (!f || !t || !out) return halt(s);
    uint32_t dt = f->ms - s->ms;
    int fresh = !s->has_time || (dt && dt <= 0x7fffffffu);
    /* Time advances on loss too, so delayed measurements cannot restart a move. */
    if (fresh) {
        s->ms = f->ms;
        s->has_time = 1;
    }
    if (!f->enabled || !f->measured || t->state != AF_LOCKED ||
        t->picked < 1 || t->picked > AF_MAX_BOXES || !t->serial ||
        f->serial != t->serial || f->ms != t->ms ||
        f->lo < -32768 || f->hi > 32767 || f->lo >= f->hi ||
        f->position < f->lo || f->position > f->hi || f->error < -65535 ||
        f->error > 65535 || f->max_step <= 0 || f->max_step > f->hi-f->lo ||
        f->deadband < 0 || f->deadband >= f->max_step) return halt(s);

    /* A completion can arrive at the same tick as a move. A ready lens has
     * already finished and does not need a redundant stop command. */
    if (f->confirmed || mag(f->error) <= f->deadband) {
        if (f->ready) s->moving = 0;
        return halt(s);
    }
    if (!fresh) return AF_NO_MOVE;
    if (s->serial != f->serial) {
        s->serial = f->serial;
        if (halt(s) == AF_STOP) return AF_STOP;
    }
    if (!f->ready) return AF_NO_MOVE;
    s->moving = 0;
    int dir = f->error > 0 ? 1 : -1;
    if (s->direction == -dir && s->reversal != dir) {
        s->reversal = dir;
        return AF_NO_MOVE;
    }
    s->reversal = 0;
    int goal = clip(f->position + clip(f->error, -f->max_step, f->max_step), f->lo, f->hi);
    if (goal == f->position) return AF_NO_MOVE;
    *out = goal;
    s->direction = dir;
    s->moving = 1;
    return AF_MOVE;
}

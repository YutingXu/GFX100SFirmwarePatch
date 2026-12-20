/* SPDX-License-Identifier: GPL-3.0-only */
#include "pro_af_motor.h"

/* Word-sized replay buffers in the Rust harness. Fail compilation on ABI drift. */
_Static_assert(sizeof(AfMotor) == 14*4 && sizeof(AfDecision) == 8*4 &&
               sizeof(AfTrack) == 13*4 && sizeof(AfFrame) == 46*4 &&
               sizeof(AfFocus) == 12*4, "Update the motor replay layouts");

static int bound(int x, int lo, int hi) {
    return x < lo ? lo : x > hi ? hi : x;
}

static int cancel(AfMotor *s) {
    /* Retire any measurement captured before cancellation, even if its
     * callback has not arrived yet. All timestamps use one monotonic clock. */
    s->drive.has_time = 1;
    s->drive.ms = s->last_tick;
    s->observed = 0;
    s->dt = 0;
    return gfx_af_drive(&s->drive, 0, 0, 0);
}

static int magnitude(int x) { return x < 0 ? -x : x; }

/* Both observed velocities have the same sign. Compare their magnitudes
 * without division. Cross-products are bounded by 65535*80. */
static int adaptive_lead(const AfMotor *s, const AfFocus *f, int delta,
                         int dt, int horizon, int age) {
    int latest = magnitude(delta);
    int previous = magnitude(s->delta);
    if (latest <= f->deadband || previous <= f->deadband ||
        latest > f->max_step || previous > f->max_step) return 0;
    int v = latest*s->dt, prev = previous*dt;
    int change = magnitude(v-prev);
    /* Shorten the lead as speed changes. During braking a linear speed
     * extrapolation reaching zero or reversing rules out a forecast. */
    int scale = v > prev ? v : prev;
    int lead = bound(horizon, 0, dt)*(scale-change)/scale;
    if (v < prev) {
        if (change >= v) return 0;
        lead = lead*(v-change)/v;
    }
    /* Limit total extrapolation to one observation interval. */
    int ahead = latest*bound(age+lead, 0, dt)/dt;
    return delta < 0 ? -ahead : ahead;
}

static int step(AfMotor *s, uint32_t now, const AfDecision *t,
                const AfFocus *f, uint32_t horizon, int32_t *goal, int adaptive) {
    if (!s) return AF_NO_MOVE;
    uint32_t gap = now-s->last_tick;
    if (s->have_tick && gap > 0x7fffffffu) return cancel(s);
    int timeout = s->have_tick && gap > 80;
    s->have_tick = 1;
    s->last_tick = now;
    if (timeout || !goal || !t || !f || !f->enabled || !f->measured ||
        t->state != AF_LOCKED || !t->serial || t->picked < 1 || t->picked > AF_MAX_BOXES ||
        t->serial != f->serial || t->ms != f->ms || now-f->ms > 80 || horizon > 80 ||
        f->lo < -32768 || f->hi > 32767 || f->lo >= f->hi ||
        f->position < f->lo || f->position > f->hi ||
        f->error < f->lo-f->position || f->error > f->hi-f->position ||
        f->max_step < 1 || f->max_step > f->hi-f->lo ||
        f->deadband < 0 || f->deadband >= f->max_step) return cancel(s);
    if (s->drive.has_time && f->ms-s->drive.ms > 0x7fffffffu) return cancel(s);
    if (s->drive.has_time && f->ms == s->drive.ms) {
        if (s->drive.serial != t->serial) return cancel(s);
        if (f->confirmed) return gfx_af_drive(&s->drive, t, f, goal);
        return AF_NO_MOVE;
    }
    /* Only interrupt a pending command this instance issued. A fresh
     * measured plane behind a busy lens overrides any extrapolation. */
    if (adaptive && s->drive.moving && !f->ready &&
        s->drive.direction*f->error < -f->deadband)
        return cancel(s);
    int measured = f->position+f->error;
    uint32_t dt = f->ms-s->seen_ms;
    int prediction = 0;
    if (s->observed && s->serial == f->serial && dt >= 5 && dt <= 80) {
        int delta = measured-s->goal;
        /* Require two consecutive changes in the same direction. Bound the
         * displacement to one move, and suppress it at direction changes. */
        if (s->dt && ((delta > 0 && s->delta > 0) || (delta < 0 && s->delta < 0))) {
            if (adaptive) {
                prediction = adaptive_lead(s, f, delta, (int)dt, (int)horizon,
                                           (int)(now-f->ms));
            } else {
                int lead = (int)(horizon+(now-f->ms));
                prediction = bound((delta+s->delta)*lead/((int)dt+s->dt),
                                   -f->max_step, f->max_step);
            }
        }
        s->delta = delta;
        s->dt = (int)dt;
    } else {
        s->dt = 0;
    }
    s->observed = 1;
    s->serial = f->serial;
    s->goal = measured;
    s->seen_ms = f->ms;
    AfFocus sample = *f;
    if (!sample.confirmed && prediction)
        sample.error = bound(measured+prediction, f->lo, f->hi)-f->position;
    return gfx_af_drive(&s->drive, t, &sample, goal);
}

int gfx_af_motor_step(AfMotor *s, uint32_t now, const AfDecision *t,
                      const AfFocus *f, uint32_t horizon, int32_t *goal) {
    return step(s, now, t, f, horizon, goal, 0);
}

int gfx_af_motor_adaptive(AfMotor *s, uint32_t now, const AfDecision *t,
                          const AfFocus *f, uint32_t horizon, int32_t *goal) {
    return step(s, now, t, f, horizon, goal, 1);
}

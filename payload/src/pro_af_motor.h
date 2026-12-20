/* SPDX-License-Identifier: GPL-3.0-only
 * Offline replay only. No device I/O. Use one zeroed state per lens session. */
#ifndef PRO_AF_MOTOR_H
#define PRO_AF_MOTOR_H
#include "pro_af_follow.h"

typedef struct {
    AfDrive drive;
    uint32_t seen_ms, serial, last_tick;
    int32_t goal, delta, dt, have_tick, observed;
} AfMotor;

/* Signed error is calibrated into the same units as position by the caller.
 * Target and phase measurement belong to the same source frame. Markers and
 * estimated shifts are never measurements. The horizon is measured from now.
 * Call on each heartbeat (including loss). A STOP refers only to our motion. */
int gfx_af_motor_step(AfMotor *s, uint32_t now_ms, const AfDecision *target,
                      const AfFocus *focus, uint32_t horizon_ms, int32_t *goal);
/* Experimental alternative. horizon_ms caps the lead. Uses measured motion
 * consistency, suppresses overshoot and cancels a conflicting busy move.
 * Use a fresh state when comparing policies. Same measurement contract. */
int gfx_af_motor_adaptive(AfMotor *s, uint32_t now_ms, const AfDecision *target,
                          const AfFocus *focus, uint32_t horizon_ms, int32_t *goal);
#endif

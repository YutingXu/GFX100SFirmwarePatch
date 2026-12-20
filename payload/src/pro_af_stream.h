/* SPDX-License-Identifier: GPL-3.0-only
 * Research-only display pipeline. No face-list, lens, shutter or RTOS writes.
 * One caller serializes frame and completion events. Zero initialize per stream.
 */
#ifndef PRO_AF_STREAM_H
#define PRO_AF_STREAM_H
#include "pro_af_follow.h"

enum { AF_PERIOD_MS = 120, AF_DEADLINE_MS = 80, AF_HISTORY = 12,
       AF_LUMA_BYTES = 128*128 };
typedef struct {
    uint32_t ms;
    int32_t mode, ax, ay, reselect;
} AfInput;

typedef struct {
    uint32_t ticket;
    AfFrame result; /* source time and mode must match. Only the boxes are trusted. */
} AfReply;

typedef struct {
    uint32_t request, received, expired, ignored, visible, age_ms, shifts, applied;
    AfBox marker;
} AfDisplay;

typedef struct {
    AfTrack track;
    uint32_t active, now, next, sequence, ticket, source, index, origin, steps;
    int32_t mode, ax, ay;
    uint32_t visible, observed;
    AfBox marker;
    uint8_t history[AF_HISTORY][AF_LUMA_BYTES];
} AfStream;

/* Pass one packed luma image per new frame. A nonzero request means dispatch
 * the selected model for this frame. Return a ticketed reply on a later tick.
 * The worker must own its input until completion. Expired work is discarded.
 * Markers are display estimates. They cannot be passed to gfx_af_drive. */
void gfx_af_stream_step(AfStream *stream, const AfInput *input, const uint8_t *luma,
                        const AfReply *reply, AfDisplay *display);
uint32_t gfx_af_stream_bytes(void);
#endif

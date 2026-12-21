/* SPDX-License-Identifier: GPL-3.0-only
 * Offline XP4 follow controller. No MMIO, firmware calls or task-global state.
 * One zero-initialized state per stream. Coordinates are normalized 0..4095.
 */
#ifndef PRO_AF_FOLLOW_H
#define PRO_AF_FOLLOW_H
#include <stdint.h>

enum { AF_IDLE, AF_PENDING, AF_LOCKED, AF_COAST, AF_STALE };
enum { AF_MAX_BOXES = 8, AF_HOLD_MS = 180 };
typedef struct {
    int32_t x, y, w, h, score; /* center, size, score 0..1000 */
} AfBox;

typedef struct {
    uint32_t ms;
    int32_t mode, ax, ay, override, count; /* user tap/stick overrides association */
    AfBox boxes[AF_MAX_BOXES]; /* only the currently selected subject group */
} AfFrame;

typedef struct {
    uint32_t frame_ms, seen_ms, serial;
    int32_t active, mode, hits, vx, vy; /* velocity in normalized units / 100 ms */
    AfBox last;
} AfTrack;

typedef struct {
    uint32_t ms, serial;
    int32_t state, picked; /* picked is one-based. Zero means no observation. */
    int32_t x, y, next_x, next_y; /* current or held marker, then 40 ms forecast */
} AfDecision;

void gfx_af_follow(AfTrack *track, const AfFrame *frame, AfDecision *out);

/* Offline marker only. Both frames must contain 128 x 128 packed luma bytes. */
int gfx_af_shift(const uint8_t *prev, const uint8_t *curr, AfBox *box);

enum { AF_NO_MOVE, AF_MOVE, AF_STOP };
typedef struct {
    uint32_t ms, serial;
    int32_t position, error, lo, hi, max_step, deadband;
    int32_t enabled, ready, measured, confirmed; /* signed error in lens units */
} AfFocus;

typedef struct {
    uint32_t ms, serial;
    int32_t moving, direction, reversal, has_time;
} AfDrive;

/* Returns AF_MOVE with an absolute position, AF_STOP for our pending move,
 * or AF_NO_MOVE. The caller owns the lens and supplies calibrated measurements. */
int gfx_af_drive(AfDrive *drive, const AfDecision *target, const AfFocus *focus,
                 int32_t *position);
#endif

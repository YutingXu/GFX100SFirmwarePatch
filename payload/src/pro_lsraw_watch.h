/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_LSRAW_WATCH_H
#define PRO_LSRAW_WATCH_H
#include <stdint.h>

/* Slot-local, read by the desktop controller. No frame or job pointers. */
typedef struct {
    uint32_t seq, version, calls, successes, failures;
    uint32_t stock_return, result_ok_byte, last_bytes, max_bytes;
    uint32_t last_us, min_us, max_us;
    uint32_t width, height, pitch_lanes, coded_width, mode, lossless;
    uint32_t budget_even, budget_odd, capacity, lossless_calls, lossy_calls, clock_valid;
} ProLsrawWatch;

extern ProLsrawWatch g_pro_lsraw_watch;
uint32_t gfx_pro_lsraw_observe_submit(uint32_t ctx, const uint32_t *pair);
#endif

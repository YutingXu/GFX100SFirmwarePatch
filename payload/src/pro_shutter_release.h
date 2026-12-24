/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_SHUTTER_RELEASE_H
#define PRO_SHUTTER_RELEASE_H

#include <stdint.h>

/* Last observation at each independent boundary. Compare snapshots around
 * one isolated shot. The UI, request and recording tasks have no shared
 * frame ID here. Times wrap modulo 2^32 microseconds. */
typedef struct {
    uint32_t magic;
    uint32_t s2_count, s2_us;
    uint32_t request_count, request_us;
    uint32_t dispatch_count, dispatch_us, dispatch_duration_us;
    uint32_t comparisons, merges;
} ProShutterTrace;

extern ProShutterTrace g_pro_shutter_trace;
void gfx_pro_shutter_s2_observe(void);

#endif

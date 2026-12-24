/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX_PRO_GATE_WATCH_H
#define GFX_PRO_GATE_WATCH_H
#include "pro_gate_lifetime.h"

enum { PRO_GATE_SEEN=1, PRO_GATE_NO_MAPPING, PRO_GATE_BAD_POINTER, PRO_GATE_BAD_COUNT };
/* Slot-local telemetry for task 32. A complete read is bracketed by
 * identical nonzero even sequence numbers. An incomplete sample has
 * no usable ring counts. The middle 48 bytes mirror ProGateLifetime. */
typedef struct {
    uint32_t sequence, status;
    uint8_t owner, standby, recorder, transition, selector, mode;
    uint16_t pending;
    uint32_t context, waiters, standby_mask, standby_count;
    uint32_t record_mask, outstanding[5];
    uint8_t held[PRO_GATE_RING_COUNT], capacity[PRO_GATE_RING_COUNT];
    uint16_t reserved;
} ProGateWatch;
extern ProGateWatch g_pro_gate_watch[2]; /* entry then restore */
/* Optional, slot-local supplement. Each row contains the exact 20-byte
 * allocator header and first 24 flag bytes for types 25, 27 and 28.
 * Read between identical successful watch snapshots, matching sequence.
 * Zero means unavailable. These bytes convey no allocation rights. */
typedef struct {
    uint32_t sequence;
    uint32_t row[3][11];
} ProGateOccupancy;
extern ProGateOccupancy g_pro_gate_occupancy[2];
uint32_t pro_gate_watch_enter(uint32_t arg0, uint32_t arg1);
uint32_t pro_gate_watch_restore(uint32_t mode);
#endif

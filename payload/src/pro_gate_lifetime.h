/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX_PRO_GATE_LIFETIME_H
#define GFX_PRO_GATE_LIFETIME_H
#include <stdint.h>

/* GFX100S 2.13 mode 6 only. Copy under recorder and allocator exclusion.
 * A passing snapshot never grants ownership or confirms DMA completion. */
enum { PRO_GATE_ENTER = 1, PRO_GATE_RESTORE = 2, PRO_GATE_RING_COUNT = 33 };
typedef struct {
    uint32_t address, held, capacity, directory;
} ProGateRingState;

typedef struct {
    uint8_t owner, standby, recorder, transition, selector, mode;
    uint16_t pending;
    uint32_t context, waiters, standby_mask, standby_count;
    /* On restore only, copy from the known active context. Never follow
     * an unverified pointer. The successful predicates consumed both masks. */
    uint32_t record_mask;
    uint32_t outstanding[5]; /* AE8, AEC, AF0, AF4, FCC */
    ProGateRingState ring[PRO_GATE_RING_COUNT];
} ProGateLifetime;

/* Selection describes the currently installed counts. 0 is the stock
 * control, 1 is 3840 x 2880 and 2 is 2880 x 2160. */
static inline uint32_t pro_gate_rings_ok(const ProGateLifetime *s, uint32_t selection) {
    static const uint8_t stock[PRO_GATE_RING_COUNT] = {
        60,3,1,1,1,1,1,1,1,1,4,1,1,1,1,1,4,2,1,1,1,3,8,3,3,10,10,8,22,16,1,0,0
    };
    if (!s || selection > 2 || s->mode != 6 || s->waiters) return 0;
    for (unsigned i = 0; i < PRO_GATE_RING_COUNT; ++i) {
        const ProGateRingState *r = &s->ring[i];
        unsigned n = stock[i];
        if (i == 25 && selection) n = 8;
        if (i == 28 && selection == 1) n = 16;
        if (r->address != 0x78b06000u + 180*i || r->held ||
            r->capacity != n || r->directory != n) return 0;
    }
    return 1;
}

/* Only use at 0232CE3C on task 32's 1268 path, or before the reset at
 * 0232CD94 on its 1288 return path. The caller establishes that provenance.
 * Conservative for the replayed recorder substate 3 and empty drains. */
static inline uint32_t pro_gate_lifetime_ok(const ProGateLifetime *s, uint32_t phase,
                                            uint32_t selection) {
    if (!s || s->selector != 6 || s->standby || s->standby_mask || s->standby_count)
        return 0;
    if (phase == PRO_GATE_ENTER) {
        if (selection || s->owner != 2 || s->transition != 2 || s->pending != 0x1268 ||
            s->recorder || s->context != UINT32_MAX) return 0;
    } else if (phase == PRO_GATE_RESTORE) {
        if (s->owner != 1 || s->transition != 3 || s->pending != 0x1288 ||
            s->recorder != 3 || s->context != 0x02f3bdf0 || s->record_mask) return 0;
        for (unsigned i = 0; i < 5; ++i)
            if (s->outstanding[i]) return 0;
    } else return 0;
    return pro_gate_rings_ok(s, selection);
}
#endif

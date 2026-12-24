/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX_PRO_LIVE_ND_OWNER_H
#define GFX_PRO_LIVE_ND_OWNER_H

#include "pro_live_nd_dgo_hook.h"

/* The capture queue supplies a completed, pinned input. Generation advances
 * on each completion even when PA, tag and job address are recycled. It
 * must come from the producer independently of compression dispatch. */
typedef struct {
    ProLiveNdTicket ticket;
    const ProLiveNdStockProof *stock;
    uint32_t generation, tag, descriptor_class;
} ProNdCapture;

typedef struct {
    ProLiveNdProducer burst;
    void (*return_raw)(uint32_t serial, uint32_t generation, uint32_t stock_ok, void *user);
} ProNdAllocator;

/* Zero once. The capture task serializes binding, reservation, handoff,
 * stock completion and collection. The processor can signal release from
 * cancellation. Neither the owner nor allocator may move while bound. */
typedef struct {
    ProLiveNdProducer bridge;
    const ProNdAllocator *allocator;
    const void *held_job;
    uint32_t serial, target, next, generation, pitch, height, result, failed;
} ProNdOwner;

uint32_t pro_nd_owner_bind(ProNdOwner *owner, const ProNdAllocator *allocator);

/* Call before the original compression path. Forward every stock job once
 * regardless of the result. A zero return transfers no pin, so the capture
 * task retains responsibility for that RAW. A nonzero return transfers the
 * pin until the matching completion. This interface never obtains a CPU
 * address from a PA or grants access on the strength of a descriptor. */
uint32_t pro_nd_owner_handoff(ProNdOwner *owner, const ProNdCapture *frame,
                              const void *job, uint32_t job_bytes);

/* Only after stock finishes consuming RAW. The descriptor can already be
 * replaced. A wrong or duplicate receipt never releases a pin. Return one
 * for a matching receipt, including an explicitly failed stock job. */
uint32_t pro_nd_owner_return(ProNdOwner *owner, const void *job,
                            uint32_t generation, uint32_t stock_ok);

/* Collect after explicit cancellation, arm failure or producer replacement
 * on the task that owns the burst. Never unpin an in-flight RAW on timeout.
 * Returns zero if still busy, otherwise the terminal ProLiveNdResult. */
uint32_t pro_nd_owner_collect(ProNdOwner *owner);
#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_USB_MTP_FAST_H
#define GFX100S_PRO_USB_MTP_FAST_H

#include <stdint.h>
#include "pro_usbc_dwc3_uvc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * GFX100S 2.13 Double-Buffered 4-8 MiB USB3 MTP GetObject Fast Engine
 *
 * Breaks the stock ~90 MB/s stop-and-wait ceiling verified in 2.13 ROM:
 *   - Stock 0x021c88a0 / 0x021c89a4..a84 hardcodes 1 MiB into single static
 *     buffer 0x18400000 (0x021c88cc uses 66,560 B when *(u8*)0x0294b80d==1).
 *   - Stock 0x021c35dc -> 0x021c2ca4 -> 0x021b2f84 -> 0x012b3190 completes
 *     each 1 MiB SD read and USB TX strictly serially; only inside completion
 *     callback 0x021c2ecc -> 0x021c2e34 does it launch the next 1 MiB read.
 *   - Stock 0x021a966c (DEPSTRTXFER) submits 1 TRB per transfer (<= 15 MiB).
 *   - Stock 0x021a9000..0x021ad000 never writes GSBUSCFG0 (0xFFB0C100).
 *
 * This module wraps `GfxProMtpPingPong` (`pro_usbc_dwc3_uvc.h`) with:
 *   1. Strict 64 B-aligned 2x4 MiB (or 2x8 MiB) ping-pong DMA buffers.
 *   2. Overlapped SD2 UHS-II read (producer) + DWC3 Bulk IN (consumer).
 *   3. Safe DWC3 GSBUSCFG0 (INCR4|8|16) + DCFG.NUMP (15) tuning guarded on
 *      DCTL.RUN_STOP == 0 (never mutates bus burst config mid-DMA).
 *   4. Unified 12 B PTP Data Header (CHN=1) + exact ZLP boundary handling.
 *   5. Strictly freestanding ARMv7 integer C (0 NEON, 0 D16..D31, 0 div64).
 *
 * Phase-2 Integration Hook Sites (stock v2.13 RAM):
 *   - MTP GetObject chunk setup:  0x021c88a0 (exp 0xE3A03601, mov r3, #1 MiB)
 *   - Streaming engine entry:     0x021c35dc (exp 0xE92D4FF0)
 *   - TX completion callback:     0x021c2ecc (exp 0xE92D4800)
 *   - DWC3 DCFG init (already):   0x021a9e10 (exp 0xE3402042 -> NUMP=15)
 * ========================================================================= */

#define PRO_DWC3_DCTL_RUN_STOP     (1u << 31)
#define PRO_MTP_FAST_CHUNK_4M      PRO_MTP_CHUNK_DEFAULT /* 4 MiB */
#define PRO_MTP_FAST_CHUNK_8M      PRO_MTP_CHUNK_MAX     /* 8 MiB */
#define PRO_MTP_FAST_ALIGN_BYTES   64u
#define PRO_MTP_FAST_TRB_BATCH_MAX 3u

typedef struct ProMtpFastIoOps {
    /* Return 0 on successful async/sync submit (call sd_complete on done). */
    int32_t (*sd_read_submit)(uint32_t slot,
                              uint64_t file_offset,
                              uint32_t len_bytes,
                              uint64_t dst_pa,
                              void *ctx);
    /* Return 0 on successful submit of 1..3 chained DWC3 TRBs. */
    int32_t (*usb_tx_submit)(uint32_t slot,
                             const GfxProDwc3Trb *trbs,
                             uint32_t trb_count,
                             void *ctx);
    /* Optional cache hooks for cached lower-SDRAM buffers (< 0x1_0000_0000). */
    void (*dcache_clean)(uintptr_t va, uint32_t len, void *ctx);
    void (*dcache_inv)(uintptr_t va, uint32_t len, void *ctx);
    /* Optional MMIO ops for safe GSBUSCFG0 / DCFG tuning. */
    GfxProDwc3MmioOps mmio;
    void *ctx;
} ProMtpFastIoOps;

typedef struct ProMtpFastStats {
    uint64_t total_bytes_read;
    uint64_t total_bytes_sent;
    uint32_t sd_submits;
    uint32_t sd_completions;
    uint32_t usb_submits;
    uint32_t usb_completions;
    uint32_t overlap_events;      /* Times SD read and USB TX active simultaneously */
    uint32_t trbs_emitted;
    uint32_t zlps_emitted;
    uint32_t errors;
    uint32_t dwc3_tune_applied;   /* bit0=DCFG, bit1=GSBUSCFG0 */
    uint32_t dwc3_tune_skipped_running;
    uint32_t last_dctl;
    uint32_t last_bus0;
    uint32_t last_dcfg;
} ProMtpFastStats;

typedef struct ProMtpFastEngine {
    GfxProMtpPingPong pp;
    ProMtpFastStats   stats;
    uintptr_t         buf_va[2];       /* Optional CPU VA for cache maintenance */
    uintptr_t         hdr_va;          /* Optional CPU VA of 12 B PTP header */
    uint8_t           sd_in_flight[2]; /* 1 while SD read active on slot */
    uint8_t           usb_in_flight[2];/* 1 while USB TX active on slot */
    uint8_t           active;          /* 1 while transfer is running */
    uint8_t           complete;        /* 1 when all bytes acknowledged cleanly */
    uint8_t           pumping;         /* Prevent recursive synchronous pumping */
    uint8_t           repump;
    uint64_t          sd_ticket[2];    /* Capture at submission for deferred completion */
    uint64_t          usb_ticket[2];
    GfxProDwc3Trb     trbs[PRO_MTP_FAST_TRB_BATCH_MAX]; /* Stable until USB acknowledges */
} ProMtpFastEngine;

/* One serialized owner per engine. Dispatch IRQ completions to that owner.
 * Reset/begin only on fresh storage or once is_quiescent reports true. */
void gfx_pro_mtp_fast_reset(ProMtpFastEngine *eng);

/* Safely tune DWC3 GSBUSCFG0 (INCR4|8|16) + DCFG.NUMP (15).
 * When `require_stopped != 0`, skips writes if DCTL.RUN_STOP (bit 31) is set
 * so DMA bursts are never mutated mid-transfer.
 * Returns bitmask applied (bit0=DCFG, bit1=GSBUSCFG0), or 0 if skipped/err. */
uint32_t gfx_pro_mtp_fast_tune_dwc3_safe(ProMtpFastEngine *eng,
                                         uint32_t mmio_base,
                                         const GfxProDwc3MmioOps *ops,
                                         uint32_t enable_turbo,
                                         uint32_t require_stopped);

/* Begin an overlapped 4-8 MiB ping-pong MTP GetObject transfer.
 * Requires 64 B-aligned buf0_pa/buf1_pa and 512 B-aligned chunk_bytes in
 * [512, PRO_MTP_FAST_CHUNK_8M]. Returns 0 on OK, 1 on invalid args. */
uint32_t gfx_pro_mtp_fast_begin(ProMtpFastEngine *eng,
                                uint64_t buf0_pa,
                                uint64_t buf1_pa,
                                uint64_t hdr_pa,
                                uintptr_t buf0_va,
                                uintptr_t buf1_va,
                                uintptr_t hdr_va,
                                uint32_t chunk_bytes,
                                uint64_t file_bytes,
                                uint16_t ptp_opcode,
                                uint32_t ptp_trans_id);

/* Pump scheduler: launches next SD read if a slot is idle, and launches next
 * USB Bulk IN TRB batch if the next FIFO consumer slot is READY (overlapping
 * both engines whenever possible!). Returns number of new ops submitted. */
uint32_t gfx_pro_mtp_fast_pump(ProMtpFastEngine *eng,
                               const ProMtpFastIoOps *ops);

/* Signal SD read completion for `slot` with `bytes_read`. Automatically pumps
 * the scheduler to keep both SD2 and USB3 pipelines saturated. */
void gfx_pro_mtp_fast_on_sd_done(ProMtpFastEngine *eng,
                                 uint32_t slot,
                                 uint32_t bytes_read,
                                 int32_t status,
                                 const ProMtpFastIoOps *ops);

/* Signal USB Bulk IN completion for `slot`. Automatically pumps the scheduler
 * to start the next SD read immediately. */
void gfx_pro_mtp_fast_on_usb_done(ProMtpFastEngine *eng,
                                  uint32_t slot,
                                  int32_t status,
                                  const ProMtpFastIoOps *ops);

/* Deferred I/O adapters copy the corresponding ticket from the engine
 * during submission. A stale completion is ignored even after slot reuse.
 * Untagged completion helpers require exactly-once, ordered delivery. */
void gfx_pro_mtp_fast_sd_ack(ProMtpFastEngine *eng, uint32_t slot, uint64_t ticket,
                              uint32_t bytes_read, int32_t status, const ProMtpFastIoOps *ops);
void gfx_pro_mtp_fast_usb_ack(ProMtpFastEngine *eng, uint32_t slot, uint64_t ticket,
                               int32_t status, const ProMtpFastIoOps *ops);

/* Abort stops new submissions. The adapter must still acknowledge its
 * outstanding transfers after hardware cancellation, before buffer reuse. */
uint32_t gfx_pro_mtp_fast_is_quiescent(const ProMtpFastEngine *eng);
void gfx_pro_mtp_fast_abort(ProMtpFastEngine *eng);

/* Returns 1 once the full file + header (+ ZLP if needed) are acknowledged. */
uint32_t gfx_pro_mtp_fast_is_done(const ProMtpFastEngine *eng);

/* Stock initialization only. Reconnect USB after changing the menu option. */
uint32_t gfx_pro_mtp_dcfg_value(uint32_t option);
void gfx_pro_tramp_mtp_dcfg_init(void);

/* Legacy registration fails until a verified stock PA handoff is available.
 * Use gfx_pro_mtp_fast_begin with explicit I/O callbacks for independent buffers. */
uint32_t gfx_pro_mtp_fast_arm_arena(uint64_t buf0_pa,
                                    uint64_t buf1_pa,
                                    uint32_t chunk_bytes);
void gfx_pro_mtp_fast_disarm_arena(void);

/* Live hook telemetry + entrypoints for Phase-2B build_unified_mod.py wiring:
 *   - 0x021c88a0 (exp 0xE3A03601, zclob):  gfx_pro_tramp_mtp_chunk_setup
 *   - 0x021c35dc (exp 0xE92D4FF0, aapcs):  gfx_pro_tramp_mtp_stream_start
 *   - 0x021c2ecc (exp 0xE92D4800, aapcs):  gfx_pro_tramp_mtp_tx_done */
#define PRO_MTP_FAST_STOCK_CHUNK       (1024u * 1024u)
#define PRO_MTP_FAST_HOOK_CHUNK_ADDR   0x021C88A0u
#define PRO_MTP_FAST_HOOK_CHUNK_RESUME 0x021C88A4u
#define PRO_MTP_FAST_HOOK_STRM_ADDR    0x021C35DCu
#define PRO_MTP_FAST_HOOK_STRM_RESUME  0x021C35E0u
#define PRO_MTP_FAST_HOOK_TXDN_ADDR    0x021C2ECCu
#define PRO_MTP_FAST_HOOK_TXDN_RESUME  0x021C2ED0u

typedef struct ProMtpFastHookTelem {
    uint32_t chunk_setup_calls;
    uint32_t stream_start_calls;
    uint32_t tx_done_calls;
    uint32_t tx_done_errors;
    uint32_t last_stream_chunk;
    uint32_t last_returned_chunk;
    uint32_t arena_armed;
    uint32_t arena_chunk_bytes;
} ProMtpFastHookTelem;

extern ProMtpFastHookTelem g_pro_mtp_fast_hook_telem;

uint32_t gfx_pro_mtp_fast_chunk_size_hook(void);
void gfx_pro_mtp_fast_stream_start_hook(uint32_t chunk_bytes);
void gfx_pro_mtp_fast_tx_done_hook(int32_t status);

void gfx_pro_tramp_mtp_chunk_setup(void);
void gfx_pro_tramp_mtp_stream_start(void);
void gfx_pro_tramp_mtp_tx_done(void);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_USB_MTP_FAST_H */

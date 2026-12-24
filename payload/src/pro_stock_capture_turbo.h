/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_STOCK_CAPTURE_TURBO_H
#define GFX100S_PRO_STOCK_CAPTURE_TURBO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Unsigned MVA-Range DMA Sync (Primary Live-RTOS Path) & 2-Phase SMP
 *    L1-Only Peer + Single-L2 Cache Sync
 *    Replaces GFX100S 2.13 stock 0x0005921c / 0x00059244 / 0x00059330 /
 *    0x012b9108 / 0x012b913c / 0x012b92f0.
 *
 *    LIVE-RTOS RECOMMENDATION:
 *      On live Cortex-A7 SMP ThreadX, SCU-coherent MVA-range maintenance
 *      (gfx_pro_dcache_*_mva_range) is the PRIMARY SMP-safe DMA sync path:
 *      it broadcasts in hardware across all 4 cores with ZERO IPI, ZERO L2
 *      eviction, and ZERO peer stall. The 2-phase SMP set/way coordinator
 *      (gfx_pro_smp_dcache_sync_coord) is reserved for whole-cache flush
 *      events where peers must remain parked in WFE during the shared L2
 *      walk (Phase-2 release via l2_done + SEV).
 *
 *    GUARANTEE: Strictly integer + CP15 only (ZERO VFP/NEON, ZERO D16..D31)
 *    via target("no-neon,no-d32") on ARMv7, safe in IRQ/FIQ & ThreadX ISRs.
 * ========================================================================= */

#define GFX_CACHE_OP_CLEAN_INV   1u /* DCCISW / DCCIMVAC (DMA write -> CPU read) */
#define GFX_CACHE_OP_CLEAN_ONLY  2u /* DCCSW  / DCCMVAC  (CPU write -> DMA read) */
#define GFX_CACHE_OP_INV_ONLY    3u /* DCIMVAC interior + DCCIMVAC unaligned head/tail */

/* Threshold below which SCU-coherent MVA-range maintenance beats a 4-core
 * L1+L2 set/way sync (256 KiB = 4,096 lines; covers all HW descriptors,
 * JPEG quant tables, EXIF headers, and 160x120 thumbnails with zero IPI). */
#define GFX_CACHE_MVA_THRESHOLD_BYTES (256u * 1024u)

#define GFX_PRO_MAX_CORES      4u
#define GFX_PRO_SMP_SPIN_LIMIT 1000000u

/* Each peer core gets its own 64-byte cache line so per-core l1_done writes
 * never false-share or bounce dirty lines across Cortex-A7 L1D caches. */
typedef struct __attribute__((aligned(64))) GfxProSmpCoreSlot {
    volatile uint32_t l1_done;
    volatile uint32_t l1_lines_walked;
    uint32_t          _pad[14];
} GfxProSmpCoreSlot;

typedef struct __attribute__((aligned(64))) GfxProSmpCacheCtrl {
    GfxProSmpCoreSlot core[GFX_PRO_MAX_CORES]; /* 4 x 64 B = 256 B */
    volatile uint32_t op_mode;
    volatile uint32_t l2_done;         /* Phase-2 release flag: 1 once shared L2 walk finishes */
    volatile uint32_t l2_lines_walked;
    volatile uint32_t l2_core_id;
    volatile uint32_t timed_out_mask;  /* Bitmask of peer cores that hit spin_limit */
    uint32_t          spin_limit;      /* Bounded WFE spin limit (0 -> GFX_PRO_SMP_SPIN_LIMIT) */
    uint32_t          _pad_tail[10];
} GfxProSmpCacheCtrl;

typedef uint32_t (*gfx_pro_send_sgi_fn)(uint32_t peer_mask, void *sgi_ctx);

#ifndef __arm__
/* Host simulation hooks for ASan/UBSan & deterministic SMP ordering tests */
typedef struct GfxProHostCp15Model {
    uint32_t clidr;
    uint32_t ctr;
    uint32_t ccsidr_by_level[4];
    uint32_t dccisw_count;
    uint32_t dccsw_count;
    uint32_t dccmvac_count;
    uint32_t dccimvac_count;
    uint32_t dcimvac_count;
    uint32_t dsb_count;
    uint32_t dmb_count;
    uint32_t isb_count;
    uint32_t wfe_count;
    uint32_t sev_count;
    uint32_t last_mva_first;
    uint32_t last_mva_last;
    uint32_t last_dccimvac_first;
    uint32_t last_dccimvac_last;
    uint32_t last_dcimvac_first;
    uint32_t last_dcimvac_last;
} GfxProHostCp15Model;

void gfx_pro_host_set_cp15_model(GfxProHostCp15Model *model);
#endif

/* Walks private L1 data/unified caches ONLY (CLIDR level 0..LoUIS-1) + DSB SY.
 * Returns total cache lines maintained. */
uint32_t gfx_pro_dcache_clean_inv_l1_only(uint32_t op_mode);

/* Walks shared L2+ caches ONLY (CLIDR level LoUIS..LoC-1) ONCE + DSB SY.
 * Must be called by the initiating core ONLY AFTER all online cores have
 * completed gfx_pro_dcache_clean_inv_l1_only() and parked in WFE. */
uint32_t gfx_pro_dcache_clean_inv_l2_once(uint32_t op_mode);

/* Peer SGI ISR callback:
 *   Phase 1: drains local L1 only, publishes core[core_id].l1_done, cleans+
 *            invalidates its own slot line (zero re-dirtied L1 lines!), SEV.
 *   Phase 2: parks in WFE with bounded spin_limit until coordinator sets
 *            ctrl->l2_done = 1 + SEV, preventing any L1 re-dirtying during L2 walk. */
uint32_t gfx_pro_smp_dcache_peer_cb(GfxProSmpCacheCtrl *ctrl, uint32_t core_id);

/* 2-phase SMP coordinator:
 *   Phase 1: sends SGI to peer_mask, drains own L1, waits (WFE + timeout) for peers.
 *   Phase 2: drains shared L2 ONCE on initiating core, sets l2_done = 1 + DSB + SEV.
 * Returns total cache lines walked across Phase 1 (self) + Phase 2 (L2). */
uint32_t gfx_pro_smp_dcache_sync_coord(
    GfxProSmpCacheCtrl *ctrl,
    uint32_t self_core_id,
    uint32_t online_mask,
    uint32_t op_mode,
    gfx_pro_send_sgi_fn send_sgi,
    void *sgi_ctx
);

/* Unsigned overflow-safe, 4x-unrolled MVA-range maintenance with hoisted CTR
 * line size. Fixes stock 0x00059244's per-line cmp r3,#1 branch and signed blt
 * VA bug (which broke VAs >= 0x80000000 such as 0x86000000 high-DRAM).
 * For INV_ONLY, any non-line-aligned head or tail line uses DCCIMVAC
 * (clean+invalidate) so adjacent dirty variables are NEVER discarded; pure
 * DCIMVAC is issued strictly on fully-covered interior lines.
 * Returns number of cache lines maintained. */
uint32_t gfx_pro_dcache_clean_mva_range(uint32_t base, uint32_t len);
uint32_t gfx_pro_dcache_clean_mva_stock_hook(uint32_t base, uint32_t len);
uint32_t gfx_pro_dcache_clean_inv_mva_range(uint32_t base, uint32_t len);
uint32_t gfx_pro_dcache_inv_mva_range(uint32_t base, uint32_t len);

/* Smart DMA sync helper: uses zero-IPI SCU-coherent MVA range when
 * len <= GFX_CACHE_MVA_THRESHOLD_BYTES (or smp_ctrl == NULL), else 2-phase
 * SMP L1+single-L2 sync. */
uint32_t gfx_pro_dcache_sync_dma_buf(
    uint32_t base,
    uint32_t len,
    uint32_t op_mode,
    GfxProSmpCacheCtrl *smp_ctrl,
    uint32_t self_core_id,
    uint32_t online_mask,
    gfx_pro_send_sgi_fn send_sgi,
    void *sgi_ctx
);

/* =========================================================================
 * 2. 100% Bit-Exact ARMv7 8-Reg LDMIA + ORR Tree + CLZ CPUKIZ Defect Scanner
 *    Drop-in replacement for GFX100S 2.13 stock 0x022aa5a4 + 0x022a9df4 +
 *    0x022aa154 + 0x022a9c34 (recbfCorrectLongExpDefect).
 *    ZERO NEON (0xF2/F3/F4), ZERO VFP/D0..D31 — 100% real Topaz XP4 silicon!
 * ========================================================================= */

typedef struct GfxProCpukizParams {
    uint16_t       *raw_base;          /* Pointer to (0,0) in 16-bit RAW image */
    const uint8_t  *mask1_base;        /* 1-bit MSB-first defect mask (0x80 >> (mx & 7)) */
    const uint8_t  *mask2_base;        /* 1-bit MSB-first secondary/zero-fill mask */
    uint32_t        raw_stride_bytes;  /* Stock [r1 + 0x1c] (even bytes per RAW row) */
    uint32_t        mask_stride_bytes; /* Stock raw_stride_bytes >> 4 */
    uint32_t        geom_w;            /* Stock [r10 + 0x70] (mode 0) or +0x28 (mode != 0) */
    uint32_t        geom_h;            /* Stock [r10 + 0x74] (mode 0) or +0x2c (mode != 0) */
    uint32_t        roi_x0;            /* EEPROM 0x2467 */
    uint32_t        roi_y0;            /* EEPROM 0x2469 */
    uint32_t        roi_w_m1;          /* EEPROM 0x2477 (inclusive end = roi_x0 + roi_w_m1) */
    uint32_t        roi_h_m1;          /* EEPROM 0x2479 (inclusive end = roi_y0 + roi_h_m1) */
    int32_t         mask1_x0;          /* EEPROM 0x246b */
    int32_t         mask1_y0;          /* EEPROM 0x246d */
    uint32_t        bayer_x0;          /* EEPROM 0x247b bit 0 */
    uint32_t        bayer_y0;          /* EEPROM 0x247b bit 1 */
    uint32_t        mode_flag;         /* EEPROM 0x247d (0=interp/zero, !=0=mark 0xFFFF) */
} GfxProCpukizParams;

/* Runs 100% bit-exact NEON+clz 512-px CPUKIZ scan & in-place defect correction.
 * Returns total defect pixels processed. */
uint32_t gfx_pro_cpukiz_scan_neon(const GfxProCpukizParams *p);

#ifdef __arm__
/* Exact stock GFX100S 2.13 ABI hook for 0x022aa5a4:
 *   r0 = ctx ([ctx + 0xe8c] -> sensor mode id -> 0x02295d1c)
 *   r1 = raw_desc ([+0x04] ptr, [+0x08] off, [+0x10] sub, [+0x1c] row_bytes)
 *   r2 = mask1_desc ([+0x04] mask1_base)
 *   r3 = mask2_desc ([+0x04] mask2_base)
 */
void gfx_pro_cpukiz_stock_hook(
    const void *ctx,
    const void *raw_desc,
    const void *mask1_desc,
    const void *mask2_desc
);
#endif

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_STOCK_CAPTURE_TURBO_H */

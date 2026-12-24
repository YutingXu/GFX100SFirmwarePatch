/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_CLARITY_ASYNC_H
#define GFX100S_PRO_CLARITY_ASYNC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * GFX100S 2.13 Clarity Pipeline Accelerator & Zero-Freeze Async Engine
 *
 * Strictly freestanding ARMv7 Cortex-A7 (-Os -mfpu=vfpv3-d16):
 *   - ZERO VFP/NEON, ZERO D16..D31 / Q8..Q15 (100% ThreadX & ISR safe)
 *   - ZERO *UND* symbols, ZERO __aeabi_ldivmod / __aeabi_uldivmod
 *   - ZERO BKUP / NOR flash writes (100% RAM-only, reversible)
 *   - Strict DCCIMVAC on unaligned head/tail cache lines (never pure DCIMVAC)
 *
 * Verified GFX100S 2.13 stock addresses (stock v2.13 RAM):
 *   Dispatcher & 14 stages (opcodes 89..102, LIST_ALL_CLARITY id=6 @ 0x027409c8):
 *     89: recbfClarityAddMargin          0x0230587c  (2x RESZ -> 0x022a742c)
 *     90..92, 98: recbfClarityReszShrink 0x02305a68  (4x RESZ -> 0x022a742c)
 *     93: recbfClarityCreateZerofillMap  0x023064fc  (1x DSP prog 1  -> 0x022b8990)
 *     94..96, 99: recbfClarityMixExpand  0x02305f54  (4x MIX + LPAE  -> 0x022b5430)
 *     97: recbfClarityCreateBaseMap      0x023065ec  (1x DSP prog 12 -> 0x022ba18c)
 *    100: recbfClarityCreateLuminanceMap 0x02306730  (1x DSP prog 11 -> 0x022ba328)
 *    101: recbfClaritySynthesisFilter    0x02306840  (1x MIX + LPAE  -> 0x022b5520)
 *    102: recbfClarityTopicalTone        0x02306a58  (1x DSP prog 10 + LPAE -> 0x022ba47c)
 *
 *   Post-Clarity 1:1 L-size Resize stage (op 26 in LIST_DLM_RAW_CLARITY id=40):
 *     recbfResizeToRecordSizeYC          0x022f7bb0
 *
 *   "Storing..." Lockout Gates (all check *(int8_t*)(ctx + 0x5e6a) != 0):
 *     Early UI/LV unlock check           0x022c39a4 (Clarity check @ 0x022c3a40)
 *     Capture completion mode dispatch   0x022dc62c (Clarity check @ 0x022dc6a4)
 *     MemClarity >768 MiB pool-83 judge  0x022dd164 (cmp 0x30000000 @ 0x022dd180)
 * ========================================================================= */

/* ---- Verified Tier 1 Cache-Nuke Patch Sites (21x 0x012b92f0 -> 0x) ---- */
#define PRO_CLARITY_SITE_RESZ_FLUSH       0x022A7928u /* mov r3, #1 -> #0 (6x saved) */
#define PRO_CLARITY_SITE_MIX_FLUSH        0x022B9270u /* mov r1, #1 -> #0 (5x saved) */
#define PRO_CLARITY_SITE_DSP_ZEROFILL     0x022B8A2Cu /* mov r1, #1 -> #0 (1x saved) */
#define PRO_CLARITY_SITE_DSP_BASEMAP      0x022BA2C4u /* mov r1, #1 -> #0 (1x saved) */
#define PRO_CLARITY_SITE_DSP_LUMAMAP      0x022BA418u /* mov r1, #1 -> #0 (1x saved) */
#define PRO_CLARITY_SITE_DSP_TOPICALTONE  0x022BA5B4u /* mov r1, #1 -> #0 (1x saved) */
#define PRO_CLARITY_SITE_LPAE_MAP_FLUSH   0x02313480u /* mov r3, #1 -> #0 (6x saved) */

#define PRO_CLARITY_INSN_MOV_R1_1         0xE3A01001u
#define PRO_CLARITY_INSN_MOV_R1_0         0xE3A01000u
#define PRO_CLARITY_INSN_MOV_R3_1         0xE3A03001u
#define PRO_CLARITY_INSN_MOV_R3_0         0xE3A03000u

#define PRO_CLARITY_TIER1_SITE_COUNT      7u
#define PRO_CLARITY_NUKES_ELIMINATED      21u

/* Verified MIX descriptor & Clarity hook addresses */
#define PRO_CLARITY_MIX_DESC_ADDR         0x02A2FE90u
#define PRO_CLARITY_MIX_DESC_BYTES        176u

#define PRO_CLARITY_HOOK_EARLY_UNLOCK     0x022C3A40u
#define PRO_CLARITY_HOOK_CAPTURE_MODE     0x022DC6A4u
#define PRO_CLARITY_HOOK_MEM_JUDGE        0x022DD164u
#define PRO_CLARITY_STOCK_MEM_THRESHOLD   0x30000000u /* 768 MiB (805,306,368 B) */
#define PRO_CLARITY_MENU_ID               8u          /* PRO_MENU_ASYNC_CLARITY */

/* Verified stock helpers called by live resize/mem_judge hooks */
#define PRO_CLARITY_FN_POOL_UNUSED_BYTES  0x0229347Cu
#define PRO_CLARITY_FN_RECORD_W_PX        0x012DAED4u
#define PRO_CLARITY_FN_RECORD_H_PX        0x012DB044u

/* ---- Numbers for the planner and its tests only ----
 * These ranges are NOT free. Stock still pool mode 0 owns frames in 0x1_0000_0000 .. 0x1_7084_2C00.
 * Do not map or write them. Borrow from the stock still pool instead, and fall back when it refuses. */
#define PRO_CLARITY_PB_FS_LIMIT           0x130000000ULL
#define PRO_CLARITY_UPPER_BASE            0x130000000ULL
#define PRO_CLARITY_UPPER_LIMIT           0x160000000ULL
#define PRO_CLARITY_STOCK_STILL_BASE      0x16B000000ULL

/* Exact peak scratch for 1 full 102MP (12288x9216) Clarity pyramid slot:
 *   buf_in_full  (12288x9216 x 2B) = 216.00 MiB (226,492,416 B)
 *   buf_syn_full (12288x9216 x 2B) = 216.00 MiB (226,492,416 B)
 *   buf_mid_a/b  ( 3072x2304 x 2B) =  27.00 MiB (2 x 14,155,776 B)
 *   buf_l1_a/b   ( 1600x1216 x 2B) =   7.42 MiB (2 x  3,891,200 B)
 *   buf_coarse   (384x288..48x36)  =   2.00 MiB (all coarse maps + LUTs)
 *   Total exact = 468.42 MiB -> rounded to 16 MiB block = 480.0 MiB (0x1E000000 B) <= 768 MiB! */
#define PRO_CLARITY_SLOT_BYTES            (480u * 1024u * 1024u)
#define PRO_CLARITY_MAX_SLOTS             2u

/* Exact byte sizes of sub-buffers inside a 480 MiB Clarity scratch slot */
#define PRO_CLARITY_FULL_W                12288u
#define PRO_CLARITY_FULL_H                9216u
#define PRO_CLARITY_FULL_BUF_BYTES        (PRO_CLARITY_FULL_W * PRO_CLARITY_FULL_H * 2u) /* 226,492,416 B */
#define PRO_CLARITY_MID_BUF_BYTES         (3072u * 2304u * 2u)                           /*  14,155,776 B */
#define PRO_CLARITY_L1_BUF_BYTES          (1600u * 1216u * 2u)                           /*   3,891,200 B */
#define PRO_CLARITY_COARSE_BUF_BYTES      (2u * 1024u * 1024u)                           /*   2,097,152 B */

/* Return codes for Tier 1B 1:1 L-size resize elision */
#define PRO_CLARITY_RESIZE_SKIP_EXACT     0u /* Exact 1:1 match -> skip HW RESZ */
#define PRO_CLARITY_RESIZE_SKIP_CROP      1u /* <=64px overscan crop adjusted zero-copy -> skip HW RESZ */
#define PRO_CLARITY_RESIZE_REQUIRED       2u /* Downscale or invalid desc -> run stock HW RESZ */

/* Async Clarity slot lifecycle states */
#define PRO_CLARITY_SLOT_IDLE             0u
#define PRO_CLARITY_SLOT_RESERVED         1u
#define PRO_CLARITY_SLOT_RUNNING          2u
#define PRO_CLARITY_SLOT_CLAIMING         3u /* private while layout is published */

/* Capture completion modes for 0x02325728 */
#define PRO_CLARITY_CAP_MODE_ASYNC_READY  1u /* Normal immediate S2/UI unlock (<150 ms) */
#define PRO_CLARITY_CAP_MODE_SYNC_STORING 2u /* Stock blocking "Storing..." mode */

/* Return / error codes */
#define PRO_CLARITY_OK                    0
#define PRO_CLARITY_ERR_NULL             -1
#define PRO_CLARITY_ERR_ORIG_MISMATCH    -2
#define PRO_CLARITY_ERR_RANGE            -3
#define PRO_CLARITY_ERR_BUSY             -4
#define PRO_CLARITY_ERR_CONFLICT         -5
#define PRO_CLARITY_ERR_COPY             -6
#define PRO_CLARITY_ERR_QUEUE            -7

/* ---- Data Structures ---- */

typedef struct ProClarityPatchEntry {
    uint32_t addr;
    uint32_t exp_orig;
    uint32_t patch_word;
    uint8_t  nukes_saved;
    uint8_t  _pad[3];
} ProClarityPatchEntry;

typedef struct ProClarityPatchBackup {
    uint32_t saved_words[PRO_CLARITY_TIER1_SITE_COUNT];
    uint32_t applied_mask;
    uint32_t total_nukes_saved;
} ProClarityPatchBackup;

/* Matches stock 48-byte YC image buffer descriptor used by 0x022f3c80 / 0x022f7bb0 */
typedef struct ProClarityYcDesc {
    uint32_t meta0;        /* +0x00 */
    uint32_t meta1;        /* +0x04 */
    uint32_t pa_lo;        /* +0x08: low 32 bits of physical/buffer address */
    uint32_t pa_hi;        /* +0x0C: high 32 bits (LPAE 34-bit upper SDRAM) */
    uint32_t resv10;       /* +0x10 */
    uint32_t resv14;       /* +0x14 */
    uint32_t total_bytes;  /* +0x18 */
    uint32_t stride_bytes; /* +0x1C: bytes per row (>= width_bytes) */
    uint32_t width_bytes;  /* +0x20: active width in bytes (width_px * 2 for YUV422) */
    uint32_t height_lines; /* +0x24: active height in lines */
    uint32_t flags;        /* +0x28: bit 24 (0x01000000) = valid YC flag */
    uint32_t resv2c;       /* +0x2C */
} ProClarityYcDesc;

typedef struct ProClaritySlotLayout {
    uint64_t slot_base_pa;
    uint64_t slot_end_pa;
    uint64_t in_full_pa;      /* 12288x9216 padded input YUV422 */
    uint64_t syn_full_pa;     /* 12288x9216 synthesis/output YUV422 */
    uint64_t mid_a_pa;        /* 3072x2304 pyramid buffer A */
    uint64_t mid_b_pa;        /* 3072x2304 pyramid buffer B */
    uint64_t l1_a_pa;         /* 1600x1216 L1 + 32px margin A */
    uint64_t l1_b_pa;         /* 1600x1216 L1 + 32px margin B */
    uint64_t coarse_pa;       /* 384x288..48x36 maps + LUTs */
    uint32_t total_used_bytes;
} ProClaritySlotLayout;

typedef struct ProClarityAsyncSlot {
    volatile uint64_t owner;      /* Atomic frame_id (high) and state (low) */
    int32_t           clarity_val; /* -5..+5 */
    ProClaritySlotLayout layout;
    ProClarityYcDesc input;      /* Independent image, valid through worker release */
} ProClarityAsyncSlot;

typedef struct ProClarityAsyncState {
    uint64_t            pool_base_pa;
    uint64_t            pool_bytes;
    uint32_t            slot_count;
    volatile uint32_t   enabled;         /* 1 = Tier 2 async Clarity enabled */
    volatile uint32_t   tier1_enabled;   /* 1 = Tier 1 cache-nuke elimination & L-elision active */
    volatile uint32_t   preshot_active;  /* 1 = Pre-Shot ES owns 0x1_3000_0000 -> fallback to sync! */
    volatile uint32_t   stat_mva_cleans;
    volatile uint32_t   stat_mva_lines;
    volatile uint32_t   stat_resize_elided;
    volatile uint32_t   stat_async_dispatched;
    volatile uint32_t   stat_async_completed;
    volatile uint32_t   stat_sync_fallbacks;
    ProClarityAsyncSlot slots[PRO_CLARITY_MAX_SLOTS];
} ProClarityAsyncState;

#ifndef __arm__
/* Host ASan/UBSan CP15 MVA verification model */
typedef struct ProClarityHostCacheModel {
    uint32_t dccmvac_count;
    uint32_t dccimvac_count;
    uint32_t dcimvac_count;
    uint32_t icimvau_count;
    uint32_t dsb_count;
    uint32_t isb_count;
    uint32_t first_dccimvac;
    uint32_t last_dccimvac;
    uint32_t first_dcimvac;
    uint32_t last_dcimvac;
} ProClarityHostCacheModel;

void pro_clarity_host_set_cache_model(ProClarityHostCacheModel *model);
#endif

/* ---- Tier 1: Targeted MVA Descriptor Maintenance & 21x Cache-Nuke Elimination ---- */

/* Returns pointer to the static table of all 7 verified Clarity cache-nuke sites. */
const ProClarityPatchEntry *pro_clarity_get_tier1_table(uint32_t *out_count);

/* Clean CPU->DMA descriptor range (64 B lines, unsigned wrap-safe, 0 VFP/NEON).
 * Used to replace 4-core 0x012b92f0 nukes before MIX/DSP/RESZ starts. */
uint32_t pro_clarity_clean_desc_mva(uint32_t base, uint32_t len);

/* Safe DMA->CPU invalidate range: ALWAYS uses DCCIMVAC on any unaligned head or
 * tail 64 B line so adjacent dirty variables are NEVER discarded; pure DCIMVAC
 * runs strictly on fully-covered interior lines. */
uint32_t pro_clarity_inv_range_safe(uint32_t base, uint32_t len);

/* Verify exact stock 2.13 instruction words and patch all 7 sites in RAM (0x012b92f0: 21x -> 0x).
 * Automatically cleans D-cache + invalidates I-cache on each patched word. */
int32_t pro_clarity_apply_tier1_patches(
    volatile uint8_t *ram_base,
    uint32_t ram_bytes,
    ProClarityPatchBackup *backup
);

/* Revert all Tier 1 RAM patches cleanly back to verified stock words. */
int32_t pro_clarity_revert_tier1_patches(
    volatile uint8_t *ram_base,
    uint32_t ram_bytes,
    ProClarityPatchBackup *backup
);

/* Safe pre-launch descriptor clean hook for MIX (176 B @ 0x02A2FE90) & DSP (<=64 B cmd). */
uint32_t pro_clarity_sync_hw_desc(
    ProClarityAsyncState *st,
    uint32_t desc_va,
    uint32_t desc_bytes
);

/* ---- Tier 1B: Post-Clarity 1:1 L-Size recbfResizeToRecordSizeYC Elision ---- */

/* Inspects post-Clarity YC descriptor against target record dimensions.
 * Returns PRO_CLARITY_RESIZE_SKIP_EXACT or PRO_CLARITY_RESIZE_SKIP_CROP when
 * HW RESZ can be safely elided (updating yc in-place), else PRO_CLARITY_RESIZE_REQUIRED. */
uint32_t pro_clarity_try_elide_lsize_resize(
    ProClarityAsyncState *st,
    ProClarityYcDesc *yc,
    uint32_t target_w_px,
    uint32_t target_h_px,
    uint32_t op_kind
);

/* ---- Tier 2: Disjoint Upper-SDRAM Clarity Pool & <150 ms Async Early Unlock ---- */

/* Initializes the upper-SDRAM Clarity scratch pool, strictly clamped inside
 * [PRO_CLARITY_UPPER_BASE, PRO_CLARITY_UPPER_LIMIT] (0x1_3000_0000..0x1_6000_0000).
 * Returns number of 480 MiB Clarity slots provisioned (1 for 768 MiB window), or < 0 on error. */
int32_t pro_clarity_async_init(
    ProClarityAsyncState *st,
    uint64_t pool_base_pa,
    uint64_t pool_bytes
);

/* Computes exact 64 B-aligned 34-bit physical layout for a 480 MiB Clarity slot. */
int32_t pro_clarity_build_slot_layout(uint64_t slot_base_pa, ProClaritySlotLayout *out);

/* Mutual exclusion with Pre-Shot ES Ring (which also resides in 0x1_3000_0000..0x1_6000_0000).
 * Refuses if any async Clarity slot is currently active (returns PRO_CLARITY_ERR_BUSY). */
int32_t pro_clarity_set_preshot_active(ProClarityAsyncState *st, uint32_t active);

/* Atomically acquires an IDLE upper-SDRAM Clarity slot for a new frame (returns slot index >= 0
 * or PRO_CLARITY_ERR_BUSY / PRO_CLARITY_ERR_CONFLICT if Pre-Shot ES owns the window). */
int32_t pro_clarity_acquire_slot(
    ProClarityAsyncState *st,
    uint32_t frame_id,
    int32_t clarity_val,
    ProClaritySlotLayout *out_layout
);

/* Caller-supplied transfer and worker. copy must return only after DMA
 * completion and cache synchronization. submit returns zero after accepting
 * the job and must never retain a rejected slot. The worker must call
 * mark_slot_running before use, then release_slot after its last access. */
typedef struct {
    int32_t (*copy)(uint64_t dst_pa, uint64_t src_pa, uint32_t bytes, void *ctx);
    int32_t (*submit)(ProClarityAsyncState *st, uint32_t slot, uint32_t frame_id, void *ctx);
    void *ctx;
} ProClarityWorkerOps;

/* Stages one validated YUV422 frame in an isolated slot. Returns the slot
 * index on acceptance, a negative error for synchronous fallback. */
int32_t pro_clarity_enqueue(ProClarityAsyncState *st, uint32_t frame_id, int32_t clarity_val,
                            const ProClarityYcDesc *src, const ProClarityWorkerOps *ops);

/* The producer must supply a unique frame_id while callbacks may still arrive.
 * Both start and release compare it with the reservation in the same CAS. */
int32_t pro_clarity_mark_slot_running(ProClarityAsyncState *st, uint32_t slot_idx, uint32_t frame_id);

/* Releases a completed/aborted Clarity slot back to IDLE so the next shot can use it. */
int32_t pro_clarity_release_slot(ProClarityAsyncState *st, uint32_t slot_idx, uint32_t frame_id);

/* Counts currently IDLE slots (0 if disabled or Pre-Shot ES active). */
uint32_t pro_clarity_free_slots(const ProClarityAsyncState *st);

/* ---- Verified Stock Lockout Gate Hooks (0x022dd164, 0x022c3a40, 0x022dc6a4) ---- */

/* Hook for 0x022dd164 (MemClarity >768 MiB pool-83 judge):
 * Returns 1 if an upper-SDRAM async slot is available OR stock pool 83 > 768 MiB. */
uint32_t pro_clarity_hook_mem_judge(
    const ProClarityAsyncState *st,
    uint32_t stock_pool83_unused_bytes
);

/* Hook for 0x022c3a40 (0x022c39a4 early UI/live-view unlock check):
 * The caller must establish capture ownership first. Idle capacity and
 * an unsubmitted reservation do not authorize an early release. */
uint32_t pro_clarity_hook_early_unlock(
    const ProClarityAsyncState *st,
    int32_t clarity_val,
    uint32_t clarity_bypassed,
    uint32_t frame_id
);

/* Hook for 0x022dc6a4 (0x022dc62c capture completion dispatch -> 0x02325728):
 * Returns PRO_CLARITY_CAP_MODE_ASYNC_READY (1) for a dispatched job,
 * else PRO_CLARITY_CAP_MODE_SYNC_STORING (2) for safe stock fallback. */
uint32_t pro_clarity_hook_capture_mode(
    ProClarityAsyncState *st,
    int32_t clarity_val,
    uint32_t clarity_bypassed,
    uint32_t frame_id
);

/* ---- Live Runtime State, C Entrypoints & ARMv7-A VFPv4-D16 Trampolines ---- */

/* Slot-local .bss state (0-byte shift to .pro_shared_state; fail-closed until armed). */
extern ProClarityAsyncState g_pro_clarity_state;

/* Who has the mixer, and what happened to it. Read over USB: fields stay in this order. */
typedef struct {
    volatile uint32_t owner;    /* 0 nobody. Bits 0-1: 1 a photo's job, 2 Live View, 3 Live View closing its job. Above: turn */
    uint32_t photo_return;
    uint32_t refused;           /* photos after which AHEAD did not start, because Live View uses the mixer */
    uint32_t refused_photo;
    uint32_t photo_waits, live_waits;
    volatile uint32_t photo_gave_up;    /* photo jobs that stopped waiting because one turn lasted 10 s. AHEAD then stays out */
    uint32_t live_skipped;      /* frames of Live View left unmixed */
    uint32_t live_gave_up;
    uint32_t live_mode;         /* its present job: 0 as in stock, 1 with the lock, 2 left out */
    uint32_t live_jobs;
    uint32_t live_longest;      /* longest wait of Live View, in steps of 10 ms */
    volatile uint32_t live_waiting;
    volatile uint32_t on;       /* the last job asked for the lock */
    volatile uint32_t after;    /* photo number + 1: AHEAD lets the next one start while this one is worked on */
    uint32_t early_photos, early_last;  /* photos that did start early, and the last one, number + 1 */
    uint32_t stock_met;         /* jobs without the lock that found the mixer in use */
    volatile uint32_t early[4]; /* one bit per photo number: started early */
    uint32_t turns;             /* number of the last turn */
    volatile uint32_t gave_up_on;   /* the turn a photo gave up on */
    volatile uint32_t jobs_failed;  /* photo jobs left out, or ended by stock with its error. The photo is saved with an unfinished picture */
} ProClarityMix;
extern ProClarityMix g_pro_clarity_mix;

uint32_t gfx_pro_clarity_hook_mem_judge(uint32_t stock, uint32_t photo);
uint32_t gfx_pro_clarity_next_shot(const uint32_t *done, uint32_t action, const uint8_t *frame, uint32_t photo);
int32_t  gfx_pro_clarity_early_unlock_eval(int32_t clarity_val);
int32_t  gfx_pro_clarity_capture_mode_eval(int32_t clarity_val);

#if defined(__arm__)
void gfx_pro_tramp_clarity_mem_judge(void);     /* aapcs_sym_order @ 0x022DD164 (exp 0xE92D4830) */
void gfx_pro_tramp_clarity_next_shot(void);     /* call @ 0x022EBC30 (exp 0xEB0099BE) */
void gfx_pro_tramp_clarity_play_ready(void);    /* entry @ 0x022ECF94 (exp 0xE92D4830) */
void gfx_pro_tramp_clarity_mix_photo(void);     /* entry @ 0x022B9034 (exp 0xE92D49F0) */
void gfx_pro_tramp_clarity_mix_live(void);      /* entry @ 0x0238CD98 (exp 0xE92D48F0) */
void gfx_pro_tramp_clarity_mix_live_end(void);  /* entry @ 0x0238D154 (exp 0xE92D4800) */
void gfx_pro_tramp_clarity_photo_joins(void);   /* entry @ 0x022E0034 (exp 0xE92D4800) */
uint32_t gfx_pro_clarity_leave_shooting(uint32_t row); /* call @ 0x02227360 (exp 0xEB019225) */
/* Not hooked. The first only concerns the review image. The second picks the RAW stage list, so
 * answering "no Clarity" there would drop Clarity from the photo. */
void gfx_pro_tramp_clarity_early_unlock(void);  /* zclob_sym_order @ 0x022C3A40 (exp 0xE1D536DA) */
void gfx_pro_tramp_clarity_capture_mode(void);  /* zclob_sym_order @ 0x022DC6A4 (exp 0xE1D536DA) */
#endif

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_CLARITY_ASYNC_H */

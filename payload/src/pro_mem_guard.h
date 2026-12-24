/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 Compact Runtime Memory Guard Layer (`pro_mem_guard.h`)
 *
 * Strictly freestanding, `-mfpu=vfpv3-d16` safe (ZERO D16..D31 registers, ZERO libc,
 * ZERO 64-bit EABI division, ZERO MMIO writes).
 *
 * Provides:
 *   1. Fixed 128-byte seqlock-protected telemetry block `ProGuardTelem` at `0x0089F980`
 *      (inside free top half-page `0x0089F980..0x0089FFFF`), safely readable over USB FF80.
 *   2. Atomic `active_hook_depth` in-flight refcount for safe USB live `hotreload` drain.
 *   3. Per-hook-class SP watermarks (`min_sp_seen`, `max_sp_seen`, `hook_enter_cnt`).
 *   4. Strict address-range & overflow-safe geometry validators (`gfx_pro_valid_osd_fb_span`,
 *      `gfx_pro_valid_sync_hook_addr`, `gfx_pro_mul3_u32_checked`).
 *   5. Cortex-A7 64-byte `DCCMVAC` cache clean helper (`gfx_pro_guard_clean_dcache`).
 *
 * On non-ARMv7 hosts (macOS/Linux ASan+UBSan harnesses), compiles cleanly with
 * host-safe inline shims so firmware C TUs remain directly fuzzable without touching
 * raw physical addresses.
 */

#ifndef GFX100S_PRO_MEM_GUARD_H
#define GFX100S_PRO_MEM_GUARD_H

#include "pro_config.h"

/* Reserved telemetry block in top half-page (0x0089F980..0x0089F9FF = 128 B = 2 cache lines) */
#define PRO_GUARD_TELEM_ADDR      0x0089F980u
#define PRO_GUARD_TELEM_MAGIC     0x31444750u /* 'PGD1' */
#define PRO_GUARD_TELEM_INITING   0x54494E49u /* 'INIT' CAS sentinel for 4-core SMP cold-init */
#define PRO_GUARD_TELEM_VERSION   2u
#define PRO_GUARD_HOOK_SLOTS      4u

/* Catalog-verified GFX100S 2.13 address boundaries */
#define PRO_DRAM_FW_RO_END        0x0466C000u /* Full unpacked GFX100S 2.13 RAM image end (code verified past 0x04300000!) */
#define PRO_DRAM_LOW_LIMIT        0x80000000u /* Real-silicon mapped SDRAM ceiling (LPAE=False: 0x80000000..0xEFFFFFFF unmapped!) */
#define PRO_SYNC_HOOK_MIN         0x00040000u
#define PRO_SYNC_HOOK_MAX         0x0466C000u /* Full unpacked GFX100S 2.13 firmware RAM image end */

/* Hook classes for per-context SP watermarks & entry counters */
enum {
    PRO_GUARD_SLOT_EYE_AF  = 0u, /* 0x025A7840 gfx_single_eye_search_fast */
    PRO_GUARD_SLOT_LCDC1   = 1u, /* 0x0126946C gfx_pro_osd_hook_from_lcdc1 */
    PRO_GUARD_SLOT_MENU    = 2u, /* 0x02170F44 / 0x021697E4 / 0x0215B650 / 0x0215DEBC */
    PRO_GUARD_SLOT_SYNC_CB = 3u  /* gfx_pro_sync_icache_cb */
};

/* Guard fault / rejection codes */
enum {
    PRO_GUARD_ERR_NONE          = 0u,
    PRO_GUARD_ERR_BAD_FB_ADDR   = 1u,
    PRO_GUARD_ERR_BAD_FB_SPAN   = 2u,
    PRO_GUARD_ERR_BKUP_BLOCKED  = 3u,
    PRO_GUARD_ERR_BAD_SYNC_ADDR = 4u,
    PRO_GUARD_ERR_EYE_NULL_ARG  = 5u,
    PRO_GUARD_ERR_EYE_BAD_DIM   = 6u,
    PRO_GUARD_ERR_EYE_BAD_TREE  = 7u,
    PRO_GUARD_ERR_MENU_CLAMPED  = 8u,
    PRO_GUARD_ERR_SPAN_OVERFLOW = 9u
};

/* Exact 128-byte (32 x u32 = 2 Cortex-A7 cache lines) telemetry layout @ 0x0089F980 */
typedef struct {
    u32 magic;                               /* +0x00: 'PGD1' (0x31444750) */
    u32 version;                             /* +0x04: PRO_GUARD_TELEM_VERSION */
    u32 seq;                                 /* +0x08: seqlock (even=stable, odd=updating) */
    u32 active_hook_depth;                   /* +0x0C: atomic count of cores inside mod hooks */
    u32 reject_total;                        /* +0x10: total rejected/clamped guard events */
    u32 bkup_blocked;                        /* +0x14: blocked invalid/OOB BKUP pass-through commits */
    u32 bad_fb_addr;                         /* +0x18: rejected OSD FB addresses or spans */
    u32 bad_span;                            /* +0x1C: rejected overflow/geometry spans */
    u32 bad_sync_addr;                       /* +0x20: rejected PRO_SYNC_LIST_ADDR entries */
    u32 eye_guard_hits;                      /* +0x24: rejected eye_fast_neon args/trees */
    u32 menu_clamped;                        /* +0x28: clamped OOB menu_get values */
    u32 stack_warn;                          /* +0x2C: low-SP / alignment warnings */
    u32 last_err_code;                       /* +0x30: most recent PRO_GUARD_ERR_* */
    u32 last_caller_lr;                      /* +0x34: return address of last fault caller */
    u32 last_bad_addr;                       /* +0x38: offending address or value */
    u32 last_bad_aux;                        /* +0x3C: offending size / disp_grp / detail */
    u32 min_sp_seen[PRO_GUARD_HOOK_SLOTS];   /* +0x40..+0x4F: lowest SP observed per hook slot */
    u32 max_sp_seen[PRO_GUARD_HOOK_SLOTS];   /* +0x50..+0x5F: highest SP observed per hook slot */
    u32 hook_enter_cnt[PRO_GUARD_HOOK_SLOTS];/* +0x60..+0x6F: entry counts per hook slot */
    /* Version 2 uses the four former padding words. One mask bit per hook slot.
     * Corrections occur before entering C. Warnings are sampled inside C. */
    u32 lcdc1_realign_count;                 /* +0x70: extra word saved at display entry */
    u32 lcdc1_last_realign_sp;               /* +0x74: input SP before that save */
    u32 stack_alignment_mask;                /* +0x78: hooks with an unaligned SP */
    u32 stack_range_mask;                    /* +0x7C: hooks outside the DRAM bounds */
} ProGuardTelem;

_Static_assert(sizeof(ProGuardTelem) == 128u, "ProGuardTelem must be exactly 128 bytes");

/* Overflow-safe 3-way unsigned 32-bit multiplication (uses u64 intermediates, zero EABI div) */
static inline u32 gfx_pro_mul3_u32_checked(u32 a, u32 b, u32 c, u32 *out) {
    u64 ab = (u64)a * (u64)b;
    if (ab > 0xFFFFFFFFull) return 0u;
    u64 abc = ab * (u64)c;
    if (abc > 0xFFFFFFFFull) return 0u;
    if (out) *out = (u32)abc;
    return 1u;
}

/* Validate hook address for DCCMVAC sync list (0x00040000..0x0466BFFC, 4-byte aligned;
 * matches pro_rtos_trampolines.S PRO_SYNC_HOOK_MAX = 0x0466C000). */
static inline u32 gfx_pro_valid_sync_hook_addr(u32 addr) {
    return (addr >= PRO_SYNC_HOOK_MIN && addr < PRO_SYNC_HOOK_MAX && (addr & 3u) == 0u) ? 1u : 0u;
}

#if defined(__arm__) && !defined(PRO_MEM_GUARD_HOST)

void gfx_pro_guard_clean_dcache(u32 addr, u32 len);
void gfx_pro_guard_init(void);
void gfx_pro_guard_lcdc1_realign(u32 incoming_sp);
void gfx_pro_guard_hook_enter(u32 slot);
void gfx_pro_guard_hook_exit(u32 slot);
void gfx_pro_guard_record_fault(u32 err_code, u32 bad_addr, u32 bad_aux);
u32  gfx_pro_valid_osd_fb_span(u32 addr, u32 stride_px, u32 w, u32 h);

#else

/* Host ASan/UBSan test shims (no raw ARMv7 MMIO/physical addresses or CP15 ops) */
static inline void gfx_pro_guard_clean_dcache(u32 addr, u32 len) {
    (void)addr;
    (void)len;
}

static inline void gfx_pro_guard_init(void) {}

static inline void gfx_pro_guard_hook_enter(u32 slot) {
    (void)slot;
}

static inline void gfx_pro_guard_hook_exit(u32 slot) {
    (void)slot;
}

static inline void gfx_pro_guard_record_fault(u32 err_code, u32 bad_addr, u32 bad_aux) {
    (void)err_code;
    (void)bad_addr;
    (void)bad_aux;
}

static inline u32 gfx_pro_valid_osd_fb_span(u32 addr, u32 stride_px, u32 w, u32 h) {
    if (addr == 0u || (addr & 3u) != 0u) return 0u;
    if (w < 320u || w > 2048u || h < 240u || h > 1536u) return 0u;
    if (stride_px < w || stride_px > 2048u) return 0u;
    return 1u;
}

#endif /* defined(__arm__) && !defined(PRO_MEM_GUARD_HOST) */

#endif /* GFX100S_PRO_MEM_GUARD_H */

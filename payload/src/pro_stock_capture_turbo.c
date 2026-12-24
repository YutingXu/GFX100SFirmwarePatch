/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_stock_capture_turbo.h"
#if defined(__arm__)
#include "pro_hw_diag_log.h"
#endif

#include <stddef.h>

#if defined(__arm__)
#define GFX_CACHE_NO_NEON        __attribute__((noinline, target("no-neon,no-d32")))
#define GFX_CACHE_INLINE_NO_NEON static inline __attribute__((always_inline, target("no-neon,no-d32")))
#define GFX_D16_SAFE             __attribute__((target("no-neon,no-d32")))
#define GFX_D16_SAFE_NOINLINE    __attribute__((noinline, target("no-neon,no-d32")))
#else
#define GFX_CACHE_NO_NEON        __attribute__((noinline))
#define GFX_CACHE_INLINE_NO_NEON static inline __attribute__((always_inline))
#define GFX_D16_SAFE
#define GFX_D16_SAFE_NOINLINE    __attribute__((noinline))
#endif

/* =========================================================================
 * CP15 Hardware Abstraction (ARMv7 Cortex-A7 vs Host ASan/UBSan Model)
 * ========================================================================= */

#if defined(__arm__)

GFX_CACHE_INLINE_NO_NEON uint32_t cp15_read_clidr(void) {
    uint32_t v;
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 1" : "=r"(v));
    return v;
}

GFX_CACHE_INLINE_NO_NEON uint32_t cp15_read_ctr(void) {
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(v));
    return v;
}

/* IRQ-masked CSSELR write + ISB + CCSIDR read so an interrupt running a cache
 * maintenance routine between CSSELR and CCSIDR cannot clobber CSSELR. */
GFX_CACHE_INLINE_NO_NEON uint32_t cp15_read_ccsidr_for_level(uint32_t level_bits) {
    uint32_t cpsr;
    uint32_t ccsidr;
    __asm__ volatile(
        "mrs %[cpsr], cpsr\n\t"
        "cpsid i\n\t"
        "mcr p15, 2, %[lvl], c0, c0, 0\n\t"
        "isb sy\n\t"
        "mrc p15, 1, %[ccsidr], c0, c0, 0\n\t"
        "msr cpsr_c, %[cpsr]\n\t"
        : [cpsr] "=&r"(cpsr), [ccsidr] "=r"(ccsidr)
        : [lvl] "r"(level_bits)
        : "memory"
    );
    return ccsidr;
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccisw(uint32_t val) {
    __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(val) : "memory");
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccsw(uint32_t val) {
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 2" :: "r"(val) : "memory");
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccmvac(uint32_t mva) {
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(mva) : "memory");
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccimvac(uint32_t mva) {
    __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(mva) : "memory");
}

GFX_CACHE_INLINE_NO_NEON void cp15_dcimvac(uint32_t mva) {
    __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(mva) : "memory");
}

GFX_CACHE_INLINE_NO_NEON void arm_dsb_sy(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

GFX_CACHE_INLINE_NO_NEON void arm_dmb_sy(void) {
    __asm__ volatile("dmb sy" ::: "memory");
}

GFX_CACHE_INLINE_NO_NEON void arm_wfe(void) {
    __asm__ volatile("wfe" ::: "memory");
}

GFX_CACHE_INLINE_NO_NEON void arm_sev(void) {
    __asm__ volatile("sev" ::: "memory");
}

#else /* Host build for ASan / UBSan / multi-threaded SMP tests */

static GfxProHostCp15Model *g_host_cp15 = NULL;

void gfx_pro_host_set_cp15_model(GfxProHostCp15Model *model) {
    __atomic_store_n(&g_host_cp15, model, __ATOMIC_RELEASE);
}

GFX_CACHE_INLINE_NO_NEON GfxProHostCp15Model *host_model(void) {
    return __atomic_load_n(&g_host_cp15, __ATOMIC_ACQUIRE);
}

GFX_CACHE_INLINE_NO_NEON uint32_t cp15_read_clidr(void) {
    GfxProHostCp15Model *m = host_model();
    return m ? m->clidr : 0x0A200023u;
}

GFX_CACHE_INLINE_NO_NEON uint32_t cp15_read_ctr(void) {
    GfxProHostCp15Model *m = host_model();
    return m ? m->ctr : 0x84448004u; /* 64 B D-cache line */
}

GFX_CACHE_INLINE_NO_NEON uint32_t cp15_read_ccsidr_for_level(uint32_t level_bits) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        __atomic_fetch_add(&m->isb_count, 1u, __ATOMIC_RELAXED);
        return m->ccsidr_by_level[(level_bits >> 1u) & 3u];
    }
    return 0u;
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccisw(uint32_t val) {
    (void)val;
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        __atomic_fetch_add(&m->dccisw_count, 1u, __ATOMIC_RELAXED);
    }
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccsw(uint32_t val) {
    (void)val;
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        __atomic_fetch_add(&m->dccsw_count, 1u, __ATOMIC_RELAXED);
    }
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccmvac(uint32_t mva) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        uint32_t prev = __atomic_fetch_add(&m->dccmvac_count, 1u, __ATOMIC_RELAXED);
        if (prev == 0u) {
            m->last_mva_first = mva;
        }
        m->last_mva_last = mva;
    }
}

GFX_CACHE_INLINE_NO_NEON void cp15_dccimvac(uint32_t mva) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        uint32_t prev = __atomic_fetch_add(&m->dccimvac_count, 1u, __ATOMIC_RELAXED);
        if (prev == 0u) {
            m->last_mva_first = mva;
            m->last_dccimvac_first = mva;
        }
        m->last_mva_last = mva;
        m->last_dccimvac_last = mva;
    }
}

GFX_CACHE_INLINE_NO_NEON void cp15_dcimvac(uint32_t mva) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        uint32_t prev = __atomic_fetch_add(&m->dcimvac_count, 1u, __ATOMIC_RELAXED);
        if (prev == 0u) {
            m->last_mva_first = mva;
            m->last_dcimvac_first = mva;
        }
        m->last_mva_last = mva;
        m->last_dcimvac_last = mva;
    }
}

GFX_CACHE_INLINE_NO_NEON void arm_dsb_sy(void) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        __atomic_fetch_add(&m->dsb_count, 1u, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

GFX_CACHE_INLINE_NO_NEON void arm_dmb_sy(void) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        __atomic_fetch_add(&m->dmb_count, 1u, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

GFX_CACHE_INLINE_NO_NEON void arm_wfe(void) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        __atomic_fetch_add(&m->wfe_count, 1u, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
}

GFX_CACHE_INLINE_NO_NEON void arm_sev(void) {
    GfxProHostCp15Model *m = host_model();
    if (m != NULL) {
        __atomic_fetch_add(&m->sev_count, 1u, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

#endif

/* =========================================================================
 * 1. SMP-Safe L1-Only Peer + Single-L2 Cache Sync & Unsigned MVA-Range Ops
 *    ZERO VFP/NEON (guaranteed by GFX_CACHE_NO_NEON = target("no-neon,no-d32"))
 * ========================================================================= */

GFX_CACHE_NO_NEON
static uint32_t dcache_walk_level_range(
    uint32_t first_level,
    uint32_t end_level,
    uint32_t op_mode
) {
    uint32_t clidr = cp15_read_clidr();
    uint32_t total_lines = 0u;

    if (end_level > 7u) {
        end_level = 7u;
    }
    if (first_level >= end_level) {
        arm_dsb_sy();
        return 0u;
    }

    for (uint32_t level = first_level; level < end_level; level++) {
        uint32_t ctype = (clidr >> (level * 3u)) & 7u;
        if (ctype < 2u) {
            /* 0 = none, 1 = I-cache only; skip */
            continue;
        }

        uint32_t level_bits = level << 1u;
        uint32_t ccsidr     = cp15_read_ccsidr_for_level(level_bits);

        uint32_t line_shift = (ccsidr & 7u) + 4u;
        uint32_t max_way    = (ccsidr >> 3u) & 0x3FFu;
        uint32_t max_set    = (ccsidr >> 13u) & 0x7FFFu;
        uint32_t way_shift  = (max_way == 0u) ? 0u : (uint32_t)__builtin_clz(max_way);

        /* Hoist op_mode branch OUTSIDE the inner (set, way) loop! */
        if (op_mode == GFX_CACHE_OP_CLEAN_ONLY) {
            uint32_t set = max_set + 1u;
            while (set-- > 0u) {
                uint32_t set_bits = level_bits | (set << line_shift);
                uint32_t way = max_way + 1u;
                while (way-- > 0u) {
                    uint32_t sw = set_bits | (way << way_shift);
                    cp15_dccsw(sw);
                }
            }
        } else {
            /* Default / GFX_CACHE_OP_CLEAN_INV: DCCISW */
            uint32_t set = max_set + 1u;
            while (set-- > 0u) {
                uint32_t set_bits = level_bits | (set << line_shift);
                uint32_t way = max_way + 1u;
                while (way-- > 0u) {
                    uint32_t sw = set_bits | (way << way_shift);
                    cp15_dccisw(sw);
                }
            }
        }
        total_lines += (max_set + 1u) * (max_way + 1u);
    }

    arm_dsb_sy();
    return total_lines;
}

GFX_CACHE_NO_NEON
uint32_t gfx_pro_dcache_clean_inv_l1_only(uint32_t op_mode) {
    uint32_t clidr = cp15_read_clidr();
    /* LoUIS (CLIDR[23:21]) = 1 on Cortex-A7 -> private L1 only (level 0). */
    uint32_t louis = (clidr >> 21u) & 7u;
    if (louis == 0u) {
        /* Fallback: if LoUIS is 0, check if L1 D-cache exists directly. */
        uint32_t ctype0 = clidr & 7u;
        if (ctype0 >= 2u) {
            louis = 1u;
        }
    }
    return dcache_walk_level_range(0u, louis, op_mode);
}

GFX_CACHE_NO_NEON
uint32_t gfx_pro_dcache_clean_inv_l2_once(uint32_t op_mode) {
    uint32_t clidr = cp15_read_clidr();
    /* LoUIS = 1, LoC (CLIDR[26:24]) = 2 on Cortex-A7 -> shared L2 only (level 1). */
    uint32_t louis = (clidr >> 21u) & 7u;
    uint32_t loc   = (clidr >> 24u) & 7u;
    if (loc <= louis) {
        arm_dsb_sy();
        return 0u;
    }
    return dcache_walk_level_range(louis, loc, op_mode);
}

GFX_CACHE_NO_NEON
uint32_t gfx_pro_smp_dcache_peer_cb(GfxProSmpCacheCtrl *ctrl, uint32_t core_id) {
    if (ctrl == NULL || core_id >= GFX_PRO_MAX_CORES) {
        return 0u;
    }
    /* Acquire op_mode and spin_limit published by coordinator before SGI */
    uint32_t op_mode    = __atomic_load_n(&ctrl->op_mode, __ATOMIC_ACQUIRE);
    uint32_t spin_limit = __atomic_load_n(&ctrl->spin_limit, __ATOMIC_ACQUIRE);
    if (spin_limit == 0u) {
        spin_limit = GFX_PRO_SMP_SPIN_LIMIT;
    }

    /* Phase 1: Drain private L1 data cache only (LoUIS) */
    uint32_t lines = gfx_pro_dcache_clean_inv_l1_only(op_mode);

    /* Publish completion into this core's dedicated 64B slot, then clean+inv
     * that single slot line so peer L1 holds ZERO dirty lines during Phase 2! */
    ctrl->core[core_id].l1_lines_walked = lines;
    __atomic_store_n(&ctrl->core[core_id].l1_done, 1u, __ATOMIC_RELEASE);
    cp15_dccimvac((uint32_t)(uintptr_t)&ctrl->core[core_id]);
    arm_dsb_sy();
    arm_sev();

    /* Phase 2: Park in WFE until coordinator finishes walking shared L2 and
     * sets l2_done = 1 + SEV, preventing any peer L1 re-dirtying race. */
    uint32_t spins = 0u;
    while (__atomic_load_n(&ctrl->l2_done, __ATOMIC_ACQUIRE) == 0u) {
        arm_wfe();
        if (++spins >= spin_limit) {
            break;
        }
    }
    return lines;
}

GFX_CACHE_NO_NEON
uint32_t gfx_pro_smp_dcache_sync_coord(
    GfxProSmpCacheCtrl *ctrl,
    uint32_t self_core_id,
    uint32_t online_mask,
    uint32_t op_mode,
    gfx_pro_send_sgi_fn send_sgi,
    void *sgi_ctx
) {
    if (ctrl == NULL || self_core_id >= GFX_PRO_MAX_CORES) {
        return 0u;
    }

    uint32_t mask = online_mask & ((1u << GFX_PRO_MAX_CORES) - 1u);
    uint32_t self_bit = 1u << self_core_id;
    mask |= self_bit;

    uint32_t spin_limit = ctrl->spin_limit;
    if (spin_limit == 0u) {
        spin_limit = GFX_PRO_SMP_SPIN_LIMIT;
    }

    __atomic_store_n(&ctrl->op_mode, op_mode, __ATOMIC_RELAXED);
    __atomic_store_n(&ctrl->l2_done, 0u, __ATOMIC_RELAXED);
    ctrl->l2_lines_walked = 0u;
    ctrl->l2_core_id = self_core_id;
    ctrl->timed_out_mask = 0u;
    for (uint32_t c = 0u; c < GFX_PRO_MAX_CORES; c++) {
        uint32_t init_done = ((mask & (1u << c)) != 0u) ? 0u : 1u;
        __atomic_store_n(&ctrl->core[c].l1_done, init_done, __ATOMIC_RELAXED);
        ctrl->core[c].l1_lines_walked = 0u;
    }

    /* Release barrier before firing peer SGI */
    arm_dsb_sy();

    uint32_t peer_mask = mask & ~self_bit;
    if (peer_mask != 0u && send_sgi != NULL) {
        if (send_sgi(peer_mask, sgi_ctx) != 0u) {
            /* SGI delivery failed: still flush local L1 + L2 safely & release */
            uint32_t l1 = gfx_pro_dcache_clean_inv_l1_only(op_mode);
            ctrl->core[self_core_id].l1_lines_walked = l1;
            __atomic_store_n(&ctrl->core[self_core_id].l1_done, 1u, __ATOMIC_RELEASE);
            uint32_t l2 = gfx_pro_dcache_clean_inv_l2_once(op_mode);
            ctrl->l2_lines_walked = l2;
            __atomic_store_n(&ctrl->l2_done, 1u, __ATOMIC_RELEASE);
            arm_dsb_sy();
            arm_sev();
            return l1 + l2;
        }
    }

    /* Phase 1: Drain initiating core's own L1 concurrently with peers */
    uint32_t self_l1 = gfx_pro_dcache_clean_inv_l1_only(op_mode);
    ctrl->core[self_core_id].l1_lines_walked = self_l1;
    __atomic_store_n(&ctrl->core[self_core_id].l1_done, 1u, __ATOMIC_RELEASE);

    /* Wait (WFE + bounded timeout) until ALL online peers finish draining L1 */
    if (peer_mask != 0u && send_sgi != NULL) {
        for (uint32_t c = 0u; c < GFX_PRO_MAX_CORES; c++) {
            uint32_t spins = 0u;
            while (__atomic_load_n(&ctrl->core[c].l1_done, __ATOMIC_ACQUIRE) == 0u) {
                arm_wfe();
                if (++spins >= spin_limit) {
                    ctrl->timed_out_mask |= (1u << c);
                    break;
                }
            }
        }
    }
    /* Acquire barrier before Phase 2 shared L2 walk */
    arm_dmb_sy();

    /* Phase 2: Drain shared L2 ONCE while peers are parked in WFE */
    uint32_t l2 = gfx_pro_dcache_clean_inv_l2_once(op_mode);
    ctrl->l2_lines_walked = l2;

    /* Release parked peer cores cleanly */
    __atomic_store_n(&ctrl->l2_done, 1u, __ATOMIC_RELEASE);
    arm_dsb_sy();
    arm_sev();
    return self_l1 + l2;
}

GFX_CACHE_INLINE_NO_NEON uint32_t read_dcache_line_shift(void) {
    uint32_t ctr = cp15_read_ctr();
    uint32_t dminline = (ctr >> 16u) & 0xFu;
    /* CTR.DminLine encodes log2(words_per_line); bytes = 4 << DminLine.
     * Cortex-A7 has DminLine = 4 -> line_shift = 6 (64 bytes). */
    if (dminline == 0u || dminline > 10u) {
        return 6u;
    }
    return dminline + 2u;
}

GFX_CACHE_NO_NEON
static uint32_t dcache_mva_range_impl(uint32_t base, uint32_t len, uint32_t op_mode) {
    if (len == 0u) {
        return 0u;
    }
    uint32_t line_shift = read_dcache_line_shift();
    uint32_t line_size  = 1u << line_shift;
    uint32_t line_mask  = line_size - 1u;

    uint32_t cur = base & ~line_mask;
    uint32_t len_m1 = len - 1u;
    uint32_t end_m1 = (len_m1 > (UINT32_MAX - base)) ? UINT32_MAX : (base + len_m1);
    uint32_t end_aligned = end_m1 & ~line_mask;
    /* Unsigned difference guarantees wrap-safe behavior across 0x80000000+ */
    uint32_t lines = ((end_aligned - cur) >> line_shift) + 1u;
    uint32_t count = lines;

    arm_dsb_sy();
    if (op_mode == GFX_CACHE_OP_CLEAN_ONLY) {
        while (count >= 8u) {
            cp15_dccmvac(cur); cur += line_size;
            cp15_dccmvac(cur); cur += line_size;
            cp15_dccmvac(cur); cur += line_size;
            cp15_dccmvac(cur); cur += line_size;
            cp15_dccmvac(cur); cur += line_size;
            cp15_dccmvac(cur); cur += line_size;
            cp15_dccmvac(cur); cur += line_size;
            cp15_dccmvac(cur); cur += line_size;
            count -= 8u;
        }
        while (count != 0u) {
            cp15_dccmvac(cur);
            cur += line_size;
            count--;
        }
    } else if (op_mode == GFX_CACHE_OP_INV_ONLY) {
        /* NEVER pure-DCIMVAC a partially covered head or tail line!
         * Unaligned head/tail lines MUST use DCCIMVAC so dirty adjacent
         * variables sharing the same 64B line are written back first. */
        uint32_t head_unaligned = (base & line_mask) != 0u;
        uint32_t tail_unaligned = (end_m1 & line_mask) != line_mask;

        if (count == 1u) {
            if (head_unaligned || tail_unaligned) {
                cp15_dccimvac(cur);
            } else {
                cp15_dcimvac(cur);
            }
        } else {
            if (head_unaligned) {
                cp15_dccimvac(cur);
                cur += line_size;
                count--;
            }
            if (tail_unaligned && count != 0u) {
                count--; /* Reserve unaligned tail for DCCIMVAC below */
            }
            while (count >= 4u) {
                cp15_dcimvac(cur); cur += line_size;
                cp15_dcimvac(cur); cur += line_size;
                cp15_dcimvac(cur); cur += line_size;
                cp15_dcimvac(cur); cur += line_size;
                count -= 4u;
            }
            while (count != 0u) {
                cp15_dcimvac(cur);
                cur += line_size;
                count--;
            }
            if (tail_unaligned) {
                cp15_dccimvac(end_aligned);
            }
        }
    } else {
        while (count >= 4u) {
            cp15_dccimvac(cur); cur += line_size;
            cp15_dccimvac(cur); cur += line_size;
            cp15_dccimvac(cur); cur += line_size;
            cp15_dccimvac(cur); cur += line_size;
            count -= 4u;
        }
        while (count != 0u) {
            cp15_dccimvac(cur);
            cur += line_size;
            count--;
        }
    }
    arm_dsb_sy();
    return lines;
}

GFX_CACHE_NO_NEON
uint32_t gfx_pro_dcache_clean_mva_range(uint32_t base, uint32_t len) {
    return dcache_mva_range_impl(base, len, GFX_CACHE_OP_CLEAN_ONLY);
}

/* Cold whole-cache fallback for stock 0x00059224(0, 0) calls */
__attribute__((used)) GFX_CACHE_NO_NEON
static uint32_t dcache_clean_all_cold(void) {
#if defined(__arm__)
    gfx_pro_diag_note_cache_all();
#endif
    uint32_t clidr = cp15_read_clidr();
    uint32_t loc   = (clidr >> 24u) & 7u;
    if (loc == 0u) {
        loc = 2u;
    }
    return dcache_walk_level_range(0u, loc, GFX_CACHE_OP_CLEAN_ONLY);
}

/* Exact stock ABI wrapper for 0x00059224(base, len):
 * Stock 0x00059244..0x00059254 treats base==0 OR len==0 (e.g. 0x012b9258 calling
 * 0x00059224(0, 0) for every 4-core DMA cache flush!) as whole-cache L1+L2 DCCSW!
 * Zero-stack pure ARMv7 leaf for base != 0 && len != 0: 8x-unrolled DCCMVAC,
 * unsigned overflow-safe across 0x80000000+, beats stock even on 128 B tables! */
#if defined(__arm__) && !defined(__thumb__)
__attribute__((naked, noinline, target("no-neon,no-d32")))
uint32_t gfx_pro_dcache_clean_mva_stock_hook(
    __attribute__((unused)) uint32_t base,
    __attribute__((unused)) uint32_t len
) {
    __asm__ volatile(
        "cmp   r0, #0\n\t"
        "cmpne r1, #0\n\t"
        "beq   dcache_clean_all_cold\n\t"     /* tail-branch on base==0 || len==0 */
        "mov   r3, #64\n\t"                   /* Fixed Cortex-A7 D-cache line size (64 B, #384) */
        "mov   r12, #63\n\t"                  /* line_mask = 63 */
        "sub   r1, r1, #1\n\t"                /* len_m1 */
        "adds  r1, r0, r1\n\t"                /* end_m1 (clamped on 32-bit wrap) */
        "mvncs r1, #0\n\t"
        "bic   r0, r0, r12\n\t"               /* cur = base & ~63 */
        "bic   r1, r1, r12\n\t"               /* end_aligned */
        "sub   r1, r1, r0\n\t"                /* span_bytes */
        "lsr   r2, r1, #6\n\t"                /* lines - 1 */
        "add   r1, r2, #1\n\t"                /* r1 = lines (saved for return) */
        "mov   r12, r1\n\t"                   /* r12 = loop count */
        "dsb   sy\n\t"                        /* order prior writes before DCCMVAC (match stock 0x00059260) */
        "cmp   r12, #8\n\t"
        "blo   2f\n\t"
        "sub   r12, r12, #8\n\t"
        "1:\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "subs  r12, r12, #8\n\t"
        "bhs   1b\n\t"
        "adds  r12, r12, #8\n\t"
        "beq   3f\n\t"
        "2:\n\t"
        "mcr   p15, 0, r0, c7, c10, 1\n\t"
        "add   r0, r0, r3\n\t"
        "subs  r12, r12, #1\n\t"
        "bne   2b\n\t"
        "3:\n\t"
        "dsb   sy\n\t"
        "mov   r0, r1\n\t"
        "bx    lr\n\t"
    );
}
#else
GFX_CACHE_NO_NEON
uint32_t gfx_pro_dcache_clean_mva_stock_hook(uint32_t base, uint32_t len) {
    if (__builtin_expect(base == 0u || len == 0u, 0)) {
        return dcache_clean_all_cold();
    }
    return dcache_mva_range_impl(base, len, GFX_CACHE_OP_CLEAN_ONLY);
}
#endif

GFX_CACHE_NO_NEON
uint32_t gfx_pro_dcache_clean_inv_mva_range(uint32_t base, uint32_t len) {
    return dcache_mva_range_impl(base, len, GFX_CACHE_OP_CLEAN_INV);
}

GFX_CACHE_NO_NEON
uint32_t gfx_pro_dcache_inv_mva_range(uint32_t base, uint32_t len) {
    return dcache_mva_range_impl(base, len, GFX_CACHE_OP_INV_ONLY);
}

GFX_CACHE_NO_NEON
uint32_t gfx_pro_dcache_sync_dma_buf(
    uint32_t base,
    uint32_t len,
    uint32_t op_mode,
    GfxProSmpCacheCtrl *smp_ctrl,
    uint32_t self_core_id,
    uint32_t online_mask,
    gfx_pro_send_sgi_fn send_sgi,
    void *sgi_ctx
) {
    if (len == 0u) {
        return 0u;
    }
    /* Primary live-RTOS fast path: SCU-coherent hardware MVA broadcast across
     * all 4 Cortex-A7 cores with ZERO IPI, ZERO spin-wait, and ZERO L2 eviction! */
    if (len <= GFX_CACHE_MVA_THRESHOLD_BYTES || smp_ctrl == NULL) {
        return dcache_mva_range_impl(base, len, op_mode);
    }
    return gfx_pro_smp_dcache_sync_coord(
        smp_ctrl, self_core_id, online_mask, op_mode, send_sgi, sgi_ctx
    );
}

/* =========================================================================
 * 2. 100% Bit-Exact ARMv7 8-Reg LDMIA + ORR Tree + CLZ CPUKIZ Defect Scanner
 *    Drop-in replacement for GFX100S 2.13 stock 0x022aa5a4 + 0x022a9df4 +
 *    0x022aa154 + 0x022a9c34.
 *    ZERO NEON (0xF2/F3/F4), ZERO VFP/D0..D31 — 100% real Topaz XP4 silicon!
 * ========================================================================= */

typedef struct CpukizRowCtx {
    uint16_t      *raw_base;
    uint16_t      *raw_row;
    const uint8_t *mask1_base;
    const uint8_t *mask2_base;
    const uint8_t *mask2_row;
    uint32_t       raw_stride_px;
    uint32_t       mask_stride;
    uint32_t       mask_width_px;
    uint32_t       row_phase_hi;
    uint32_t       bayer_x0;
    uint32_t       mode_flag;
    uint32_t       y;
    int32_t        my;
} CpukizRowCtx;

static inline uint32_t load_le32_unaligned(const uint8_t *p) {
    return ((uint32_t)p[0])
         | ((uint32_t)p[1] << 8u)
         | ((uint32_t)p[2] << 16u)
         | ((uint32_t)p[3] << 24u);
}

static inline uint32_t load_be32_unaligned(const uint8_t *p) {
    return __builtin_bswap32(load_le32_unaligned(p));
}

/* Pure ARMv7 8-register LDMIA {r4-r10, r12} + binary ORR tree + PLD
 * 64-byte (512-pixel) zero-span fast-skipper (ZERO NEON, ZERO VFP!).
 * Caller guarantees `p` is 4-byte aligned and `n_blocks >= 1`.
 * Returns number of leading all-zero 64-byte blocks (0..n_blocks). */
#if defined(__arm__) && !defined(__thumb__)
__attribute__((naked, noinline, target("no-neon,no-d32")))
static uint32_t cpukiz_skip_zero_64b_arm(const uint8_t *p, uint32_t n_blocks) {
    __asm__ volatile(
        "push  {r4-r10, lr}\n\t"
        "mov   lr, r1\n\t"
        "1:\n\t"
        "pld   [r0, #256]\n\t"
        "ldmia r0!, {r4, r5, r6, r7, r8, r9, r10, r12}\n\t"
        "orr   r4, r4, r5\n\t"
        "orr   r6, r6, r7\n\t"
        "orr   r8, r8, r9\n\t"
        "orr   r10, r10, r12\n\t"
        "orr   r4, r4, r6\n\t"
        "orr   r8, r8, r10\n\t"
        "orr   r3, r4, r8\n\t"
        "ldmia r0!, {r4, r5, r6, r7, r8, r9, r10, r12}\n\t"
        "orr   r4, r4, r5\n\t"
        "orr   r6, r6, r7\n\t"
        "orr   r8, r8, r9\n\t"
        "orr   r10, r10, r12\n\t"
        "orr   r4, r4, r6\n\t"
        "orr   r8, r8, r10\n\t"
        "orr   r4, r4, r8\n\t"
        "orrs  r3, r3, r4\n\t"
        "bne   2f\n\t"
        "subs  r1, r1, #1\n\t"
        "bne   1b\n\t"
        "mov   r0, lr\n\t"
        "pop   {r4-r10, pc}\n\t"
        "2:\n\t"
        "sub   r0, lr, r1\n\t"
        "pop   {r4-r10, pc}\n\t"
    );
}
#else
static inline uint32_t cpukiz_skip_zero_64b_arm(const uint8_t *p, uint32_t n_blocks) {
    for (uint32_t b = 0u; b < n_blocks; b++) {
        const uint8_t *q = p + (size_t)b * 64u;
        uint32_t any = 0u;
        for (uint32_t wi = 0u; wi < 16u; wi += 4u) {
            any |= load_le32_unaligned(q + wi * 4u)
                 | load_le32_unaligned(q + (wi + 1u) * 4u)
                 | load_le32_unaligned(q + (wi + 2u) * 4u)
                 | load_le32_unaligned(q + (wi + 3u) * 4u);
        }
        if (any != 0u) {
            return b;
        }
    }
    return n_blocks;
}
#endif

/* Pure ARMv7 integer 16-byte (128-pixel) mask OR scan (ZERO NEON/VFP!). */
GFX_CACHE_INLINE_NO_NEON uint32_t cpukiz_any_nonzero_16b(const uint8_t *p) {
    return load_le32_unaligned(p)
         | load_le32_unaligned(p + 4u)
         | load_le32_unaligned(p + 8u)
         | load_le32_unaligned(p + 12u);
}

/* Exact match to stock 0x022a9df4 / 0x022aa154 bit test on non-negative (x, y) */
static inline uint32_t mask_bit_is_set(
    const uint8_t *mask_base,
    uint32_t mask_stride,
    int32_t x,
    int32_t y
) {
    uint32_t ux = (uint32_t)x;
    uint32_t uy = (uint32_t)y;
    uint8_t byte = mask_base[(size_t)uy * (size_t)mask_stride + (size_t)(ux >> 3u)];
    return (uint32_t)(byte & (0x80u >> (ux & 7u)));
}

/* Exact fast integer divide by count in {1, 2, 3, 4} (sum <= 4 * 65535 = 262140):
 * 100% bit-exact vs Cortex-A7 UDIV without division latency. */
static inline uint16_t fast_div_1_to_4(uint32_t sum, uint32_t count) {
    switch (count) {
        case 1u: return (uint16_t)sum;
        case 2u: return (uint16_t)(sum >> 1u);
        case 3u: return (uint16_t)(((uint64_t)sum * 0xAAAAAAABull) >> 33u);
        default: return (uint16_t)(sum >> 2u); /* count == 4 */
    }
}

/* Exact inlined replacement for 0x022a9df4 (R/B channel, phase == 1 || 2):
 *   Primary 4 neighbors: (0,-2), (-2,0), (+2,0), (0,+2) checking mask1==0 && mask2==0.
 *   Fallback if count==0: (0,-2), (-2,0) checking mask2==0 ONLY. */
static inline void cpukiz_interp_rb(const CpukizRowCtx *rc, int32_t mx, int32_t x) {
    static const int8_t k_dx[4] = {  0, -2,  2,  0 };
    static const int8_t k_dy[4] = { -2,  0,  0,  2 };

    uint16_t      *raw_base      = rc->raw_base;
    uint32_t       raw_stride_px = rc->raw_stride_px;
    const uint8_t *mask1_base    = rc->mask1_base;
    const uint8_t *mask2_base    = rc->mask2_base;
    uint32_t       mask_stride   = rc->mask_stride;
    uint32_t       mask_width_px = rc->mask_width_px;
    int32_t        my            = rc->my;
    int32_t        y             = (int32_t)rc->y;

    uint32_t sum = 0u;
    uint32_t cnt = 0u;

#if defined(__clang__)
    #pragma clang loop unroll(disable)
#endif
    for (uint32_t i = 0u; i < 4u; i++) {
        int32_t nmx = mx + k_dx[i];
        int32_t nmy = my + k_dy[i];
        int32_t nx  = x  + k_dx[i];
        int32_t ny  = y  + k_dy[i];
        if ((nmx | nmy | nx | ny) < 0) {
            continue;
        }
        if ((uint32_t)nx >= raw_stride_px || (uint32_t)nmx >= mask_width_px) {
            continue;
        }
        if (mask_bit_is_set(mask1_base, mask_stride, nmx, nmy) != 0u) {
            continue;
        }
        if (mask_bit_is_set(mask2_base, mask_stride, nx, ny) != 0u) {
            continue;
        }
        sum += raw_base[(size_t)(uint32_t)ny * (size_t)raw_stride_px + (size_t)(uint32_t)nx];
        cnt++;
    }

    if (cnt == 0u) {
        /* Fallback: dir 4 = (0, -2), dir 6 = (-2, 0), mask2==0 only */
        if ((my - 2) >= 0 && (y - 2) >= 0 && (mx | x) >= 0 &&
            (uint32_t)x < mask_width_px && (uint32_t)x < raw_stride_px) {
            if (mask_bit_is_set(mask2_base, mask_stride, x, y - 2) == 0u) {
                sum += raw_base[(size_t)(uint32_t)(y - 2) * (size_t)raw_stride_px + (size_t)(uint32_t)x];
                cnt++;
            }
        }
        if ((mx - 2) >= 0 && (x - 2) >= 0 && (my | y) >= 0 &&
            (uint32_t)(x - 2) < mask_width_px && (uint32_t)(x - 2) < raw_stride_px) {
            if (mask_bit_is_set(mask2_base, mask_stride, x - 2, y) == 0u) {
                sum += raw_base[(size_t)(uint32_t)y * (size_t)raw_stride_px + (size_t)(uint32_t)(x - 2)];
                cnt++;
            }
        }
    }

    if (cnt != 0u) {
        rc->raw_row[(uint32_t)x] = fast_div_1_to_4(sum, cnt);
    }
}

/* Exact inlined replacement for 0x022aa154 (G channel, phase == 0 || 3):
 *   Primary 4 neighbors: (-1,-1), (+1,-1), (-1,+1), (+1,+1) checking mask1==0 && mask2==0.
 *   Fallback 1 if count==0: (-1,-1), (+1,-1) checking mask2==0 ONLY.
 *   Fallback 2 if still count==0: (0,-2), (-2,0) ignoring BOTH masks (only >=0 valid). */
static inline void cpukiz_interp_g(const CpukizRowCtx *rc, int32_t mx, int32_t x) {
    static const int8_t k_dx[4] = { -1,  1, -1,  1 };
    static const int8_t k_dy[4] = { -1, -1,  1,  1 };

    uint16_t      *raw_base      = rc->raw_base;
    uint32_t       raw_stride_px = rc->raw_stride_px;
    const uint8_t *mask1_base    = rc->mask1_base;
    const uint8_t *mask2_base    = rc->mask2_base;
    uint32_t       mask_stride   = rc->mask_stride;
    uint32_t       mask_width_px = rc->mask_width_px;
    int32_t        my            = rc->my;
    int32_t        y             = (int32_t)rc->y;

    uint32_t sum = 0u;
    uint32_t cnt = 0u;

#if defined(__clang__)
    #pragma clang loop unroll(disable)
#endif
    for (uint32_t i = 0u; i < 4u; i++) {
        int32_t nmx = mx + k_dx[i];
        int32_t nmy = my + k_dy[i];
        int32_t nx  = x  + k_dx[i];
        int32_t ny  = y  + k_dy[i];
        if ((nmx | nmy | nx | ny) < 0) {
            continue;
        }
        if ((uint32_t)nx >= raw_stride_px || (uint32_t)nmx >= mask_width_px) {
            continue;
        }
        if (mask_bit_is_set(mask1_base, mask_stride, nmx, nmy) != 0u) {
            continue;
        }
        if (mask_bit_is_set(mask2_base, mask_stride, nx, ny) != 0u) {
            continue;
        }
        sum += raw_base[(size_t)(uint32_t)ny * (size_t)raw_stride_px + (size_t)(uint32_t)nx];
        cnt++;
    }

    if (cnt == 0u) {
        /* Fallback 1: dir 0 = (-1,-1), dir 1 = (+1,-1), mask2==0 only */
        if ((mx - 1) >= 0 && (my - 1) >= 0 && (x - 1) >= 0 && (y - 1) >= 0 &&
            (uint32_t)(x - 1) < mask_width_px && (uint32_t)(x - 1) < raw_stride_px) {
            if (mask_bit_is_set(mask2_base, mask_stride, x - 1, y - 1) == 0u) {
                sum += raw_base[(size_t)(uint32_t)(y - 1) * (size_t)raw_stride_px + (size_t)(uint32_t)(x - 1)];
                cnt++;
            }
        }
        if ((mx + 1) >= 0 && (my - 1) >= 0 && (x + 1) >= 0 && (y - 1) >= 0 &&
            (uint32_t)(x + 1) < mask_width_px && (uint32_t)(x + 1) < raw_stride_px) {
            if (mask_bit_is_set(mask2_base, mask_stride, x + 1, y - 1) == 0u) {
                sum += raw_base[(size_t)(uint32_t)(y - 1) * (size_t)raw_stride_px + (size_t)(uint32_t)(x + 1)];
                cnt++;
            }
        }
    }

    if (cnt == 0u) {
        /* Fallback 2: dir 4 = (0,-2), dir 6 = (-2,0), ignore both masks */
        if ((my - 2) >= 0 && (y - 2) >= 0 && (mx | x) >= 0) {
            sum += raw_base[(size_t)(uint32_t)(y - 2) * (size_t)raw_stride_px + (size_t)(uint32_t)x];
            cnt++;
        }
        if ((mx - 2) >= 0 && (x - 2) >= 0 && (my | y) >= 0) {
            sum += raw_base[(size_t)(uint32_t)y * (size_t)raw_stride_px + (size_t)(uint32_t)(x - 2)];
            cnt++;
        }
    }

    if (cnt != 0u) {
        rc->raw_row[(uint32_t)x] = fast_div_1_to_4(sum, cnt);
    }
}

GFX_D16_SAFE_NOINLINE
static void cpukiz_handle_hit_mode0(const CpukizRowCtx *rc, int32_t mx, uint32_t x) {
    /* Exact match to stock 0x022aa8e4..0x022aa910:
     * Tests mask2_row[x >> 3] against the SAME bit mask (0x80u >> (mx & 7))
     * computed from mx, writing 0 if set, else dispatching R/B vs G interp. */
    uint32_t bit_mask = 0x80u >> ((uint32_t)mx & 7u);
    if ((rc->mask2_row[x >> 3u] & bit_mask) != 0u) {
        rc->raw_row[x] = 0u;
        return;
    }

    uint32_t phase = rc->row_phase_hi | ((rc->bayer_x0 + x) & 1u);
    if (phase == 0u || phase == 3u) {
        cpukiz_interp_g(rc, mx, (int32_t)x);
    } else {
        cpukiz_interp_rb(rc, mx, (int32_t)x);
    }
}

/* Takes strictly 4 register args (r0..r3) -> ZERO stack spills at call sites! */
GFX_D16_SAFE_NOINLINE
static uint32_t cpukiz_drain_be32_word(
    const CpukizRowCtx *rc,
    uint32_t be_w,
    uint32_t x_word_base,
    int32_t mx_word_base
) {
    uint32_t hits = 0u;
    uint32_t mode_flag = rc->mode_flag;
    uint16_t *raw_row = rc->raw_row;
    while (be_w != 0u) {
        uint32_t bit = (uint32_t)__builtin_clz(be_w);
        be_w &= ~(0x80000000u >> bit);
        uint32_t x = x_word_base + bit;
        if (mode_flag != 0u) {
            raw_row[x] = 0xFFFFu;
        } else {
            cpukiz_handle_hit_mode0(rc, mx_word_base + (int32_t)bit, x);
        }
        hits++;
    }
    return hits;
}

/* Out-of-line cold block drainer (called only when NEON fast-skip finds a hit).
 * Uses 4-word (16-byte / 128-px) coarse OR filter to jump straight to active words! */
GFX_D16_SAFE_NOINLINE
static uint32_t cpukiz_drain_words(
    const CpukizRowCtx *rc,
    const uint8_t *mptr,
    uint32_t x,
    int32_t mx,
    uint32_t n_words
) {
    uint32_t hits = 0u;
    for (uint32_t wi = 0u; wi + 4u <= n_words; wi += 4u) {
        const uint8_t *p = mptr + wi * 4u;
        uint32_t w0 = load_le32_unaligned(p);
        uint32_t w1 = load_le32_unaligned(p + 4u);
        uint32_t w2 = load_le32_unaligned(p + 8u);
        uint32_t w3 = load_le32_unaligned(p + 12u);
        if (__builtin_expect((w0 | w1 | w2 | w3) != 0u, 0)) {
            uint32_t base_off = wi * 32u;
            if (w0 != 0u) {
                hits += cpukiz_drain_be32_word(rc, __builtin_bswap32(w0), x + base_off, mx + (int32_t)base_off);
            }
            if (w1 != 0u) {
                hits += cpukiz_drain_be32_word(rc, __builtin_bswap32(w1), x + base_off + 32u, mx + (int32_t)(base_off + 32u));
            }
            if (w2 != 0u) {
                hits += cpukiz_drain_be32_word(rc, __builtin_bswap32(w2), x + base_off + 64u, mx + (int32_t)(base_off + 64u));
            }
            if (w3 != 0u) {
                hits += cpukiz_drain_be32_word(rc, __builtin_bswap32(w3), x + base_off + 96u, mx + (int32_t)(base_off + 96u));
            }
        }
    }
    return hits;
}

GFX_D16_SAFE
uint32_t gfx_pro_cpukiz_scan_neon(const GfxProCpukizParams *p) {
    if (p == NULL || p->raw_base == NULL || p->mask1_base == NULL) {
        return 0u;
    }
    if (p->mode_flag == 0u && p->mask2_base == NULL) {
        return 0u;
    }
    if (p->geom_w == 0u || p->geom_h == 0u || p->raw_stride_bytes < 2u ||
        p->mask_stride_bytes == 0u) {
        return 0u;
    }

    /* Hoist ALL invariant y and x ROI bounds OUTSIDE the pixel loop! */
    uint32_t y_start = p->roi_y0;
    if (y_start >= p->geom_h) {
        return 0u;
    }
    uint32_t y_end = (p->roi_h_m1 > (UINT32_MAX - y_start))
        ? (p->geom_h - 1u)
        : (y_start + p->roi_h_m1);
    if (y_end >= p->geom_h) {
        y_end = p->geom_h - 1u;
    }
    if (y_start > y_end) {
        return 0u;
    }

    uint32_t x_start = p->roi_x0;
    if (x_start >= p->geom_w) {
        return 0u;
    }
    uint32_t x_end = (p->roi_w_m1 > (UINT32_MAX - x_start))
        ? (p->geom_w - 1u)
        : (x_start + p->roi_w_m1);
    if (x_end >= p->geom_w) {
        x_end = p->geom_w - 1u;
    }
    if (x_start > x_end) {
        return 0u;
    }

    CpukizRowCtx rc;
    rc.raw_base      = p->raw_base;
    rc.mask1_base    = p->mask1_base;
    rc.mask2_base    = p->mask2_base;
    rc.raw_stride_px = p->raw_stride_bytes >> 1u;
    rc.mask_stride   = p->mask_stride_bytes;
    rc.mask_width_px = p->mask_stride_bytes << 3u;
    rc.bayer_x0      = p->bayer_x0 & 1u;
    rc.mode_flag     = p->mode_flag;

    int32_t  dx_mask  = p->mask1_x0 - (int32_t)p->roi_x0;
    int32_t  dy_mask  = p->mask1_y0 - (int32_t)p->roi_y0;
    uint32_t bayer_y0 = p->bayer_y0 & 1u;

    uint32_t total_hits = 0u;

    for (uint32_t y = y_start; y <= y_end; y++) {
        int32_t my = (int32_t)y + dy_mask;
        if (my < 0) {
            continue;
        }
        const uint8_t *mask1_row = rc.mask1_base + (size_t)(uint32_t)my * (size_t)rc.mask_stride;
        rc.mask2_row = (rc.mode_flag == 0u)
            ? (rc.mask2_base + (size_t)y * (size_t)rc.mask_stride)
            : NULL;
        rc.raw_row      = rc.raw_base + (size_t)y * (size_t)rc.raw_stride_px;
        rc.row_phase_hi = ((bayer_y0 + y) & 1u) << 1u;
        rc.y            = y;
        rc.my           = my;

        uint32_t x = x_start;

        /* Scalar head: skip out-of-mask mx < 0 safely (no shift UB or OOB read),
         * then drain any leading unaligned bits (mx & 7 != 0) using unsigned shifts. */
        while (x <= x_end) {
            int32_t mx = (int32_t)x + dx_mask;
            if (mx < 0) {
                x++;
                continue;
            }
            if (((uint32_t)mx & 7u) == 0u) {
                break;
            }
            uint32_t byte_idx = (uint32_t)mx >> 3u;
            uint32_t bit_mask = 0x80u >> ((uint32_t)mx & 7u);
            if ((mask1_row[byte_idx] & bit_mask) != 0u) {
                if (rc.mode_flag != 0u) {
                    rc.raw_row[x] = 0xFFFFu;
                } else {
                    cpukiz_handle_hit_mode0(&rc, mx, x);
                }
                total_hits++;
            }
            x++;
        }

        if (x > x_end) {
            continue;
        }

        /* Now mx = x + dx_mask >= 0 and (mx & 7) == 0 (byte-aligned!). */
        int32_t mx = (int32_t)x + dx_mask;
        const uint8_t *mptr = mask1_row + ((uint32_t)mx >> 3u);
        uint32_t rem_px = (x_end - x) + 1u;

        /* Align mptr to 4-byte boundary (0..3 bytes) so 8-reg LDMIA is 100% alignment-safe! */
        while (rem_px >= 8u && (((uintptr_t)mptr) & 3u) != 0u) {
            uint8_t b = *mptr++;
            if (__builtin_expect(b != 0u, 0)) {
                uint32_t be_w = (uint32_t)b << 24u;
                total_hits += cpukiz_drain_be32_word(&rc, be_w, x, mx);
            }
            x      += 8u;
            mx     += 8;
            rem_px -= 8u;
        }

        /* ===============================================================
         * 64-byte (512-pixel) ARMv7 8-Reg LDMIA + ORR Tree + PLD Fast-Skip
         * Skips entire zero-runs in ONE uninterrupted ASM loop (~0.041 insn/px!)
         * =============================================================== */
        while (rem_px >= 512u) {
            uint32_t n_blk = rem_px >> 9u;
            uint32_t skipped = cpukiz_skip_zero_64b_arm(mptr, n_blk);
            if (skipped != 0u) {
                uint32_t skip_px = skipped << 9u;
                mptr   += (size_t)skipped << 6u;
                x      += skip_px;
                mx     += (int32_t)skip_px;
                rem_px -= skip_px;
            }
            if (skipped < n_blk) {
                total_hits += cpukiz_drain_words(&rc, mptr, x, mx, 16u);
                mptr   += 64;
                x      += 512u;
                mx     += 512;
                rem_px -= 512u;
            }
        }

        /* 16-byte (128-pixel) integer OR tail */
        while (rem_px >= 128u) {
            uint32_t any = cpukiz_any_nonzero_16b(mptr);
            if (__builtin_expect(any != 0u, 0)) {
                total_hits += cpukiz_drain_words(&rc, mptr, x, mx, 4u);
            }
            mptr   += 16;
            x      += 128u;
            mx     += 128;
            rem_px -= 128u;
        }

        /* 4-byte (32-pixel) scalar clz tail */
        while (rem_px >= 32u) {
            uint32_t be_w = load_be32_unaligned(mptr);
            if (__builtin_expect(be_w != 0u, 0)) {
                total_hits += cpukiz_drain_be32_word(&rc, be_w, x, mx);
            }
            mptr   += 4;
            x      += 32u;
            mx     += 32;
            rem_px -= 32u;
        }

        /* Remaining < 32 pixels */
        while (rem_px >= 8u) {
            uint8_t b = *mptr++;
            if (__builtin_expect(b != 0u, 0)) {
                uint32_t be_w = (uint32_t)b << 24u;
                total_hits += cpukiz_drain_be32_word(&rc, be_w, x, mx);
            }
            x      += 8u;
            mx     += 8;
            rem_px -= 8u;
        }

        if (rem_px > 0u) {
            uint8_t b = *mptr;
            if (__builtin_expect(b != 0u, 0)) {
                uint32_t valid_mask = ~((1u << (32u - rem_px)) - 1u);
                uint32_t be_w = ((uint32_t)b << 24u) & valid_mask;
                if (be_w != 0u) {
                    total_hits += cpukiz_drain_be32_word(&rc, be_w, x, mx);
                }
            }
        }
    }

    return total_hits;
}

#ifdef __arm__
/* Exact stock GFX100S 2.13 hook wrapper matching 0x022aa5a4 ABI */
typedef const uint32_t *(*stock_geom_lookup_fn)(uint32_t mode_id);
typedef uint32_t (*stock_cfg_u8_fn)(uint32_t key);
typedef uint32_t (*stock_cfg_u16_fn)(uint32_t key);
typedef uint32_t (*stock_cfg_mode_fn)(uint32_t key);

GFX_D16_SAFE __attribute__((noinline))
static void cpukiz_stock_hook_body(
    const void *ctx,
    const void *raw_desc,
    const void *mask1_desc,
    const void *mask2_desc
) {
    const uint8_t  *ctx_b   = (const uint8_t *)ctx;
    const uint32_t *rdesc   = (const uint32_t *)raw_desc;
    const uint32_t *m1desc  = (const uint32_t *)mask1_desc;
    const uint32_t *m2desc  = (const uint32_t *)mask2_desc;
    uint32_t buf_ptr = rdesc[1];
    uint32_t m1_ptr  = m1desc[1];

    uint32_t mode_id = *(const uint32_t *)(const void *)(ctx_b + 0x0E8Cu);
    const uint32_t *geom = ((stock_geom_lookup_fn)0x02295D1Cu)(mode_id);
    if (geom == NULL) {
        return;
    }

    uint32_t geom_div = geom[0x08u / 4u];
    if (geom_div == 0u) {
        return;
    }

    stock_cfg_u8_fn   cfg_u8   = (stock_cfg_u8_fn)0x0129D568u;
    stock_cfg_u16_fn  cfg_u16  = (stock_cfg_u16_fn)0x0129D578u;
    stock_cfg_mode_fn cfg_mode = (stock_cfg_mode_fn)0x0129D2D8u;

    uint32_t bayer_cfg = cfg_u8(0x247Bu);
    uint32_t mask1_x0  = cfg_u16(0x246Bu);
    uint32_t mask1_y0  = cfg_u16(0x246Du);
    uint32_t roi_x0    = cfg_u16(0x2467u);
    uint32_t roi_y0    = cfg_u16(0x2469u);
    uint32_t roi_w_m1  = cfg_u16(0x2477u);
    uint32_t roi_h_m1  = cfg_u16(0x2479u);
    uint32_t mode_flag = cfg_mode(0x247Du);

    uint32_t m2_ptr = (m2desc != NULL) ? m2desc[1] : 0u;
    if (mode_flag == 0u && m2_ptr == 0u) {
        return;
    }

    uint32_t raw_stride_bytes = rdesc[0x1Cu / 4u];
    if (raw_stride_bytes < 2u) {
        return;
    }

    int32_t row_off    = (int32_t)geom[0x38u / 4u] - (int32_t)geom[0x80u / 4u];
    int32_t col_off_px = (int32_t)geom[0x30u / 4u] - (int32_t)geom[0x78u / 4u];
    int32_t col_off_b  = ((int32_t)geom[0x0Cu / 4u] * col_off_px) / (int32_t)geom_div;

    /* Unsigned modular VA math: zero signed-overflow UB for VAs >= 0x80000000 */
    uint32_t base_addr = buf_ptr + rdesc[2] - rdesc[4];
    uint32_t raw_origin_addr = base_addr
        + (uint32_t)row_off * raw_stride_bytes
        + (uint32_t)col_off_b;
    if (raw_origin_addr == 0u) {
        return;
    }

    GfxProCpukizParams params;
    params.raw_base          = (uint16_t *)(uintptr_t)raw_origin_addr;
    params.mask1_base        = (const uint8_t *)(uintptr_t)m1_ptr;
    params.mask2_base        = (const uint8_t *)(uintptr_t)m2_ptr;
    params.raw_stride_bytes  = raw_stride_bytes;
    params.mask_stride_bytes = raw_stride_bytes >> 4u;
    params.geom_w            = (mode_flag == 0u) ? geom[0x70u / 4u] : geom[0x28u / 4u];
    params.geom_h            = (mode_flag == 0u) ? geom[0x74u / 4u] : geom[0x2Cu / 4u];
    params.roi_x0            = roi_x0;
    params.roi_y0            = roi_y0;
    params.roi_w_m1          = roi_w_m1;
    params.roi_h_m1          = roi_h_m1;
    params.mask1_x0          = (int32_t)mask1_x0;
    params.mask1_y0          = (int32_t)mask1_y0;
    params.bayer_x0          = bayer_cfg & 1u;
    params.bayer_y0          = (bayer_cfg >> 1u) & 1u;
    params.mode_flag         = mode_flag;

    (void)gfx_pro_cpukiz_scan_neon(&params);
}

GFX_D16_SAFE
void gfx_pro_cpukiz_stock_hook(
    const void *ctx,
    const void *raw_desc,
    const void *mask1_desc,
    const void *mask2_desc
) {
    /* Zero-push early-out before allocating cpukiz_stock_hook_body's 128 B stack frame. */
    if (ctx == NULL || raw_desc == NULL || mask1_desc == NULL) {
        return;
    }
    if (((const uint32_t *)raw_desc)[1] == 0u || ((const uint32_t *)mask1_desc)[1] == 0u) {
        return;
    }
    cpukiz_stock_hook_body(ctx, raw_desc, mask1_desc, mask2_desc);
}
#endif

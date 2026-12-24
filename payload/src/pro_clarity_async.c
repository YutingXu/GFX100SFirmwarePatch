/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_clarity_async.h"

#include <stddef.h>
#include "pro_time.h"

#if defined(__arm__)
#define PRO_CL_NO_NEON        __attribute__((target("no-neon,no-d32")))
#define PRO_CL_INLINE_NO_NEON static inline __attribute__((always_inline, target("no-neon,no-d32")))
#else
#define PRO_CL_NO_NEON
#define PRO_CL_INLINE_NO_NEON static inline __attribute__((always_inline))
#endif

/* =========================================================================
 * Compile-Time Memory Safety Proofs
 * ========================================================================= */

_Static_assert(PRO_CLARITY_UPPER_BASE >= PRO_CLARITY_PB_FS_LIMIT,
               "Clarity upper SDRAM must stay strictly above Playback/FS cache (0x1_3000_0000)");
_Static_assert(PRO_CLARITY_UPPER_LIMIT <= PRO_CLARITY_STOCK_STILL_BASE,
               "Clarity upper SDRAM must stay strictly below stock still/movie SDRAM (0x1_6B00_0000)");
_Static_assert(PRO_CLARITY_SLOT_BYTES <= (PRO_CLARITY_UPPER_LIMIT - PRO_CLARITY_UPPER_BASE),
               "At least 1 full 464 MiB Clarity slot must fit inside 768 MiB window");
_Static_assert((PRO_CLARITY_FULL_BUF_BYTES * 2u + PRO_CLARITY_MID_BUF_BYTES * 2u
                + PRO_CLARITY_L1_BUF_BYTES * 2u + PRO_CLARITY_COARSE_BUF_BYTES) <= PRO_CLARITY_SLOT_BYTES,
               "Clarity pyramid sub-buffers must fit strictly within PRO_CLARITY_SLOT_BYTES");
_Static_assert(sizeof(ProClarityYcDesc) == 48u,
               "ProClarityYcDesc must match stock 48-byte YC descriptor layout");

/* =========================================================================
 * CP15 Hardware Cache Primitives (Strictly Integer, ZERO VFP/NEON)
 * ========================================================================= */

#if defined(__arm__)

PRO_CL_INLINE_NO_NEON void cl_cp15_dccmvac(uint32_t mva) {
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(mva) : "memory");
}

PRO_CL_INLINE_NO_NEON void cl_cp15_dccimvac(uint32_t mva) {
    __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(mva) : "memory");
}

PRO_CL_INLINE_NO_NEON void cl_cp15_dcimvac(uint32_t mva) {
    __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(mva) : "memory");
}

PRO_CL_INLINE_NO_NEON void cl_cp15_icimvau(uint32_t mva) {
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 1" :: "r"(mva) : "memory");
}

PRO_CL_INLINE_NO_NEON void cl_dsb_sy(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

PRO_CL_INLINE_NO_NEON void cl_isb_sy(void) {
    __asm__ volatile("isb sy" ::: "memory");
}

#else /* Host ASan/UBSan test model */

static ProClarityHostCacheModel *g_host_cache = NULL;

void pro_clarity_host_set_cache_model(ProClarityHostCacheModel *model) {
    __atomic_store_n(&g_host_cache, model, __ATOMIC_RELEASE);
}

PRO_CL_INLINE_NO_NEON ProClarityHostCacheModel *host_cm(void) {
    return __atomic_load_n(&g_host_cache, __ATOMIC_ACQUIRE);
}

PRO_CL_INLINE_NO_NEON void cl_cp15_dccmvac(uint32_t mva) {
    (void)mva;
    ProClarityHostCacheModel *m = host_cm();
    if (m != NULL) {
        __atomic_fetch_add(&m->dccmvac_count, 1u, __ATOMIC_RELAXED);
    }
}

PRO_CL_INLINE_NO_NEON void cl_cp15_dccimvac(uint32_t mva) {
    ProClarityHostCacheModel *m = host_cm();
    if (m != NULL) {
        uint32_t prev = __atomic_fetch_add(&m->dccimvac_count, 1u, __ATOMIC_RELAXED);
        if (prev == 0u) {
            m->first_dccimvac = mva;
        }
        m->last_dccimvac = mva;
    }
}

PRO_CL_INLINE_NO_NEON void cl_cp15_dcimvac(uint32_t mva) {
    ProClarityHostCacheModel *m = host_cm();
    if (m != NULL) {
        uint32_t prev = __atomic_fetch_add(&m->dcimvac_count, 1u, __ATOMIC_RELAXED);
        if (prev == 0u) {
            m->first_dcimvac = mva;
        }
        m->last_dcimvac = mva;
    }
}

PRO_CL_INLINE_NO_NEON void cl_cp15_icimvau(uint32_t mva) {
    (void)mva;
    ProClarityHostCacheModel *m = host_cm();
    if (m != NULL) {
        __atomic_fetch_add(&m->icimvau_count, 1u, __ATOMIC_RELAXED);
    }
}

PRO_CL_INLINE_NO_NEON void cl_dsb_sy(void) {
    ProClarityHostCacheModel *m = host_cm();
    if (m != NULL) {
        __atomic_fetch_add(&m->dsb_count, 1u, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

PRO_CL_INLINE_NO_NEON void cl_isb_sy(void) {
    ProClarityHostCacheModel *m = host_cm();
    if (m != NULL) {
        __atomic_fetch_add(&m->isb_count, 1u, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#endif

/* =========================================================================
 * Tier 1: Verified 7-Site Table (21x 0x012b92f0 -> 0x) & Safe MVA Cache Ops
 * ========================================================================= */

static const ProClarityPatchEntry k_tier1_patches[PRO_CLARITY_TIER1_SITE_COUNT] = {
    { PRO_CLARITY_SITE_RESZ_FLUSH,      PRO_CLARITY_INSN_MOV_R3_1, PRO_CLARITY_INSN_MOV_R3_0, 6u, { 0u, 0u, 0u } },
    { PRO_CLARITY_SITE_MIX_FLUSH,       PRO_CLARITY_INSN_MOV_R1_1, PRO_CLARITY_INSN_MOV_R1_0, 5u, { 0u, 0u, 0u } },
    { PRO_CLARITY_SITE_DSP_ZEROFILL,    PRO_CLARITY_INSN_MOV_R1_1, PRO_CLARITY_INSN_MOV_R1_0, 1u, { 0u, 0u, 0u } },
    { PRO_CLARITY_SITE_DSP_BASEMAP,     PRO_CLARITY_INSN_MOV_R1_1, PRO_CLARITY_INSN_MOV_R1_0, 1u, { 0u, 0u, 0u } },
    { PRO_CLARITY_SITE_DSP_LUMAMAP,     PRO_CLARITY_INSN_MOV_R1_1, PRO_CLARITY_INSN_MOV_R1_0, 1u, { 0u, 0u, 0u } },
    { PRO_CLARITY_SITE_DSP_TOPICALTONE, PRO_CLARITY_INSN_MOV_R1_1, PRO_CLARITY_INSN_MOV_R1_0, 1u, { 0u, 0u, 0u } },
    { PRO_CLARITY_SITE_LPAE_MAP_FLUSH,  PRO_CLARITY_INSN_MOV_R3_1, PRO_CLARITY_INSN_MOV_R3_0, 6u, { 0u, 0u, 0u } },
};

PRO_CL_NO_NEON
const ProClarityPatchEntry *pro_clarity_get_tier1_table(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = PRO_CLARITY_TIER1_SITE_COUNT;
    }
    return k_tier1_patches;
}

/* Cortex-A7 D-cache line size = 64 B (line_mask = 63u). */
#define PRO_CL_LINE_SIZE 64u
#define PRO_CL_LINE_MASK (PRO_CL_LINE_SIZE - 1u)

PRO_CL_NO_NEON
uint32_t pro_clarity_clean_desc_mva(uint32_t base, uint32_t len) {
    if (len == 0u) {
        return 0u;
    }
    uint32_t cur    = base & ~PRO_CL_LINE_MASK;
    uint32_t len_m1 = len - 1u;
    uint32_t end_m1 = (len_m1 > (UINT32_MAX - base)) ? UINT32_MAX : (base + len_m1);
    uint32_t end_al = end_m1 & ~PRO_CL_LINE_MASK;
    uint32_t lines  = ((end_al - cur) >> 6u) + 1u;
    uint32_t rem    = lines;

    cl_dsb_sy();
    while (rem != 0u) {
        cl_cp15_dccmvac(cur);
        cur += PRO_CL_LINE_SIZE;
        rem--;
    }
    cl_dsb_sy();
    return lines;
}

PRO_CL_NO_NEON
uint32_t pro_clarity_inv_range_safe(uint32_t base, uint32_t len) {
    if (len == 0u) {
        return 0u;
    }
    uint32_t cur    = base & ~PRO_CL_LINE_MASK;
    uint32_t len_m1 = len - 1u;
    uint32_t end_m1 = (len_m1 > (UINT32_MAX - base)) ? UINT32_MAX : (base + len_m1);
    uint32_t end_al = end_m1 & ~PRO_CL_LINE_MASK;
    uint32_t lines  = ((end_al - cur) >> 6u) + 1u;
    uint32_t rem    = lines;

    uint32_t head_unaligned = (base & PRO_CL_LINE_MASK) != 0u;
    uint32_t tail_unaligned = (end_m1 & PRO_CL_LINE_MASK) != PRO_CL_LINE_MASK;

    cl_dsb_sy();
    if (rem == 1u) {
        if (head_unaligned || tail_unaligned) {
            cl_cp15_dccimvac(cur);
        } else {
            cl_cp15_dcimvac(cur);
        }
    } else {
        if (head_unaligned) {
            cl_cp15_dccimvac(cur);
            cur += PRO_CL_LINE_SIZE;
            rem--;
        }
        if (tail_unaligned && rem != 0u) {
            rem--;
        }
        while (rem != 0u) {
            cl_cp15_dcimvac(cur);
            cur += PRO_CL_LINE_SIZE;
            rem--;
        }
        if (tail_unaligned) {
            cl_cp15_dccimvac(end_al);
        }
    }
    cl_dsb_sy();
    return lines;
}

PRO_CL_INLINE_NO_NEON uint32_t atomic_load_u32_aligned(const volatile uint8_t *p) {
    return __atomic_load_n((const volatile uint32_t *)(const volatile void *)p, __ATOMIC_ACQUIRE);
}

PRO_CL_INLINE_NO_NEON void atomic_store_u32_aligned(volatile uint8_t *p, uint32_t v) {
    __atomic_store_n((volatile uint32_t *)(volatile void *)p, v, __ATOMIC_RELEASE);
}

PRO_CL_NO_NEON
int32_t pro_clarity_apply_tier1_patches(
    volatile uint8_t *ram_base,
    uint32_t ram_bytes,
    ProClarityPatchBackup *backup
) {
    if (ram_base == NULL || backup == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }

    /* Phase 1: Validate alignment, bounds, and exact original words BEFORE writing anything! */
    for (uint32_t i = 0u; i < PRO_CLARITY_TIER1_SITE_COUNT; i++) {
        uint32_t off = k_tier1_patches[i].addr;
        if (off > ram_bytes || (ram_bytes - off) < 4u) {
            return PRO_CLARITY_ERR_RANGE;
        }
        if ((((uintptr_t)(ram_base + off)) & 3u) != 0u) {
            return PRO_CLARITY_ERR_RANGE;
        }
        uint32_t cur_word = atomic_load_u32_aligned(ram_base + off);
        if (cur_word != k_tier1_patches[i].exp_orig) {
            return PRO_CLARITY_ERR_ORIG_MISMATCH;
        }
    }

    /* Phase 2: Backup, single-copy-atomic 32-bit aligned store, and D/I cache coherency */
    backup->applied_mask = 0u;
    backup->total_nukes_saved = 0u;

    for (uint32_t i = 0u; i < PRO_CLARITY_TIER1_SITE_COUNT; i++) {
        uint32_t off = k_tier1_patches[i].addr;
        backup->saved_words[i] = k_tier1_patches[i].exp_orig;
        atomic_store_u32_aligned(ram_base + off, k_tier1_patches[i].patch_word);

        uint32_t va = (uint32_t)(uintptr_t)(ram_base + off);
        cl_cp15_dccmvac(va & ~PRO_CL_LINE_MASK);
        cl_dsb_sy();
        cl_cp15_icimvau(va & ~PRO_CL_LINE_MASK);
        backup->applied_mask |= (1u << i);
        backup->total_nukes_saved += (uint32_t)k_tier1_patches[i].nukes_saved;
    }
    cl_dsb_sy();
    cl_isb_sy();
    return PRO_CLARITY_OK;
}

PRO_CL_NO_NEON
int32_t pro_clarity_revert_tier1_patches(
    volatile uint8_t *ram_base,
    uint32_t ram_bytes,
    ProClarityPatchBackup *backup
) {
    if (ram_base == NULL || backup == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    for (uint32_t i = 0u; i < PRO_CLARITY_TIER1_SITE_COUNT; i++) {
        if ((backup->applied_mask & (1u << i)) == 0u) {
            continue;
        }
        uint32_t off = k_tier1_patches[i].addr;
        if (off > ram_bytes || (ram_bytes - off) < 4u ||
            (((uintptr_t)(ram_base + off)) & 3u) != 0u) {
            return PRO_CLARITY_ERR_RANGE;
        }
        atomic_store_u32_aligned(ram_base + off, backup->saved_words[i]);
        uint32_t va = (uint32_t)(uintptr_t)(ram_base + off);
        cl_cp15_dccmvac(va & ~PRO_CL_LINE_MASK);
        cl_dsb_sy();
        cl_cp15_icimvau(va & ~PRO_CL_LINE_MASK);
    }
    cl_dsb_sy();
    cl_isb_sy();
    backup->applied_mask = 0u;
    backup->total_nukes_saved = 0u;
    return PRO_CLARITY_OK;
}

PRO_CL_NO_NEON
uint32_t pro_clarity_sync_hw_desc(
    ProClarityAsyncState *st,
    uint32_t desc_va,
    uint32_t desc_bytes
) {
    uint32_t lines = pro_clarity_clean_desc_mva(desc_va, desc_bytes);
    if (st != NULL && lines != 0u) {
        __atomic_fetch_add(&st->stat_mva_cleans, 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&st->stat_mva_lines, lines, __ATOMIC_RELAXED);
    }
    return lines;
}

/* =========================================================================
 * Tier 1B: Post-Clarity 1:1 L-Size recbfResizeToRecordSizeYC Elision
 * ========================================================================= */

PRO_CL_NO_NEON
uint32_t pro_clarity_try_elide_lsize_resize(
    ProClarityAsyncState *st,
    ProClarityYcDesc *yc,
    uint32_t target_w_px,
    uint32_t target_h_px,
    uint32_t op_kind
) {
    if (yc == NULL || target_w_px == 0u || target_h_px == 0u) {
        return PRO_CLARITY_RESIZE_REQUIRED;
    }
    if (st != NULL && __atomic_load_n(&st->tier1_enabled, __ATOMIC_ACQUIRE) == 0u) {
        return PRO_CLARITY_RESIZE_REQUIRED;
    }
    /* Only elide post-Clarity record resize (op 26 -> op_kind == 0). */
    if (op_kind != 0u) {
        return PRO_CLARITY_RESIZE_REQUIRED;
    }
    /* Must have non-NULL physical buffer address & valid even-width YUV422 stride. */
    if ((yc->pa_lo | yc->pa_hi) == 0u) {
        return PRO_CLARITY_RESIZE_REQUIRED;
    }
    if ((yc->width_bytes & 3u) != 0u || (target_w_px & 1u) ||
        yc->width_bytes < 4u || yc->height_lines == 0u) {
        return PRO_CLARITY_RESIZE_REQUIRED;
    }
    uint64_t cur_pa = ((uint64_t)yc->pa_hi << 32u) | (uint64_t)yc->pa_lo;
    if (yc->stride_bytes < yc->width_bytes || (yc->stride_bytes & 3u) ||
        (yc->pa_lo & 3u) || yc->pa_hi > 3u || yc->total_bytes == 0u ||
        cur_pa + yc->total_bytes > (1ULL << 34) ||
        (uint64_t)yc->height_lines * yc->stride_bytes > yc->total_bytes) {
        return PRO_CLARITY_RESIZE_REQUIRED;
    }

    uint32_t src_w_px = yc->width_bytes >> 1u;
    uint32_t src_h_px = yc->height_lines;

    /* Exact 1:1 match -> mark valid YC bit 24 and skip HW RESZ completely! */
    if (src_w_px == target_w_px && src_h_px == target_h_px) {
        yc->flags |= 0x01000000u;
        if (st != NULL) {
            __atomic_fetch_add(&st->stat_resize_elided, 1u, __ATOMIC_RELAXED);
        }
        return PRO_CLARITY_RESIZE_SKIP_EXACT;
    }

    /* Small overscan margin crop (e.g. 11664x8749 -> 11648x8736 = 16x13 px):
     * Must be <= 64 px in both axes (never elides M/S downscales!) and
     * centered horizontal offset must be even for YUV422 Cb/Cr phase! */
    if (src_w_px >= target_w_px && src_h_px >= target_h_px) {
        uint32_t dw = src_w_px - target_w_px;
        uint32_t dh = src_h_px - target_h_px;
        if (dw <= 64u && dh <= 64u) {
            uint32_t crop_x_px = (dw >> 1u) & ~1u; /* Even macro-pixel alignment */
            uint32_t crop_y_px = dh >> 1u;
            uint64_t byte_off  = (uint64_t)crop_y_px * (uint64_t)yc->stride_bytes
                               + (uint64_t)(crop_x_px << 1u);
            uint64_t new_pa    = cur_pa + byte_off;
            uint64_t new_bytes = (uint64_t)target_h_px * (uint64_t)yc->stride_bytes;
            /* The descriptor advertises complete strides, including padding.
             * Include the horizontal crop offset in the remaining capacity. */
            if (byte_off + new_bytes > yc->total_bytes) {
                return PRO_CLARITY_RESIZE_REQUIRED;
            }

            yc->pa_lo        = (uint32_t)(new_pa & 0xFFFFFFFFu);
            yc->pa_hi        = (uint32_t)(new_pa >> 32u);
            yc->total_bytes  = (uint32_t)new_bytes;
            yc->width_bytes  = target_w_px << 1u;
            yc->height_lines = target_h_px;
            yc->flags       |= 0x01000000u;
            if (st != NULL) {
                __atomic_fetch_add(&st->stat_resize_elided, 1u, __ATOMIC_RELAXED);
            }
            return PRO_CLARITY_RESIZE_SKIP_CROP;
        }
    }

    return PRO_CLARITY_RESIZE_REQUIRED;
}

/* =========================================================================
 * Tier 2: Disjoint Upper-SDRAM Clarity Pool & <150 ms Async Early Unlock
 * ========================================================================= */

PRO_CL_INLINE_NO_NEON uint64_t align_up_64(uint64_t v) {
    return (v + 63ULL) & ~63ULL;
}

PRO_CL_NO_NEON
int32_t pro_clarity_build_slot_layout(uint64_t slot_base_pa, ProClaritySlotLayout *out) {
    if (out == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    if ((slot_base_pa & 63ULL) != 0u) {
        return PRO_CLARITY_ERR_RANGE;
    }
    if (slot_base_pa < PRO_CLARITY_UPPER_BASE ||
        slot_base_pa > (PRO_CLARITY_UPPER_LIMIT - (uint64_t)PRO_CLARITY_SLOT_BYTES)) {
        return PRO_CLARITY_ERR_RANGE;
    }

    uint64_t p = slot_base_pa;
    out->slot_base_pa = slot_base_pa;
    out->slot_end_pa  = slot_base_pa + (uint64_t)PRO_CLARITY_SLOT_BYTES;

    out->in_full_pa   = p; p = align_up_64(p + (uint64_t)PRO_CLARITY_FULL_BUF_BYTES);
    out->syn_full_pa  = p; p = align_up_64(p + (uint64_t)PRO_CLARITY_FULL_BUF_BYTES);
    out->mid_a_pa     = p; p = align_up_64(p + (uint64_t)PRO_CLARITY_MID_BUF_BYTES);
    out->mid_b_pa     = p; p = align_up_64(p + (uint64_t)PRO_CLARITY_MID_BUF_BYTES);
    out->l1_a_pa      = p; p = align_up_64(p + (uint64_t)PRO_CLARITY_L1_BUF_BYTES);
    out->l1_b_pa      = p; p = align_up_64(p + (uint64_t)PRO_CLARITY_L1_BUF_BYTES);
    out->coarse_pa    = p; p = align_up_64(p + (uint64_t)PRO_CLARITY_COARSE_BUF_BYTES);

    if (p > out->slot_end_pa) {
        return PRO_CLARITY_ERR_RANGE;
    }
    out->total_used_bytes = (uint32_t)(p - slot_base_pa);
    return PRO_CLARITY_OK;
}

PRO_CL_NO_NEON
int32_t pro_clarity_async_init(
    ProClarityAsyncState *st,
    uint64_t pool_base_pa,
    uint64_t pool_bytes
) {
    if (st == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }

    /* Zero entire state deterministically without emitting __aeabi_memclr */
    volatile uint8_t *raw = (volatile uint8_t *)st;
    for (size_t i = 0u; i < sizeof(*st); i++) {
        raw[i] = 0u;
    }

    /* Strict hardware boundary clamp: NEVER touch Playback/FS (<0x1_3000_0000)
     * and NEVER touch stock still/movie SDRAM (>=0x1_6000_0000)! */
    if (pool_base_pa < PRO_CLARITY_UPPER_BASE || pool_base_pa >= PRO_CLARITY_UPPER_LIMIT) {
        return PRO_CLARITY_ERR_RANGE;
    }
    if ((pool_base_pa & 63ULL) != 0u) {
        return PRO_CLARITY_ERR_RANGE;
    }
    uint64_t max_avail = PRO_CLARITY_UPPER_LIMIT - pool_base_pa;
    uint64_t clamped   = (pool_bytes > max_avail) ? max_avail : pool_bytes;
    if (clamped < (uint64_t)PRO_CLARITY_SLOT_BYTES) {
        return PRO_CLARITY_ERR_RANGE;
    }

    /* Count how many 480 MiB slots fit without 64-bit division (__aeabi_uldivmod = 0!) */
    uint32_t n_slots = 0u;
    uint64_t cursor  = pool_base_pa;
    while (n_slots < PRO_CLARITY_MAX_SLOTS &&
           (cursor + (uint64_t)PRO_CLARITY_SLOT_BYTES) <= (pool_base_pa + clamped)) {
        int32_t rc = pro_clarity_build_slot_layout(cursor, &st->slots[n_slots].layout);
        if (rc != PRO_CLARITY_OK) {
            return rc;
        }
        st->slots[n_slots].owner = PRO_CLARITY_SLOT_IDLE;
        cursor += (uint64_t)PRO_CLARITY_SLOT_BYTES;
        n_slots++;
    }

    st->pool_base_pa  = pool_base_pa;
    st->pool_bytes    = clamped;
    st->slot_count    = n_slots;
    __atomic_store_n(&st->tier1_enabled, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&st->enabled, 1u, __ATOMIC_RELEASE);
    return (int32_t)n_slots;
}

PRO_CL_NO_NEON
int32_t pro_clarity_set_preshot_active(ProClarityAsyncState *st, uint32_t active) {
    if (st == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    if (active != 0u) {
        /* Dekker SEQ_CST handshake: publish preshot_active = 1 FIRST, then scan
         * slots[] (SEQ_CST). Paired with acquire_slot's CAS-then-recheck so
         * Pre-Shot ES and Async Clarity can NEVER both claim 0x1_3000_0000! */
        __atomic_store_n(&st->preshot_active, 1u, __ATOMIC_SEQ_CST);
        for (uint32_t i = 0u; i < st->slot_count; i++) {
            if (__atomic_load_n(&st->slots[i].owner, __ATOMIC_SEQ_CST) != PRO_CLARITY_SLOT_IDLE) {
                __atomic_store_n(&st->preshot_active, 0u, __ATOMIC_SEQ_CST);
                return PRO_CLARITY_ERR_BUSY;
            }
        }
    } else {
        __atomic_store_n(&st->preshot_active, 0u, __ATOMIC_SEQ_CST);
    }
    return PRO_CLARITY_OK;
}

PRO_CL_NO_NEON
uint32_t pro_clarity_free_slots(const ProClarityAsyncState *st) {
    if (st == NULL) {
        return 0u;
    }
    if (__atomic_load_n(&st->enabled, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&st->preshot_active, __ATOMIC_ACQUIRE) != 0u) {
        return 0u;
    }
    uint32_t free_n = 0u;
    for (uint32_t i = 0u; i < st->slot_count; i++) {
        if (__atomic_load_n(&st->slots[i].owner, __ATOMIC_ACQUIRE) == PRO_CLARITY_SLOT_IDLE) {
            free_n++;
        }
    }
    return free_n;
}

/* Pair identity and state in a single ARMv7 LDREXD/STREXD transaction.
 * An old worker finishing late cannot clear a replacement frame's slot. */
_Static_assert(__atomic_always_lock_free(8, 0), "Clarity needs atomic 64-bit slot owners");
PRO_CL_INLINE_NO_NEON uint64_t slot_owner(uint32_t frame_id, uint32_t state) {
    return ((uint64_t)frame_id << 32) | state;
}

PRO_CL_NO_NEON
static int32_t cl_claim_slot(
    ProClarityAsyncState *st,
    uint32_t frame_id,
    int32_t clarity_val,
    ProClaritySlotLayout *out_layout,
    const ProClarityYcDesc *src, const ProClarityWorkerOps *ops
) {
    if (st == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    if (__atomic_load_n(&st->enabled, __ATOMIC_ACQUIRE) == 0u) {
        return PRO_CLARITY_ERR_CONFLICT;
    }
    if (__atomic_load_n(&st->preshot_active, __ATOMIC_SEQ_CST) != 0u) {
        __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
        return PRO_CLARITY_ERR_CONFLICT;
    }
    if (clarity_val < -5 || clarity_val > 5) {
        return PRO_CLARITY_ERR_RANGE;
    }

    for (uint32_t i = 0u; i < st->slot_count; i++) {
        uint64_t expected = PRO_CLARITY_SLOT_IDLE;
        if (__atomic_compare_exchange_n(
                &st->slots[i].owner, &expected, PRO_CLARITY_SLOT_CLAIMING,
                0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            /* Dekker SEQ_CST post-check: if Pre-Shot ES set preshot_active = 1
             * concurrently before we claimed this slot, roll back immediately! */
            if (__atomic_load_n(&st->preshot_active, __ATOMIC_SEQ_CST) != 0u) {
                __atomic_store_n(&st->slots[i].owner, PRO_CLARITY_SLOT_IDLE, __ATOMIC_SEQ_CST);
                __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
                return PRO_CLARITY_ERR_CONFLICT;
            }
            st->slots[i].clarity_val = clarity_val;
            if (out_layout != NULL) {
                const ProClaritySlotLayout *src = &st->slots[i].layout;
                out_layout->slot_base_pa     = src->slot_base_pa;
                out_layout->slot_end_pa      = src->slot_end_pa;
                out_layout->in_full_pa       = src->in_full_pa;
                out_layout->syn_full_pa      = src->syn_full_pa;
                out_layout->mid_a_pa         = src->mid_a_pa;
                out_layout->mid_b_pa         = src->mid_b_pa;
                out_layout->l1_a_pa          = src->l1_a_pa;
                out_layout->l1_b_pa          = src->l1_b_pa;
                out_layout->coarse_pa        = src->coarse_pa;
                out_layout->total_used_bytes = src->total_used_bytes;
            }
            if (src) {
                ProClarityAsyncSlot *slot = &st->slots[i];
                uint64_t pa = ((uint64_t)src->pa_hi << 32) | src->pa_lo;
                uint32_t bytes = src->stride_bytes * src->height_lines;
                /* Never retain the stock descriptor's opaque references. */
                slot->input.pa_lo = (uint32_t)slot->layout.in_full_pa;
                slot->input.pa_hi = (uint32_t)(slot->layout.in_full_pa >> 32);
                slot->input.total_bytes = bytes;
                slot->input.stride_bytes = src->stride_bytes;
                slot->input.width_bytes = src->width_bytes;
                slot->input.height_lines = src->height_lines;
                slot->input.flags = 0x01000000u;
                if (ops->copy(slot->layout.in_full_pa, pa, bytes, ops->ctx) != 0) {
                    __atomic_store_n(&slot->owner, PRO_CLARITY_SLOT_IDLE, __ATOMIC_RELEASE);
                    __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
                    return PRO_CLARITY_ERR_COPY;
                }
            } else {
                st->slots[i].input.flags = 0u;
            }
            __atomic_store_n(&st->slots[i].owner,
                             slot_owner(frame_id, PRO_CLARITY_SLOT_RESERVED), __ATOMIC_RELEASE);
            return (int32_t)i;
        }
    }

    __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
    return PRO_CLARITY_ERR_BUSY;
}

PRO_CL_NO_NEON
int32_t pro_clarity_acquire_slot(ProClarityAsyncState *st, uint32_t frame_id,
                                 int32_t clarity_val, ProClaritySlotLayout *out_layout) {
    return cl_claim_slot(st, frame_id, clarity_val, out_layout, NULL, NULL);
}

PRO_CL_NO_NEON
int32_t pro_clarity_enqueue(ProClarityAsyncState *st, uint32_t frame_id, int32_t clarity_val,
                            const ProClarityYcDesc *src, const ProClarityWorkerOps *ops) {
    if (!st || !src || !ops || !ops->copy || !ops->submit) return PRO_CLARITY_ERR_NULL;
    uint64_t pa = ((uint64_t)src->pa_hi << 32) | src->pa_lo;
    uint64_t bytes = (uint64_t)src->stride_bytes * src->height_lines;
    if (!clarity_val || !pa || src->pa_hi > 3u || (pa & 3u) ||
        !(src->flags & 0x01000000u) || !src->width_bytes || (src->width_bytes & 3u) ||
        !src->height_lines || src->height_lines > PRO_CLARITY_FULL_H ||
        src->width_bytes > PRO_CLARITY_FULL_W * 2u || src->stride_bytes < src->width_bytes ||
        (src->stride_bytes & 3u) || bytes > src->total_bytes || bytes > PRO_CLARITY_FULL_BUF_BYTES ||
        pa + bytes > (1ULL << 34)) return PRO_CLARITY_ERR_RANGE;
    if (pa < st->pool_base_pa + st->pool_bytes && pa + bytes > st->pool_base_pa)
        return PRO_CLARITY_ERR_CONFLICT;
    int32_t idx = cl_claim_slot(st, frame_id, clarity_val, NULL, src, ops);
    if (idx < 0) return idx;
    if (ops->submit(st, (uint32_t)idx, frame_id, ops->ctx) == 0) return idx;

    /* Roll back only an unconsumed reservation. A worker may have started
     * inline, in which case retrying synchronously would process it twice. */
    uint64_t expected = slot_owner(frame_id, PRO_CLARITY_SLOT_RESERVED);
    if (!__atomic_compare_exchange_n(&st->slots[idx].owner, &expected, PRO_CLARITY_SLOT_IDLE,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return idx;
    __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
    return PRO_CLARITY_ERR_QUEUE;
}

PRO_CL_NO_NEON
int32_t pro_clarity_mark_slot_running(ProClarityAsyncState *st, uint32_t slot_idx, uint32_t frame_id) {
    if (st == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    if (slot_idx >= st->slot_count) {
        return PRO_CLARITY_ERR_RANGE;
    }
    uint64_t expected = slot_owner(frame_id, PRO_CLARITY_SLOT_RESERVED);
    if (!__atomic_compare_exchange_n(
            &st->slots[slot_idx].owner, &expected, slot_owner(frame_id, PRO_CLARITY_SLOT_RUNNING),
            0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return PRO_CLARITY_ERR_BUSY;
    }
    __atomic_fetch_add(&st->stat_async_dispatched, 1u, __ATOMIC_RELAXED);
    return PRO_CLARITY_OK;
}

PRO_CL_NO_NEON
int32_t pro_clarity_release_slot(ProClarityAsyncState *st, uint32_t slot_idx, uint32_t frame_id) {
    if (st == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    if (slot_idx >= st->slot_count) {
        return PRO_CLARITY_ERR_RANGE;
    }
    uint64_t expected = __atomic_load_n(&st->slots[slot_idx].owner, __ATOMIC_ACQUIRE);
    if (expected != slot_owner(frame_id, PRO_CLARITY_SLOT_RESERVED) &&
        expected != slot_owner(frame_id, PRO_CLARITY_SLOT_RUNNING)) return PRO_CLARITY_ERR_CONFLICT;
    if (!__atomic_compare_exchange_n(&st->slots[slot_idx].owner, &expected, PRO_CLARITY_SLOT_IDLE,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return PRO_CLARITY_ERR_BUSY;
    if ((uint32_t)expected == PRO_CLARITY_SLOT_RUNNING) {
        __atomic_fetch_add(&st->stat_async_completed, 1u, __ATOMIC_RELAXED);
    }
    return PRO_CLARITY_OK;
}

/* =========================================================================
 * Verified Stock Lockout Gate Hooks (0x022dd164, 0x022c3a40, 0x022dc6a4)
 * ========================================================================= */

PRO_CL_NO_NEON
uint32_t pro_clarity_hook_mem_judge(
    const ProClarityAsyncState *st,
    uint32_t stock_pool83_unused_bytes
) {
    /* If our disjoint upper-SDRAM Clarity pool has an idle slot, report ready (1)
     * so 0x022bc490 / 0x022eba20 never trip BUFFER_FULL : ON during background drain! */
    if (pro_clarity_free_slots(st) != 0u) {
        return 1u;
    }
    /* Safe stock fallback: exact 0x022dd180 comparison (unused > 768 MiB). */
    return (stock_pool83_unused_bytes > PRO_CLARITY_STOCK_MEM_THRESHOLD) ? 1u : 0u;
}

PRO_CL_NO_NEON
uint32_t pro_clarity_hook_early_unlock(
    const ProClarityAsyncState *st,
    int32_t clarity_val,
    uint32_t clarity_bypassed,
    uint32_t frame_id
) {
    /* Clarity == 0 or bypassed -> always allow early unlock (matches stock 0x022c3a40). */
    if (clarity_bypassed != 0u || clarity_val == 0) {
        return 1u;
    }
    /* A free slot alone never implies that a worker owns this capture.
     * Only a dispatched job is eligible for an early completion signal. */
    if (st != NULL &&
        __atomic_load_n(&st->enabled, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&st->preshot_active, __ATOMIC_ACQUIRE) == 0u &&
        st->slot_count > 0u) {
        for (uint32_t i = 0u; i < st->slot_count; i++) {
            uint64_t owner = __atomic_load_n(&st->slots[i].owner, __ATOMIC_ACQUIRE);
            if (owner == slot_owner(frame_id, PRO_CLARITY_SLOT_RUNNING)) {
                return 1u;
            }
        }
    }
    return 0u;
}

PRO_CL_NO_NEON
uint32_t pro_clarity_hook_capture_mode(
    ProClarityAsyncState *st,
    int32_t clarity_val,
    uint32_t clarity_bypassed,
    uint32_t frame_id
) {
    if (clarity_bypassed != 0u || clarity_val == 0) {
        return PRO_CLARITY_CAP_MODE_ASYNC_READY;
    }
    if (pro_clarity_hook_early_unlock(st, clarity_val, clarity_bypassed, frame_id) != 0u) {
        return PRO_CLARITY_CAP_MODE_ASYNC_READY;
    }
    if (st != NULL) {
        __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
    }
    return PRO_CLARITY_CAP_MODE_SYNC_STORING;
}

/* =========================================================================
 * Live Runtime State, C Entrypoints & ARMv7-A VFPv4-D16 Naked Trampolines
 *
 * ZERO .pro_shared_state bytes added (slot-local .bss g_pro_clarity_state).
 * Fail-closed until armed:
 *   - PRO_MENU_ASYNC_CLARITY (8) == 0 -> exact stock behavior across all hooks.
 *   - No live frame ownership binding is known for the two lockout sites.
 * ========================================================================= */

ProClarityAsyncState g_pro_clarity_state;

extern uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id) __attribute__((weak));

/* The displaced loads carry only a signed Clarity value. They cannot
 * establish that the current frame has a matching background job. */
PRO_CL_NO_NEON
int32_t gfx_pro_clarity_early_unlock_eval(int32_t clarity_val) {
    return clarity_val;
}

PRO_CL_NO_NEON
int32_t gfx_pro_clarity_capture_mode_eval(int32_t clarity_val) {
    return clarity_val;
}

/* Shooting while Clarity runs.
 *
 * Stock runs Clarity in the background on 16 workers that take photos in turn. Two photos can be in
 * Clarity together: every stage first takes its engine from a pool of one (13 resizer, 19 mixer,
 * 4 DSP), so they share the engines safely. Two checks hold back the next shot. Single shooting
 * waits until this photo's review image is ready (0x022EBC30), and every mode waits for a whole
 * job's worth of free memory, 49 of 93 blocks of 16 MB (0x022DD164).
 *
 * AHEAD lets the next shot start once this photo's own job is running and no other photo's job is.
 * So at most two jobs overlap. In every shape and size a job holds 30 to 35 blocks up to stage 96,
 * 43 to 48 from stage 97, and 14 for the finished picture. With two, one can always finish. Three
 * would hold everything and wait for each other for ever. */
#define CL_POOL 83u
#define CL_LEFT_LATE  31u           /* own job past stage 96: another job adds 30 or more to 43 */
#define CL_LEFT_EARLY 34u           /* own job up to stage 96: two jobs hold 60 or more */
#define CL_LEFT_DONE  50u           /* own job finished: 14, and another job 30 or more */

#if defined(__arm__)
static uint32_t cl_holds(const uint8_t *frame, uint32_t kind) {
    uint32_t image[12] = {0}, held = 0;
    ((void (*)(const void *, uint32_t, uint32_t, void *))0x02291FC8u)(frame + 44u, CL_POOL, kind, image);
    for (uint32_t i = 0; i < 12u; ++i) held |= image[i];
    return held;
}
#endif

/* Stock has two users of the mixer and no lock between them: a photo's own jobs, all through 0x022B9034, and
 * Live View, 0x0238CD98 up to its end 0x0238D154. Live View uses it for every frame with PERFORMANCE on BOOST
 * and EVF RESOLUTION PRIORITY, and with some ADVANCED FILTERS. If the two meet, a photo's job can run with
 * Live View's settings, or Live View can wait for ever for a job that never started.
 * So AHEAD does not start in these modes. The mode can change while photos are being worked on, so there is a lock
 * too. It acts with the row on AHEAD, and after a change to OFF until the photos that AHEAD let start early are done.
 * Otherwise both users run as in stock. */
#define CL_LV_BLOCK 0x032BD278u     /* Live View as it runs: state +0x1C, filter +0x148, second picture +0x160, mixing +0x18C */
#define CL_UI_BLOCK 0x01C97EB8u     /* settings: mode +0, PERFORMANCE +0x553, EVF priority +0x554 */
/* The owner: who, in bits 0-1, and the number of its turn from bit 2 on. So one look tells whether anything moved. */
#define CL_MIX_PHOTO 1u
#define CL_MIX_LIVE  2u
#define CL_MIX_END   3u             /* Live View closes its job */
#define CL_MIX_RAW   4u             /* seen only: a job that began without the lock still has the mixer */
#define CL_MIX_PHOTO_MS 10000u      /* for one turn. Live View may itself wait for the signal processor, 2.5 s with Clarity */
#define CL_MIX_LIVE_MS  2000u

ProClarityMix g_pro_clarity_mix;

#if defined(__arm__)
PRO_CL_NO_NEON
static uint32_t cl_live_mixes(void) {
    const volatile uint8_t *lv = (const volatile uint8_t *)CL_LV_BLOCK, *ui = (const volatile uint8_t *)CL_UI_BLOCK;
    uint32_t state = lv[0x1C];
    return state == 7u || state == 8u || state == 15u || lv[0x148] || lv[0x160] || lv[0x18C]
        || ui[0] == 32u || (ui[0x553] == 2u && ui[0x554] == 1u);
}

PRO_CL_INLINE_NO_NEON uint32_t cl_mix_pass(uint32_t from, uint32_t to) {
    return __atomic_compare_exchange_n(&g_pro_clarity_mix.owner, &from, to, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

PRO_CL_NO_NEON
static void cl_mix_close(void) {
    (void)((int32_t (*)(void))0x021E45CCu)();       /* end, then close. Both only answer "not open" if it isn't */
    (void)((int32_t (*)(void))0x021E3D64u)();
}

PRO_CL_INLINE_NO_NEON uint32_t cl_mix_open(void) { return *(const volatile uint8_t *)0x02954660u; }    /* 0: closed */

/* Takes the lock if nobody has it and the mixer is closed. Looks at the mixer first, so that a mixer left open doesn't
 * make the owner change again and again. */
PRO_CL_NO_NEON
static uint32_t cl_mix_take(uint32_t who) {
    if (g_pro_clarity_mix.owner || cl_mix_open()) return 0;
    uint32_t mine = __atomic_add_fetch(&g_pro_clarity_mix.turns, 1u, __ATOMIC_SEQ_CST) << 2 | who;
    if (!cl_mix_pass(0, mine)) return 0;
    if (!cl_mix_open()) return 1u;
    (void)cl_mix_pass(mine, 0);                     /* a job without the lock was quicker */
    return 0;
}

PRO_CL_INLINE_NO_NEON uint32_t cl_row_ahead(void) {
    return gfx_pro_native_menus_get_val && gfx_pro_native_menus_get_val(PRO_CLARITY_MENU_ID) == 1u;
}

/* Stock's unfinished photos, newest first, ended by 0xFFFFFFFF. Another task may be moving the entries, so a photo
 * is missing only if two looks miss it. */
#define CL_LIST ((const volatile uint32_t *)0x038E6E18u)
PRO_CL_NO_NEON
static int32_t cl_listed(uint32_t photo) {
    for (uint32_t look = 0; look < 2u; ++look)
        for (uint32_t i = 0; i < 128u && CL_LIST[2u * i] != 0xFFFFFFFFu; ++i)
            if (CL_LIST[2u * i] == photo) return (int32_t)i;
    return -1;
}

/* Is a photo that AHEAD let start early still being worked on? Reads only. The marks are set when a photo joins. */
PRO_CL_NO_NEON
static uint32_t cl_early(void) {
    const ProClarityMix *m = &g_pro_clarity_mix;
    if (!(m->early[0] | m->early[1] | m->early[2] | m->early[3])) return 0;
    for (uint32_t look = 0; look < 2u; ++look)
        for (uint32_t i = 0; i < 128u; ++i) {
            uint32_t photo = CL_LIST[2u * i];
            if (photo > 127u) break;
            if (m->early[photo / 32u] >> photo % 32u & 1u) return 1u;
        }
    return 0;
}

/* Stock adds a photo to its list, before it looks at the list itself. It is an early one if AHEAD said yes for the
 * newest photo there. With the row on OFF, the gates below take that yes back before stock lets a photo start. Only
 * this function writes the marks, for this one photo. */
PRO_CL_NO_NEON
void gfx_pro_clarity_photo_joins(uint32_t photo) {
    ProClarityMix *m = &g_pro_clarity_mix;
    if (photo > 127u || cl_listed(photo) >= 0) return;                          /* stock refuses it too */
    uint32_t bit = 1u << photo % 32u, early = m->after && m->after == CL_LIST[0] + 1u;
    if (early) {
        __atomic_or_fetch(&m->early[photo / 32u], bit, __ATOMIC_SEQ_CST);
        ++m->early_photos;
        m->early_last = photo + 1u;
    } else __atomic_and_fetch(&m->early[photo / 32u], ~bit, __ATOMIC_SEQ_CST);
}

/* The row is on AHEAD, or a photo that AHEAD let start early is still being worked on. */
PRO_CL_INLINE_NO_NEON uint32_t cl_ahead_works(void) { return cl_row_ahead() || cl_early(); }

/* Asked once per job, at its start; its end follows the same answer. A job without the lock leaves no mark, so the
 * first one with it gives such a job time to open the mixer, where cl_mix_open() sees it. After a change to OFF one
 * more job takes the lock, for the same reason. Not covered: a job without the lock that is held up for more than
 * 10 ms between this answer and opening the mixer, just as the row changes. Then the two can meet as in stock. */
PRO_CL_NO_NEON
static uint32_t cl_mix_locked(void) {
    ProClarityMix *m = &g_pro_clarity_mix;
    if (cl_ahead_works()) {
        if (!m->on) { m->on = 1u; pro_pause(); }
        return 1u;
    }
    if (m->on) { m->on = 0; return 1u; }
    if (m->owner) return 1u;
    if (cl_mix_open()) ++m->stock_met;
    return 0;
}

/* 0: run as in stock. 1: the mixer is ours. 2: leave this job out. A photo waits as long as turns end. If the same turn
 * lasts 10 s, it gives up. Later jobs look twice at that turn, no more, and AHEAD lets no photo start early until the camera
 * is restarted. Then:
 * - The mixer is closed: only the lock was never given back. Stock's job runs.
 * - The mixer is open, the row is on OFF and no early photo is in work: stock's job runs, and fails as in stock.
 * - Else the job is left out with stock's answer for a failed job, 0, which its caller ignores, and pro_message.c says so.
 *   Stock's job would change nothing either, but raise system error 0x901D. That can bring up a page that holds back most
 *   keys (setting 0x265) and write a log to the card (setting 0x266). Its error exit closes the mixer, also under a photo
 *   that has it, and never returns if the mixer's clock can't be switched off (0x021E3DE8).
 * An owner without a turn number (CL_MIX_RAW) stays given up on. */
PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_mix_photo_take(void) {
    ProClarityMix *m = &g_pro_clarity_mix;
    if (!cl_mix_locked()) return 0;
    ProLimit limit = pro_limit(CL_MIX_PHOTO_MS);
    uint32_t seen = 0;
    /* Photo jobs follow each other within 1 ms. Without this Live View would miss every gap between them. */
    for (uint32_t n = 3; n && m->live_waiting; --n) pro_pause();
    while (!cl_mix_take(CL_MIX_PHOTO)) {
        uint32_t owner = m->owner;
        if (!owner) owner = CL_MIX_RAW;
        if (!seen) ++m->photo_waits;
        if (owner != seen) {
            seen = owner;
            limit = pro_limit(CL_MIX_PHOTO_MS);
        } else if (owner == m->gave_up_on || pro_limit_over(&limit)) {
            m->gave_up_on = owner;
            ++m->photo_gave_up;
            if (!cl_mix_open() || !cl_ahead_works()) return 0;
            __atomic_add_fetch(&m->jobs_failed, 1u, __ATOMIC_SEQ_CST);
            return 2u;
        }
        pro_pause();
    }
    m->live_gave_up = 0;
    return 1u;
}

/* Only the photo that has the lock gets here, with stock's answer: 0 if its job failed. */
PRO_CL_NO_NEON
void gfx_pro_clarity_mix_photo_give(uint32_t done) {
    if (!done) __atomic_add_fetch(&g_pro_clarity_mix.jobs_failed, 1u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_pro_clarity_mix.owner, 0u, __ATOMIC_SEQ_CST);
}

/* 0: run as in stock. 1: the mixer is ours. 2: leave this frame unmixed. Live View doesn't wait again for a photo's
 * job it has already given up on. */
PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_mix_live_take(void) {
    ProClarityMix *m = &g_pro_clarity_mix;
    ++m->live_jobs;
    if (!cl_mix_locked()) return m->live_mode = 0;
    ProLimit limit = pro_limit(CL_MIX_LIVE_MS);
    uint32_t mode = 1u;
    while (!cl_mix_take(CL_MIX_LIVE)) {
        if (!m->live_waiting) { m->live_waiting = 1u; ++m->live_waits; }
        if ((m->owner & 3u) == CL_MIX_LIVE || m->live_gave_up || pro_limit_over(&limit)) {
            m->live_gave_up = 1u;
            ++m->live_skipped;
            mode = 2u;
            break;
        }
        pro_pause();
    }
    m->live_waiting = 0;
    uint32_t took = pro_steps() - limit.start;
    if (took > m->live_longest) m->live_longest = took;
    return m->live_mode = mode;
}

/* 1: end and close as in stock. 0: done here. Nothing to do for a job that was left out: stock would end the photo's. */
PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_mix_live_end(void) {
    ProClarityMix *m = &g_pro_clarity_mix;
    uint32_t mode = m->live_mode, owner = m->owner;
    m->live_mode = 0;
    if (!mode) return 1u;
    if (mode == 1u && (owner & 3u) == CL_MIX_LIVE && cl_mix_pass(owner, owner | CL_MIX_END)) {
        cl_mix_close();
        (void)cl_mix_pass(owner | CL_MIX_END, 0);
    }
    return 0;
}
#endif

/* Shots AHEAD let start early, and how many of them were counted when no job was open any more.
 * While the two are equal, playback follows stock exactly. Counting, not a flag: a shot let through
 * while the way out looks for open jobs must not be forgotten. */
static uint32_t g_cl_ahead, g_cl_over;

PRO_CL_NO_NEON
static uint32_t cl_shoot_ahead(const uint8_t *frame, uint32_t number) {
#if defined(__arm__)
    if (!cl_row_ahead() || !frame || g_pro_clarity_mix.photo_gave_up) return 0;
    /* Image 20 is the result, 10 the working copy, 21 the second one from stage 97. */
    if (!cl_holds(frame, 20u)) return 0;
    if (cl_live_mixes()) {                      /* stock decides. Counted once per photo, for tests over USB */
        uint32_t photo = *(const uint16_t *)(const void *)(frame + 44u);
        if (g_pro_clarity_mix.refused_photo != photo) { g_pro_clarity_mix.refused_photo = photo; ++g_pro_clarity_mix.refused; }
        return 0;
    }
    uint32_t need = cl_holds(frame, 21u) ? CL_LEFT_LATE : cl_holds(frame, 10u) ? CL_LEFT_EARLY : CL_LEFT_DONE;
    if (((uint32_t (*)(uint32_t, uint32_t, uint32_t))PRO_CLARITY_FN_POOL_UNUSED_BYTES)(CL_POOL, 4u, 0u) < need) return 0;
    g_pro_clarity_mix.after = number + 1u;
    __atomic_add_fetch(&g_cl_ahead, 1u, __ATOMIC_SEQ_CST);
    return 1u;
#else
    (void)frame; (void)number;
    return 0;
#endif
}

PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_hook_mem_judge(uint32_t stock, uint32_t photo) {
#if defined(__arm__)
    if (!cl_row_ahead()) g_pro_clarity_mix.after = 0;
    if (stock || photo > 127u) return stock;
    /* Stock sets event 25 only for a single shot with Clarity. In every other mode stock decides. */
    if (!((uint32_t (*)(uint32_t, uint32_t))0x02312330u)(0x038F15C8u + photo * 0x1478u, 25u)) return 0;
    return cl_shoot_ahead(((const uint8_t *(*)(uint32_t))0x022DF174u)(photo), photo);
#else
    (void)photo;
    return stock;
#endif
}

/* Replaces the one call that asks whether this photo's review image is ready. */
PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_next_shot(const uint32_t *done, uint32_t action, const uint8_t *frame, uint32_t photo) {
#if defined(__arm__)
    uint32_t stock = ((uint32_t (*)(const uint32_t *, uint32_t))0x02312330u)(done, action);
    if (!cl_row_ahead()) g_pro_clarity_mix.after = 0;
    return stock ? stock : cl_shoot_ahead(frame, photo);
#else
    (void)done; (void)action; (void)frame; (void)photo;
    return 0;
#endif
}

/* Playback must not open while a Clarity job runs: RAW conversion there clears the memory the job uses.
 * Stock takes "next shot allowed" as proof that Clarity is over. AHEAD breaks that, so it is checked here. */
#if defined(__arm__)
static uint32_t cl_ahead(void) { return __atomic_load_n(&g_cl_ahead, __ATOMIC_SEQ_CST); }

static uint32_t cl_job_open(uint32_t photo) {
    uint32_t (*bit)(uint32_t, uint32_t) = (uint32_t (*)(uint32_t, uint32_t))0x02312330u;
    uint32_t at = 0x038E6D20u + photo * 0x1478u;
    return photo < 128u && bit(at + 0xA8A8u, 31u) && !bit(at + 0xA8D4u, 104u);  /* asked for, no reply yet */
}
#endif

/* Recorder step 160, "playback allowed": wait for this photo's own job. */
PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_hold_playback(uint32_t photo) {
#if defined(__arm__)
    return cl_ahead() != __atomic_load_n(&g_cl_over, __ATOMIC_SEQ_CST) && cl_job_open(photo);
#else
    (void)photo;
    return 0;
#endif
}

/* Replaces the call at 0x02227360. 147 there leaves shooting without waiting for the recorder to
 * close. With a job open it gets 1, stock's own "not now", and the screen asks again.
 * Not covered: a shot let through after the list was read and before the stock call below ends. That
 * needs two tasks here. The code read so far runs in one, but that is not proven. */
PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_leave_shooting(uint32_t row) {
#if defined(__arm__)
    uint32_t ahead = cl_ahead();                /* before the list is read */
    if (ahead != g_cl_over) {
        const uint32_t *list = (const uint32_t *)0x038E6E18u;               /* unfinished photos */
        for (uint32_t i = 0; i < 128u && list[2u * i] != 0xFFFFFFFFu; ++i)
            if (cl_job_open(list[2u * i])) return 1u;
        __atomic_store_n(&g_cl_over, ahead, __ATOMIC_SEQ_CST);
    }
    return ((uint32_t (*)(uint32_t))0x0228BBFCu)(row);
#else
    (void)row;
    return 0;
#endif
}

#if defined(__arm__)

/* 0x022ECF94 (exp_orig = 0xE92D4830). 0 leaves the step waiting, as the stock gates do. */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_play_ready(void) {
    __asm__ volatile(
        "push {r0, lr}\n\t"
        "bl   gfx_pro_clarity_hold_playback\n\t"
        "cmp  r0, #0\n\t"
        "pop  {r0, lr}\n\t"
        "movne r0, #0\n\t"
        "bxne lr\n\t"
        ".word 0xE92D4830\n\t"
        "ldr  pc, [pc, #-4]\n\t"
        ".word 0x022ECF98\n\t"
    );
}

/* AAPCS function-entry trampoline for 0x022DD164 (exp_orig = 0xE92D4830). Runs stock, then the
 * hook gets r0 = stock answer, r1 = photo number. */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_mem_judge(void) {
    __asm__ volatile(
        "push {r0, lr}\n\t"
        "adr  lr, 1f\n\t"
        ".word 0xE92D4830\n\t"
        "ldr  pc, [pc, #-4]\n\t"
        ".word 0x022DD168\n\t"
        "1:\n\t"
        "pop  {r1, lr}\n\t"
        "b    gfx_pro_clarity_hook_mem_judge\n\t"
    );
}

/* 0x022EBC30, a call: r0 = done flags, r1 = 199, r4 = photo number, r5 = photo record. */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_next_shot(void) {
    __asm__ volatile(
        "mov r2, r5\n\t"
        "mov r3, r4\n\t"
        "b gfx_pro_clarity_next_shot\n\t"
    );
}

/* 0x022B9034 (exp_orig = 0xE92D49F0), a photo's mixer job from open to close. It has a stack argument, so nothing
 * may stay on the stack: the return address waits in the lock, where only its owner writes. */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_mix_photo(void) {
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n\t"
        "bl   gfx_pro_clarity_mix_photo_take\n\t"
        "cmp  r0, #1\n\t"
        "pop  {r0-r3, r12, lr}\n\t"
        "blo  4f\n\t"
        "bhi  5f\n\t"
        "ldr  r12, 3f\n\t"
        "str  lr, [r12, #4]\n\t"
        "adr  lr, 1f\n\t"
        "4:\n\t"
        ".word 0xE92D49F0\n\t"
        "ldr  pc, 2f\n\t"
        "1:\n\t"
        "ldr  r12, 3f\n\t"
        "ldr  lr, [r12, #4]\n\t"
        "push {r0, lr}\n\t"
        "bl   gfx_pro_clarity_mix_photo_give\n\t"
        "pop  {r0, pc}\n\t"
        "5:\n\t"                  /* left out, with stock's answer for a failed job */
        "mov  r0, #0\n\t"
        "bx   lr\n\t"
        ".align 2\n\t"
        "2: .word 0x022B9038\n\t"
        "3: .word g_pro_clarity_mix\n\t"
    );
}

/* 0x0238CD98 (exp_orig = 0xE92D48F0), Live View's mixer job. If a photo keeps the lock, the job is left out: its "done" goes
 * out at once, and this frame stays unmixed. "Done" only sends Live View's task a message, through 0x012B6C9C, which
 * works from a task as well as from an interrupt. Stock's answer is always 1. */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_mix_live(void) {
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n\t"
        "bl   gfx_pro_clarity_mix_live_take\n\t"
        "cmp  r0, #2\n\t"
        "pop  {r0-r3, r12, lr}\n\t"
        "beq  1f\n\t"
        ".word 0xE92D48F0\n\t"
        "ldr  pc, 2f\n\t"
        "1:\n\t"
        "ldr  r12, [sp]\n\t"
        "push {r4, lr}\n\t"
        "cmp  r12, #0\n\t"
        "blxne r12\n\t"
        "mov  r0, #1\n\t"
        "pop  {r4, pc}\n\t"
        ".align 2\n\t"
        "2: .word 0x0238CD9C\n\t"
    );
}

/* 0x022E0034 (exp_orig = 0xE92D4800), stock adds photo r0 to its list of unfinished photos. */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_photo_joins(void) {
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n\t"
        "bl   gfx_pro_clarity_photo_joins\n\t"
        "pop  {r0-r3, r12, lr}\n\t"
        ".word 0xE92D4800\n\t"
        "ldr  pc, [pc, #-4]\n\t"
        ".word 0x022E0038\n\t"
    );
}

/* 0x0238D154 (exp_orig = 0xE92D4800), end and close of Live View's job. No arguments. */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_mix_live_end(void) {
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n\t"
        "bl   gfx_pro_clarity_mix_live_end\n\t"
        "cmp  r0, #0\n\t"
        "pop  {r0-r3, r12, lr}\n\t"
        "bxeq lr\n\t"
        ".word 0xE92D4800\n\t"
        "ldr  pc, [pc, #-4]\n\t"
        ".word 0x0238D158\n\t"
    );
}

/* Mid-function zclob inline trampoline for 0x022C3A40 (exp_orig = 0xE1D536DA).
 * Preserves r0..r2, r4..r11, r12, lr, sp (6 words = 24 B, 8-byte aligned).
 * Updates only r3 before resuming 0x022C3A44 (cmp r3, #0; bne 0x022C3A6C). */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_early_unlock(void) {
    __asm__ volatile(
        "push  {r0-r2, r4, r12, lr}\n\t"
        "ldrsb r0, [r5, #0x6a]\n\t"
        "bl    gfx_pro_clarity_early_unlock_eval\n\t"
        "mov   r3, r0\n\t"
        "pop   {r0-r2, r4, r12, lr}\n\t"
        "ldr   pc, 1f\n\t"
        ".align 2\n\t"
        "1: .word 0x022C3A44\n\t"
    );
}

/* Mid-function zclob inline trampoline for 0x022DC6A4 (exp_orig = 0xE1D536DA).
 * Preserves r0..r2, r4..r11, r12, lr, sp (6 words = 24 B, 8-byte aligned).
 * Updates only r3 before resuming 0x022DC6A8 (cmp r3, #0; bne 0x022DC730). */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_capture_mode(void) {
    __asm__ volatile(
        "push  {r0-r2, r4, r12, lr}\n\t"
        "ldrsb r0, [r5, #0x6a]\n\t"
        "bl    gfx_pro_clarity_capture_mode_eval\n\t"
        "mov   r3, r0\n\t"
        "pop   {r0-r2, r4, r12, lr}\n\t"
        "ldr   pc, 1f\n\t"
        ".align 2\n\t"
        "1: .word 0x022DC6A8\n\t"
    );
}

#endif /* defined(__arm__) */

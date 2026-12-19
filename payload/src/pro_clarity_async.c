#include "pro_clarity_async.h"

#include <stddef.h>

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
    if ((yc->width_bytes & 1u) != 0u || yc->width_bytes < 2u || yc->height_lines == 0u) {
        return PRO_CLARITY_RESIZE_REQUIRED;
    }
    if (yc->stride_bytes < yc->width_bytes) {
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
            uint64_t cur_pa    = ((uint64_t)yc->pa_hi << 32u) | (uint64_t)yc->pa_lo;
            uint64_t new_pa    = cur_pa + byte_off;
            uint64_t new_bytes = (uint64_t)target_h_px * (uint64_t)yc->stride_bytes;
            if (new_pa < cur_pa || new_bytes > (uint64_t)UINT32_MAX) {
                return PRO_CLARITY_RESIZE_REQUIRED;
            }
            if (yc->total_bytes != 0u &&
                ((uint64_t)crop_y_px * (uint64_t)yc->stride_bytes + new_bytes) > (uint64_t)yc->total_bytes) {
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
        st->slots[n_slots].state = PRO_CLARITY_SLOT_IDLE;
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
            if (__atomic_load_n(&st->slots[i].state, __ATOMIC_SEQ_CST) != PRO_CLARITY_SLOT_IDLE) {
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
        if (__atomic_load_n(&st->slots[i].state, __ATOMIC_ACQUIRE) == PRO_CLARITY_SLOT_IDLE) {
            free_n++;
        }
    }
    return free_n;
}

PRO_CL_NO_NEON
int32_t pro_clarity_acquire_slot(
    ProClarityAsyncState *st,
    uint32_t frame_id,
    int32_t clarity_val,
    ProClaritySlotLayout *out_layout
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
        uint32_t expected = PRO_CLARITY_SLOT_IDLE;
        if (__atomic_compare_exchange_n(
                &st->slots[i].state, &expected, PRO_CLARITY_SLOT_RESERVED,
                0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            /* Dekker SEQ_CST post-check: if Pre-Shot ES set preshot_active = 1
             * concurrently before we published RESERVED, roll back immediately! */
            if (__atomic_load_n(&st->preshot_active, __ATOMIC_SEQ_CST) != 0u) {
                __atomic_store_n(&st->slots[i].state, PRO_CLARITY_SLOT_IDLE, __ATOMIC_SEQ_CST);
                __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
                return PRO_CLARITY_ERR_CONFLICT;
            }
            st->slots[i].frame_id    = frame_id;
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
            __atomic_fetch_add(&st->stat_async_dispatched, 1u, __ATOMIC_RELAXED);
            return (int32_t)i;
        }
    }

    __atomic_fetch_add(&st->stat_sync_fallbacks, 1u, __ATOMIC_RELAXED);
    return PRO_CLARITY_ERR_BUSY;
}

PRO_CL_NO_NEON
int32_t pro_clarity_mark_slot_running(ProClarityAsyncState *st, uint32_t slot_idx) {
    if (st == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    if (slot_idx >= st->slot_count) {
        return PRO_CLARITY_ERR_RANGE;
    }
    uint32_t expected = PRO_CLARITY_SLOT_RESERVED;
    if (!__atomic_compare_exchange_n(
            &st->slots[slot_idx].state, &expected, PRO_CLARITY_SLOT_RUNNING,
            0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return PRO_CLARITY_ERR_BUSY;
    }
    return PRO_CLARITY_OK;
}

PRO_CL_NO_NEON
int32_t pro_clarity_release_slot(ProClarityAsyncState *st, uint32_t slot_idx) {
    if (st == NULL) {
        return PRO_CLARITY_ERR_NULL;
    }
    if (slot_idx >= st->slot_count) {
        return PRO_CLARITY_ERR_RANGE;
    }
    uint32_t prev = __atomic_exchange_n(&st->slots[slot_idx].state,
                                        PRO_CLARITY_SLOT_IDLE,
                                        __ATOMIC_ACQ_REL);
    if (prev == PRO_CLARITY_SLOT_RUNNING || prev == PRO_CLARITY_SLOT_DONE) {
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
    uint32_t clarity_bypassed
) {
    /* Clarity == 0 or bypassed -> always allow early unlock (matches stock 0x022c3a40). */
    if (clarity_bypassed != 0u || clarity_val == 0) {
        return 1u;
    }
    /* Clarity != 0 -> allow <150 ms UI/S2 unlock whenever async pool is active & ready
     * (either a free slot is available OR a slot is already reserved for this capture). */
    if (st != NULL &&
        __atomic_load_n(&st->enabled, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&st->preshot_active, __ATOMIC_ACQUIRE) == 0u &&
        st->slot_count > 0u) {
        for (uint32_t i = 0u; i < st->slot_count; i++) {
            uint32_t s = __atomic_load_n(&st->slots[i].state, __ATOMIC_ACQUIRE);
            if (s == PRO_CLARITY_SLOT_IDLE || s == PRO_CLARITY_SLOT_RESERVED) {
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
    uint32_t clarity_bypassed
) {
    if (clarity_bypassed != 0u || clarity_val == 0) {
        return PRO_CLARITY_CAP_MODE_ASYNC_READY;
    }
    if (pro_clarity_hook_early_unlock(st, clarity_val, clarity_bypassed) != 0u) {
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
 *   - Tier 2 upper-SDRAM hooks stay exact stock until pro_clarity_async_init()
 *     explicitly arms g_pro_clarity_state.enabled = 1.
 * ========================================================================= */

ProClarityAsyncState g_pro_clarity_state;

extern uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id) __attribute__((weak));

PRO_CL_INLINE_NO_NEON uint32_t cl_menu_enabled(void) {
    if (gfx_pro_native_menus_get_val == NULL) {
        return 0u;
    }
    return (gfx_pro_native_menus_get_val(PRO_CLARITY_MENU_ID) != 0u) ? 1u : 0u;
}

#if defined(__arm__)
PRO_CL_INLINE_NO_NEON uint32_t cl_is_valid_sdram_ptr(uintptr_t p) {
    return (p >= 0x00040000u && p < 0x80000000u && (p & 3u) == 0u) ? 1u : 0u;
}
#endif

PRO_CL_NO_NEON
int32_t gfx_pro_clarity_early_unlock_eval(int32_t clarity_val) {
    if (clarity_val == 0) {
        return 0;
    }
    if (cl_menu_enabled() == 0u) {
        return clarity_val;
    }
    if (pro_clarity_hook_early_unlock(&g_pro_clarity_state, clarity_val, 0u) != 0u) {
        return 0; /* Fall through 0x022C3A44 (cmp r3, #0) to early unlock @ 0x022C3A4C */
    }
    return clarity_val; /* Preserve stock signed value -> branch 0x022C3A6C (block) */
}

PRO_CL_NO_NEON
int32_t gfx_pro_clarity_capture_mode_eval(int32_t clarity_val) {
    if (clarity_val == 0) {
        return 0;
    }
    if (cl_menu_enabled() == 0u) {
        return clarity_val;
    }
    if (pro_clarity_hook_capture_mode(&g_pro_clarity_state, clarity_val, 0u) ==
        PRO_CLARITY_CAP_MODE_ASYNC_READY) {
        return 0; /* Fall through 0x022DC6A8 -> mov r1, #1 (async ready) */
    }
    return clarity_val; /* Preserve stock signed value -> branch 0x022DC730 (mov r1, #2 sync) */
}

PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_hook_mem_judge(void) {
#if defined(__arm__)
    typedef uint32_t (*pool_unused_fn_t)(uint32_t pool_id, uint32_t mode, uint32_t flag);
    uint32_t unused = ((pool_unused_fn_t)PRO_CLARITY_FN_POOL_UNUSED_BYTES)(83u, 4u, 0u) << 24u;
    if (cl_menu_enabled() == 0u) {
        return (unused > PRO_CLARITY_STOCK_MEM_THRESHOLD) ? 1u : 0u;
    }
    return pro_clarity_hook_mem_judge(&g_pro_clarity_state, unused);
#else
    return pro_clarity_hook_mem_judge(&g_pro_clarity_state, 0u);
#endif
}

PRO_CL_NO_NEON
uint32_t gfx_pro_clarity_hook_resize_needed(void *ctx, ProClarityYcDesc *yc, uint32_t op_kind) {
#if defined(__arm__)
    typedef uint32_t (*resize_core_fn_t)(void *c, ProClarityYcDesc *y, uint32_t mode, uint32_t op);
    typedef uint32_t (*rec_dim_fn_t)(uint32_t aspect, uint32_t size_idx);

    uint32_t stock_skip = ((resize_core_fn_t)PRO_CLARITY_FN_RESIZE_NEEDED_CORE)(
        ctx, yc, 0u, op_kind);
    if (stock_skip == 1u) {
        return 0u; /* Exact stock skip (matches 0x022F3DCC..D4) */
    }
    if (op_kind != 0u || cl_menu_enabled() == 0u || ctx == NULL || yc == NULL) {
        return 1u;
    }
    if ((yc->flags & 0x01000000u) == 0u) {
        return 1u; /* Invalid YC descriptor -> never elide */
    }
    uintptr_t ctx_p = (uintptr_t)ctx;
    if (cl_is_valid_sdram_ptr(ctx_p) == 0u) {
        return 1u;
    }
    uintptr_t root_p = (uintptr_t)(*(const volatile uint32_t *)ctx_p);
    if (cl_is_valid_sdram_ptr(root_p) == 0u || root_p >= 0x7FFFE000u) {
        return 1u;
    }
    /* Match 0x022F3CA8..CB8: never elide special mode-25 / flag-0x400 resize path. */
    if ((*(const volatile uint8_t *)(root_p + 0x08CCu)) == 25u ||
        ((*(const volatile uint32_t *)(root_p + 0x0E64u)) & 0x400u) != 0u) {
        return 1u;
    }
    uint32_t aspect   = (uint32_t)(*(const volatile uint8_t *)(root_p + 0x0D46u));
    uint32_t size_idx = (uint32_t)(*(const volatile uint8_t *)(root_p + 0x08DAu));
    uint32_t target_w = ((rec_dim_fn_t)PRO_CLARITY_FN_RECORD_W_PX)(aspect, size_idx);
    uint32_t target_h = ((rec_dim_fn_t)PRO_CLARITY_FN_RECORD_H_PX)(aspect, size_idx);
    uint32_t res = pro_clarity_try_elide_lsize_resize(NULL, yc, target_w, target_h, op_kind);
    if (res == PRO_CLARITY_RESIZE_SKIP_EXACT || res == PRO_CLARITY_RESIZE_SKIP_CROP) {
        __atomic_fetch_add(&g_pro_clarity_state.stat_resize_elided, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    return 1u;
#else
    (void)ctx;
    (void)yc;
    (void)op_kind;
    return 1u;
#endif
}

#if defined(__arm__)

/* AAPCS function-entry trampoline for 0x022F3DB8 (exp_orig = 0xE92D4800) */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_resize_needed(void) {
    __asm__ volatile(
        "b gfx_pro_clarity_hook_resize_needed\n\t"
    );
}

/* AAPCS function-entry trampoline for 0x022DD164 (exp_orig = 0xE92D4830) */
PRO_CL_NO_NEON __attribute__((naked))
void gfx_pro_tramp_clarity_mem_judge(void) {
    __asm__ volatile(
        "b gfx_pro_clarity_hook_mem_judge\n\t"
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

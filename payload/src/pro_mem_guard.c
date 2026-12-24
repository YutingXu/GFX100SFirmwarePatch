/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 Compact Runtime Memory Guard Layer (`pro_mem_guard.c`)
 *
 * Compiled with `-mfpu=vfpv3-d16` -> ZERO D16..D31 registers touched, ZERO libc,
 * ZERO 64-bit EABI division, safe inside any ThreadX task or ISR across all 4 Cortex-A7 cores.
 */

#include "pro_mem_guard.h"

#if defined(__arm__) && !defined(PRO_MEM_GUARD_HOST)

static inline u32 guard_read_sp(void) {
    u32 sp_val;
    __asm__ volatile("mov %0, sp" : "=r"(sp_val));
    return sp_val;
}

static inline void guard_dmb_sy(void) {
    __asm__ volatile("dmb sy" ::: "memory");
}

void gfx_pro_guard_clean_dcache(u32 addr, u32 len) {
    if (len == 0u) return;
    u32 cur = addr & ~63u;
    u64 end64 = (u64)addr + (u64)len;
    if (end64 > 0xFFFFFFFFull) end64 = 0xFFFFFFFFull;
    u32 end = (u32)end64;
    guard_dmb_sy();
    while (cur < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(cur) : "memory");
        if (cur > 0xFFFFFFBFu) break;
        cur += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline ProGuardTelem *guard_telem_ptr(void) {
    return (ProGuardTelem *)(u32)PRO_GUARD_TELEM_ADDR;
}

__attribute__((noinline))
static u32 guard_ensure_init(ProGuardTelem *t) {
    u32 mag = __atomic_load_n(&t->magic, __ATOMIC_ACQUIRE);
    if (mag == PRO_GUARD_TELEM_MAGIC &&
        __atomic_load_n(&t->version, __ATOMIC_RELAXED) == PRO_GUARD_TELEM_VERSION) {
        return 1u;
    }

    /* 4-core SMP race-free cold-init: claim single initializer via CAS -> 'INIT' sentinel */
    for (u32 tries = 0u; tries < 1024u; tries++) {
        mag = __atomic_load_n(&t->magic, __ATOMIC_ACQUIRE);
        if (mag == PRO_GUARD_TELEM_MAGIC &&
            __atomic_load_n(&t->version, __ATOMIC_RELAXED) == PRO_GUARD_TELEM_VERSION) {
            return 1u;
        }
        if (mag == PRO_GUARD_TELEM_INITING) {
            __asm__ volatile("yield" ::: "memory");
            continue;
        }
        if (__atomic_compare_exchange_n(&t->magic, &mag, PRO_GUARD_TELEM_INITING,
                                        1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            u32 *words = (u32 *)t;
            for (u32 i = 1u; i < (u32)(sizeof(ProGuardTelem) / sizeof(u32)); i++) {
                words[i] = 0u;
            }
            for (u32 s = 0u; s < PRO_GUARD_HOOK_SLOTS; s++) {
                t->min_sp_seen[s] = 0xFFFFFFFFu;
                t->max_sp_seen[s] = 0u;
            }
            t->version = PRO_GUARD_TELEM_VERSION;
            guard_dmb_sy();
            __atomic_store_n(&t->magic, PRO_GUARD_TELEM_MAGIC, __ATOMIC_RELEASE);
            gfx_pro_guard_clean_dcache(PRO_GUARD_TELEM_ADDR, (u32)sizeof(ProGuardTelem));
            return 1u;
        }
    }
    /* Timed out waiting for initializer (e.g. IRQ preempted init core): fail safe,
     * never touch uninitialized telemetry or leak asymmetric active_hook_depth! */
    return 0u;
}

void gfx_pro_guard_init(void) {
    (void)guard_ensure_init(guard_telem_ptr());
}

/* Called only on the aligned slow path. Keep the boundary observation
 * separate from the SP measured deeper inside gfx_pro_guard_hook_enter. */
void gfx_pro_guard_lcdc1_realign(u32 incoming_sp) {
    ProGuardTelem *t = guard_telem_ptr();
    if (!guard_ensure_init(t)) return;
    __atomic_store_n(&t->lcdc1_last_realign_sp, incoming_sp, __ATOMIC_RELAXED);
    u32 prev = __atomic_fetch_add(&t->lcdc1_realign_count, 1u, __ATOMIC_RELAXED);
    if ((prev & 63u) == 0u) {
        gfx_pro_guard_clean_dcache(PRO_GUARD_TELEM_ADDR + 64u, 64u);
    }
}

void gfx_pro_guard_hook_enter(u32 slot) {
    ProGuardTelem *t = guard_telem_ptr();
    if (!guard_ensure_init(t)) return;
    __atomic_add_fetch(&t->active_hook_depth, 1u, __ATOMIC_ACQ_REL);

    if (slot >= PRO_GUARD_HOOK_SLOTS) return;

    __atomic_add_fetch(&t->hook_enter_cnt[slot], 1u, __ATOMIC_RELAXED);

    u32 sp_val = guard_read_sp();
    u32 changed = 0u;

    /* Track monotonic min_sp_seen[slot] via lock-free CAS */
    u32 cur_min = __atomic_load_n(&t->min_sp_seen[slot], __ATOMIC_RELAXED);
    while (sp_val < cur_min) {
        if (__atomic_compare_exchange_n(&t->min_sp_seen[slot], &cur_min, sp_val,
                                        1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            changed = 1u;
            break;
        }
    }

    /* Track monotonic max_sp_seen[slot] via lock-free CAS */
    u32 cur_max = __atomic_load_n(&t->max_sp_seen[slot], __ATOMIC_RELAXED);
    while (sp_val > cur_max) {
        if (__atomic_compare_exchange_n(&t->max_sp_seen[slot], &cur_max, sp_val,
                                        1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            changed = 1u;
            break;
        }
    }

    /* Warn if SP is outside normal low-DRAM range or unaligned (< 8-byte AAPCS boundary for LDRD/VLDM).
     * Throttle D-cache clean to first warning and every 64th hit to avoid 60 Hz cache-clean storms. */
    u32 outside = sp_val < 0x00040000u || sp_val >= PRO_DRAM_LOW_LIMIT;
    if (outside || (sp_val & 7u) != 0u) {
        if (outside) {
            __atomic_fetch_or(&t->stack_range_mask, 1u << slot, __ATOMIC_RELAXED);
        }
        if (sp_val & 7u) {
            __atomic_fetch_or(&t->stack_alignment_mask, 1u << slot, __ATOMIC_RELAXED);
        }
        u32 prev_warn = __atomic_fetch_add(&t->stack_warn, 1u, __ATOMIC_RELAXED);
        if (prev_warn == 0u || (prev_warn & 63u) == 0u) {
            changed = 1u;
        }
    }

    if (changed) {
        gfx_pro_guard_clean_dcache(PRO_GUARD_TELEM_ADDR, (u32)sizeof(ProGuardTelem));
    }
}

void gfx_pro_guard_hook_exit(u32 slot) {
    (void)slot;
    ProGuardTelem *t = guard_telem_ptr();
    if (__atomic_load_n(&t->magic, __ATOMIC_ACQUIRE) != PRO_GUARD_TELEM_MAGIC) {
        return;
    }
    /* Saturating atomic decrement (never underflows below 0) */
    u32 cur = __atomic_load_n(&t->active_hook_depth, __ATOMIC_ACQUIRE);
    while (cur > 0u) {
        if (__atomic_compare_exchange_n(&t->active_hook_depth, &cur, cur - 1u,
                                        1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
}

void gfx_pro_guard_record_fault(u32 err_code, u32 bad_addr, u32 bad_aux) {
    ProGuardTelem *t = guard_telem_ptr();
    if (!guard_ensure_init(t)) return;

    __atomic_add_fetch(&t->reject_total, 1u, __ATOMIC_RELAXED);
    switch (err_code) {
        case PRO_GUARD_ERR_BAD_FB_ADDR:
        case PRO_GUARD_ERR_BAD_FB_SPAN:
            __atomic_add_fetch(&t->bad_fb_addr, 1u, __ATOMIC_RELAXED);
            break;
        case PRO_GUARD_ERR_BKUP_BLOCKED:
            __atomic_add_fetch(&t->bkup_blocked, 1u, __ATOMIC_RELAXED);
            break;
        case PRO_GUARD_ERR_BAD_SYNC_ADDR:
            __atomic_add_fetch(&t->bad_sync_addr, 1u, __ATOMIC_RELAXED);
            break;
        case PRO_GUARD_ERR_EYE_NULL_ARG:
        case PRO_GUARD_ERR_EYE_BAD_DIM:
        case PRO_GUARD_ERR_EYE_BAD_TREE:
            __atomic_add_fetch(&t->eye_guard_hits, 1u, __ATOMIC_RELAXED);
            break;
        case PRO_GUARD_ERR_MENU_CLAMPED:
            __atomic_add_fetch(&t->menu_clamped, 1u, __ATOMIC_RELAXED);
            break;
        case PRO_GUARD_ERR_SPAN_OVERFLOW:
            __atomic_add_fetch(&t->bad_span, 1u, __ATOMIC_RELAXED);
            break;
        default:
            break;
    }

    /* Deadlock-free bounded CAS seqlock for the 4 last-fault detail words */
    u32 acquired = 0u;
    u32 seq_even = 0u;
    for (u32 tries = 0u; tries < 64u; tries++) {
        u32 cur = __atomic_load_n(&t->seq, __ATOMIC_ACQUIRE);
        if ((cur & 1u) == 0u) {
            if (__atomic_compare_exchange_n(&t->seq, &cur, cur + 1u,
                                            1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                seq_even = cur;
                acquired = 1u;
                break;
            }
        }
    }

    if (acquired) {
        guard_dmb_sy();
        t->last_err_code  = err_code;
        t->last_caller_lr = (u32)(unsigned long)__builtin_return_address(0);
        t->last_bad_addr  = bad_addr;
        t->last_bad_aux   = bad_aux;
        guard_dmb_sy();
        __atomic_store_n(&t->seq, seq_even + 2u, __ATOMIC_RELEASE);
    }
    gfx_pro_guard_clean_dcache(PRO_GUARD_TELEM_ADDR, (u32)sizeof(ProGuardTelem));
}

u32 gfx_pro_valid_osd_fb_span(u32 addr, u32 stride_px, u32 w, u32 h) {
    if (addr < PRO_DRAM_FW_RO_END || addr >= PRO_DRAM_LOW_LIMIT || (addr & 3u) != 0u) {
        return 0u;
    }
    if (w < 320u || w > 2048u || h < 240u || h > 1536u) {
        return 0u;
    }
    if (stride_px < w || stride_px > 2048u) {
        return 0u;
    }
    u64 bytes = (u64)stride_px * (u64)h * 4ull;
    if (bytes == 0ull || (u64)addr + bytes > (u64)PRO_DRAM_LOW_LIMIT) {
        return 0u;
    }
    return 1u;
}

#endif /* defined(__arm__) && !defined(PRO_MEM_GUARD_HOST) */

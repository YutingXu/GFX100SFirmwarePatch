/*
 * GFX100S 2.13 Real-Camera Autonomous HIL Bridge Endpoint (`0x0089F700`, 'HIL1')
 * + Hardware Microsecond Timing / Perf Ring (`0x0089F740..0x0089F7FF`, 'PRF1')
 *
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Strictly freestanding integer C (`-mcpu=cortex-a7 -mfpu=vfpv4-d16 -Os`):
 *   ZERO NEON, ZERO D16..D31, ZERO VFP math, ZERO libc *UND*, ZERO div64.
 */

#include "pro_hil_bridge.h"

#ifdef __arm__
#define PRO_HIL_NO_NEON __attribute__((target("no-neon,no-d32")))
#else
#define PRO_HIL_NO_NEON
#endif

#ifndef PRO_SHARED_STATE
#  if defined(__arm__) && !defined(PRO_AB_HOST_TEST)
#    define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#  else
#    define PRO_SHARED_STATE
#  endif
#endif

#if defined(__arm__)
extern uint32_t pro_format_vid_ee_sync(void) __attribute__((weak));
extern uint32_t pro_format_vid_ee_restore(void) __attribute__((weak));
#endif

/* Verified physical key codes from catalog/firmware/gfx100s/2.13/control-ids.generated.json
 * and control-links.json (indexed by ProHilKeyId). */
static const uint8_t kHilPhysKeyMap[PRO_HIL_KEY_COUNT] = {
    0u,   /* 0:  NONE */
    22u,  /* 1:  MENU (EXE_M / menu_ok_button) */
    22u,  /* 2:  OK   (EXE_M / menu_ok_button) */
    72u,  /* 3:  UP   (8DIR_U) */
    73u,  /* 4:  DOWN (8DIR_D) */
    75u,  /* 5:  LEFT (8DIR_L) */
    74u,  /* 6:  RIGHT (8DIR_R) */
    71u,  /* 7:  STICK_PUSH (8DIR_PUSH) */
    23u,  /* 8:  BACK (DISP_B / disp_back_button) */
    23u,  /* 9:  DISP (DISP_B / disp_back_button) */
    38u,  /* 10: DRIVE */
    25u,  /* 11: Q (K_Q) */
    11u,  /* 12: PLAY (K_PLAY) */
    2u,   /* 13: S1 */
    3u,   /* 14: S2 */
    49u,  /* 15: AFON (KEY_CODE_AF_ON) */
    47u,  /* 16: AEL (AE-LOCK) */
    30u,  /* 17: FN1 (FUNCTION) */
    31u,  /* 18: FN2 (FUNCTION2) */
    32u,  /* 19: FN3 (KEY_CODE_FUNCTION3) */
    33u,  /* 20: FN4 (KEY_CODE_FUNCTION4) */
    218u, /* 21: MOVIE_REC */
    24u,  /* 22: DELETE */
    35u   /* 23: VIEW */
};

/* Concurrency, tap auto-release & non-blocking shutter observer state (.pro_shared_state) */
PRO_SHARED_STATE static volatile uint32_t s_hil_busy;
PRO_SHARED_STATE static volatile uint32_t s_perf_init_busy;
PRO_SHARED_STATE static uint32_t s_pending_rel_key;
PRO_SHARED_STATE static uint32_t s_pending_rel_ticks;
PRO_SHARED_STATE static uint32_t s_obs_state;  /* 0=idle, 1=await card_busy, 2=await card_done, 3=await af_lock */
PRO_SHARED_STATE static uint32_t s_obs_af_seen;
PRO_SHARED_STATE static uint32_t s_obs_t_s1;
PRO_SHARED_STATE static uint32_t s_obs_t_s2;
PRO_SHARED_STATE static uint32_t s_obs_t_busy;
/* Dedicated ZERO-LOCK ISR-safe 60 Hz shutter-transition observer state (.pro_shared_state) */
PRO_SHARED_STATE static uint32_t s_isr_inited;
PRO_SHARED_STATE static uint32_t s_isr_prev_scr;
PRO_SHARED_STATE static uint32_t s_isr_prev_af;
PRO_SHARED_STATE static uint32_t s_isr_prev_card;
PRO_SHARED_STATE static uint32_t s_isr_in_shot; /* 0=idle, 1=in S1, 2=in S2/capture */
PRO_SHARED_STATE static uint32_t s_isr_t_s1;
PRO_SHARED_STATE static uint32_t s_isr_t_s2;
PRO_SHARED_STATE static uint32_t s_isr_t_busy;

PRO_HIL_NO_NEON
static inline void hil_dmb_sy(void) {
#if defined(__arm__) && !defined(__thumb__)
    __asm__ volatile("dmb sy" ::: "memory");
#endif
}

PRO_HIL_NO_NEON
static inline void hil_dsb_sy(void) {
#if defined(__arm__) && !defined(__thumb__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

PRO_HIL_NO_NEON
static inline void hil_dccmvac_range(void *addr, uint32_t bytes) {
#if defined(__arm__) && !defined(__thumb__)
    uint32_t start = ((uint32_t)(uintptr_t)addr) & ~63u;
    uint32_t end = ((uint32_t)(uintptr_t)addr) + bytes;
    for (uint32_t cur = start; cur < end; cur += 64u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(cur) : "memory");
    }
    hil_dsb_sy();
#else
    (void)addr;
    (void)bytes;
#endif
}

PRO_HIL_NO_NEON
static inline uint32_t hil_claim_lock(void) {
    uint32_t expected = 0u;
    return __atomic_compare_exchange_n(
        &s_hil_busy, &expected, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
    ) ? 1u : 0u;
}

PRO_HIL_NO_NEON
static inline void hil_release_lock(void) {
    __atomic_store_n(&s_hil_busy, 0u, __ATOMIC_RELEASE);
}

PRO_HIL_NO_NEON
static void hil_zero_sys(ProHilSysSnapshot *s) {
    s->mvfr0 = 0u;
    s->mvfr1 = 0u;
    s->ui_mode = 0u;
    s->sys_mode = 0u;
    s->last_scr_no = 0u;
    s->menu_tbl = 0u;
    s->menu_cur_idx = 0u;
    s->lcdc1_hits = 0u;
    s->af_status = 0u;
    s->card_storing = 0u;
    s->tmr7_reload = 0u;
}

PRO_HIL_NO_NEON
static void hil_zero_fb(ProHilFbSnapshot *f) {
    f->pic_lo = 0u;
    f->width = 0u;
    f->height = 0u;
    f->stride_px = 0u;
    f->yuv_lo = 0u;
    f->yuv_w = 0u;
    f->yuv_h = 0u;
    f->layer_en = 0u;
}

PRO_HIL_NO_NEON
uint32_t gfx_pro_hil_resolve_phys_key(uint32_t key_arg) {
    if ((key_arg & PRO_HIL_KEY_RAW_FLAG) != 0u) {
        uint32_t raw = key_arg & 0xFFu;
        return (raw > 0u && raw <= 250u) ? raw : 0u;
    }
    if (key_arg > 0u && key_arg < PRO_HIL_KEY_COUNT) {
        return (uint32_t)kHilPhysKeyMap[key_arg];
    }
    return 0u;
}

PRO_HIL_NO_NEON
void gfx_pro_hil_reset_state(void) {
    s_hil_busy = 0u;
    s_perf_init_busy = 0u;
    s_pending_rel_key = 0u;
    s_pending_rel_ticks = 0u;
    s_obs_state = 0u;
    s_obs_af_seen = 0u;
    s_obs_t_s1 = 0u;
    s_obs_t_s2 = 0u;
    s_obs_t_busy = 0u;
    s_isr_inited = 0u;
    s_isr_prev_scr = 0u;
    s_isr_prev_af = 0u;
    s_isr_prev_card = 0u;
    s_isr_in_shot = 0u;
    s_isr_t_s1 = 0u;
    s_isr_t_s2 = 0u;
    s_isr_t_busy = 0u;
}

PRO_HIL_NO_NEON
void gfx_pro_hil_init_mailbox(ProHilMailbox *mb) {
    if (!mb) {
        return;
    }
    mb->magic   = PRO_HIL_MAGIC;
    mb->version = PRO_HIL_VERSION;
    mb->op      = PRO_HIL_OP_NOP;
    mb->seq_req = 0u;
    mb->arg0    = 0u;
    mb->arg1    = 0u;
    mb->arg2    = 0u;
    mb->status  = PRO_HIL_OK;
    mb->seq_ack = 0u;
    for (uint32_t i = 0u; i < 7u; i++) {
        mb->res[i] = 0u;
    }
    hil_dsb_sy();
    hil_dccmvac_range(mb, (uint32_t)sizeof(*mb));
}

PRO_HIL_NO_NEON
void gfx_pro_perf_init_ring(ProPerfRing *ring) {
    if (!ring) {
        return;
    }
    /* Zero slots & metadata FIRST; publish magic LAST with release barrier. */
    ring->seq      = 0u;
    ring->t_now_us = 0u;
    for (uint32_t i = 0u; i < PRO_PERF_SLOT_COUNT; i++) {
        ring->slots[i].tag = 0u;
        ring->slots[i].t_us = 0u;
        ring->slots[i].delta_us = 0u;
        ring->slots[i].arg0 = 0u;
    }
    __atomic_store_n(&ring->slot_cap, PRO_PERF_SLOT_COUNT, __ATOMIC_RELAXED);
    hil_dmb_sy();
    __atomic_store_n(&ring->magic, PRO_PERF_MAGIC, __ATOMIC_RELEASE);
    hil_dsb_sy();
    hil_dccmvac_range(ring, (uint32_t)sizeof(*ring));
}

PRO_HIL_NO_NEON __attribute__((noinline))
static uint32_t hil_ensure_perf_ring_init(ProPerfRing *ring) {
    if (__atomic_load_n(&ring->magic, __ATOMIC_ACQUIRE) == PRO_PERF_MAGIC &&
        __atomic_load_n(&ring->slot_cap, __ATOMIC_ACQUIRE) == PRO_PERF_SLOT_COUNT) {
        return 1u;
    }
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&s_perf_init_busy, &expected, 1u, 0,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return 0u; /* Concurrent init in progress; never spin or wipe live slots! */
    }
    if (__atomic_load_n(&ring->magic, __ATOMIC_RELAXED) != PRO_PERF_MAGIC ||
        __atomic_load_n(&ring->slot_cap, __ATOMIC_RELAXED) != PRO_PERF_SLOT_COUNT) {
        gfx_pro_perf_init_ring(ring);
    }
    __atomic_store_n(&s_perf_init_busy, 0u, __ATOMIC_RELEASE);
    return 1u;
}

PRO_HIL_NO_NEON __attribute__((noinline))
void gfx_pro_perf_record(ProPerfRing *ring, uint32_t tag, uint32_t t_us,
                         uint32_t delta_us, uint32_t arg0) {
    if (!ring || !hil_ensure_perf_ring_init(ring)) {
        return;
    }
    uint32_t seq = __atomic_fetch_add(&ring->seq, 1u, __ATOMIC_ACQ_REL);
    uint32_t idx = seq % PRO_PERF_SLOT_COUNT;
    ring->slots[idx].tag = tag;
    ring->slots[idx].t_us = t_us;
    ring->slots[idx].delta_us = delta_us;
    ring->slots[idx].arg0 = arg0;
    ring->t_now_us = t_us;
    hil_dmb_sy();
}

/* Wrap-safe monotonic elapsed helper: ignores small backwards jumps instead of wrapping
 * to 0xFFFFxxxx and exiting waits prematurely. Handles 32-bit wrap up to ~35.7 minutes. */
PRO_HIL_NO_NEON
static inline uint32_t hil_elapsed_us(uint32_t now, uint32_t start) {
    int32_t delta = (int32_t)(now - start);
    return (delta > 0) ? (uint32_t)delta : 0u;
}

PRO_HIL_NO_NEON
static inline uint32_t hil_is_rec_scr(uint32_t scr) {
    return (scr == PRO_HIL_SCR_REC || scr == PRO_HIL_SCR_REC_ALT) ? 1u : 0u;
}

PRO_HIL_NO_NEON
static inline uint32_t hil_is_s1_scr(uint32_t scr) {
    return (scr == PRO_HIL_SCR_S1 || scr == PRO_HIL_SCR_S1_ALT) ? 1u : 0u;
}

PRO_HIL_NO_NEON
uint32_t gfx_pro_hil_obs_step(ProPerfRing *ring, uint32_t now_us,
                              uint32_t scr_no, uint32_t af_status,
                              uint32_t card_storing) {
    uint32_t card = (card_storing != 0u) ? 1u : 0u;
    uint32_t events = 0u;

    if (!ring) {
        return 0u;
    }
    if (!s_isr_inited) {
        s_isr_prev_scr = scr_no;
        s_isr_prev_af = af_status;
        s_isr_prev_card = card;
        s_isr_in_shot = 0u;
        s_isr_t_s1 = 0u;
        s_isr_t_s2 = 0u;
        s_isr_t_busy = 0u;
        s_isr_inited = 1u;
        return 0u;
    }

    uint32_t prev_scr = s_isr_prev_scr;
    uint32_t prev_af = s_isr_prev_af;
    uint32_t prev_card = s_isr_prev_card;

    if (scr_no != prev_scr) {
        uint32_t meta = ((prev_scr & 0xFFFFu) << 16) | (scr_no & 0xFFFFu);
        if (hil_is_s1_scr(scr_no) && !hil_is_s1_scr(prev_scr)) {
            s_isr_t_s1 = now_us;
            s_isr_in_shot = 1u;
            gfx_pro_perf_record(ring, PRO_PERF_TAG_S1_DOWN, now_us, 0u, meta);
            events += 1u;
        } else if (scr_no == PRO_HIL_SCR_S2 && prev_scr != PRO_HIL_SCR_S2) {
            uint32_t dt = (s_isr_in_shot != 0u)
                          ? hil_elapsed_us(now_us, s_isr_t_s1) : 0u;
            s_isr_t_s2 = now_us;
            s_isr_in_shot = 2u;
            gfx_pro_perf_record(ring, PRO_PERF_TAG_S2_DOWN, now_us, dt, meta);
            events += 1u;
        } else if (hil_is_rec_scr(scr_no) && s_isr_in_shot != 0u) {
            uint32_t ref_t = (s_isr_in_shot >= 2u) ? s_isr_t_s2 : s_isr_t_s1;
            gfx_pro_perf_record(ring, PRO_PERF_TAG_RELEASE, now_us,
                                hil_elapsed_us(now_us, ref_t), meta);
            s_isr_in_shot = 0u;
            events += 1u;
        }
        s_isr_prev_scr = scr_no;
    }

    if (af_status != prev_af) {
        if (af_status == 2u && s_isr_in_shot != 0u) {
            gfx_pro_perf_record(ring, PRO_PERF_TAG_AF_LOCK, now_us,
                                hil_elapsed_us(now_us, s_isr_t_s1),
                                ((scr_no & 0xFFFFu) << 16) | (af_status & 0xFFu));
            events += 1u;
        }
        s_isr_prev_af = af_status;
    }

    if (card != prev_card) {
        if (card != 0u) {
            uint32_t dt = (s_isr_in_shot >= 2u)
                          ? hil_elapsed_us(now_us, s_isr_t_s2) : 0u;
            s_isr_t_busy = now_us;
            gfx_pro_perf_record(ring, PRO_PERF_TAG_CARD_BUSY, now_us, dt,
                                ((scr_no & 0xFFFFu) << 16) | card);
            events += 1u;
        } else {
            uint32_t dt = (s_isr_t_busy != 0u)
                          ? hil_elapsed_us(now_us, s_isr_t_busy) : 0u;
            s_isr_t_busy = 0u;
            gfx_pro_perf_record(ring, PRO_PERF_TAG_CARD_DONE, now_us, dt,
                                (scr_no & 0xFFFFu) << 16);
            events += 1u;
        }
        s_isr_prev_card = card;
    }

    if (events != 0u) {
        hil_dccmvac_range(ring, (uint32_t)sizeof(*ring));
    }
    return events;
}

PRO_HIL_NO_NEON
static void hil_tick_pending_release(const ProHilOps *ops) {
    if (s_pending_rel_ticks == 0u || s_pending_rel_key == 0u) {
        return;
    }
    s_pending_rel_ticks -= 1u;
    if (s_pending_rel_ticks == 0u) {
        uint32_t phys = s_pending_rel_key;
        s_pending_rel_key = 0u;
        if (ops && ops->key_post) {
            ops->key_post(phys, 0u, ops->ctx);
        }
    }
}

PRO_HIL_NO_NEON
static uint32_t hil_remaining_budget_us(uint32_t now, uint32_t global_start) {
    uint32_t spent = hil_elapsed_us(now, global_start);
    return (spent < PRO_HIL_SHUTTER_MAX_WAIT_US)
           ? (PRO_HIL_SHUTTER_MAX_WAIT_US - spent)
           : 0u;
}

PRO_HIL_NO_NEON
static void hil_obs_tick(ProPerfRing *ring, const ProHilOps *ops) {
    if (s_obs_state == 0u || !ops || !ops->read_sys || !ops->now_us) {
        return;
    }
    ProHilSysSnapshot sys;
    hil_zero_sys(&sys);
    ops->read_sys(&sys, ops->ctx);
    uint32_t now = (uint32_t)ops->now_us(ops->ctx);

    if (s_obs_af_seen == 0u && sys.af_status == 2u) {
        s_obs_af_seen = 1u;
        if (ring) {
            gfx_pro_perf_record(ring, PRO_PERF_TAG_AF_LOCK, now,
                                hil_elapsed_us(now, s_obs_t_s1), sys.af_status);
        }
        if (s_obs_state == 3u) {
            s_obs_state = 0u;
            return;
        }
    }

    if (s_obs_state == 1u) {
        if (sys.card_storing != 0u) {
            s_obs_t_busy = now;
            s_obs_state = 2u;
            if (ring) {
                gfx_pro_perf_record(ring, PRO_PERF_TAG_CARD_BUSY, now,
                                    hil_elapsed_us(now, s_obs_t_s2), sys.card_storing);
            }
        } else if (hil_elapsed_us(now, s_obs_t_s2) >= 5000000u) {
            s_obs_state = 0u;
        }
    } else if (s_obs_state == 2u) {
        if (sys.card_storing == 0u) {
            s_obs_state = 0u;
            if (ring) {
                gfx_pro_perf_record(ring, PRO_PERF_TAG_CARD_DONE, now,
                                    hil_elapsed_us(now, s_obs_t_busy), 0u);
            }
        } else if (hil_elapsed_us(now, s_obs_t_busy) >= 8000000u) {
            s_obs_state = 0u;
        }
    } else if (s_obs_state == 3u && hil_elapsed_us(now, s_obs_t_s1) >= 5000000u) {
        s_obs_state = 0u;
    }
}

PRO_HIL_NO_NEON
static uint32_t hil_wait_us(const ProHilOps *ops, uint32_t target_us,
                            uint32_t global_start) {
    if (!ops->now_us || target_us == 0u) {
        return 0u;
    }
    uint32_t t0 = (uint32_t)ops->now_us(ops->ctx);
    uint32_t rem = hil_remaining_budget_us(t0, global_start);
    if (rem == 0u) {
        return 0u;
    }
    if (target_us > rem) {
        target_us = rem;
    }
    for (uint32_t guard = 0u; guard < 20000000u; guard++) {
        uint32_t elapsed = hil_elapsed_us((uint32_t)ops->now_us(ops->ctx), t0);
        if (elapsed >= target_us) {
            return elapsed;
        }
    }
    return hil_elapsed_us((uint32_t)ops->now_us(ops->ctx), t0);
}

PRO_HIL_NO_NEON
static uint32_t hil_exec_shutter(ProPerfRing *ring, const ProHilOps *ops,
                                 uint32_t mode, uint32_t s1_ms, uint32_t s2_ms,
                                 uint32_t res[7]) {
    if (!ops->key_post) {
        return PRO_HIL_ERR_NO_CALLBACK;
    }
    if (mode > PRO_HIL_SHUTTER_RELEASE) {
        return PRO_HIL_ERR_BAD_ARG;
    }

    const uint32_t no_wait = (s1_ms == PRO_HIL_SHUTTER_NOWAIT ||
                              s2_ms == PRO_HIL_SHUTTER_NOWAIT) ? 1u : 0u;
    uint32_t t_start = ops->now_us ? (uint32_t)ops->now_us(ops->ctx) : 0u;
    uint32_t dt_af   = PRO_HIL_DELTA_NONE;
    uint32_t dt_s2   = PRO_HIL_DELTA_NONE;
    uint32_t dt_busy = PRO_HIL_DELTA_NONE;
    uint32_t dt_done = PRO_HIL_DELTA_NONE;
    ProHilSysSnapshot sys;
    hil_zero_sys(&sys);

    if (mode == PRO_HIL_SHUTTER_RELEASE) {
        s_obs_state = 0u;
        s_obs_af_seen = 0u;
        ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S2], 0u, ops->ctx);
        ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S1], 0u, ops->ctx);
        if (ring) {
            gfx_pro_perf_record(ring, PRO_PERF_TAG_RELEASE, t_start, 0u, mode);
        }
    } else if (mode == PRO_HIL_SHUTTER_HALF) {
        s_obs_t_s1 = t_start;
        s_obs_af_seen = 0u;
        s_obs_state = 3u;
        ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S1], 1u, ops->ctx);
        if (ring) {
            gfx_pro_perf_record(ring, PRO_PERF_TAG_S1_DOWN, t_start, 0u, mode);
        }
    } else if (mode == PRO_HIL_SHUTTER_FULL) {
        s_obs_t_s2 = t_start;
        s_obs_state = 1u;
        ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S2], 1u, ops->ctx);
        dt_s2 = 0u;
        if (ring) {
            gfx_pro_perf_record(ring, PRO_PERF_TAG_S2_DOWN, t_start, 0u, mode);
        }
        if (!no_wait) {
            uint32_t hold = (s2_ms == 0u) ? 80u : ((s2_ms > 500u) ? 500u : s2_ms);
            (void)hil_wait_us(ops, hold * 1000u, t_start);
            ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S2], 0u, ops->ctx);
            if (ring) {
                uint32_t t_rel = ops->now_us ? (uint32_t)ops->now_us(ops->ctx) : 0u;
                gfx_pro_perf_record(ring, PRO_PERF_TAG_RELEASE, t_rel,
                                    hil_elapsed_us(t_rel, t_start), mode);
            }
        }
    } else {
        /* COLD (0) or WARM (1): S1 -> (AF/prehold) -> S2 -> release -> bounded card poll.
         * Total blocking wait is strictly <= PRO_HIL_SHUTTER_MAX_WAIT_US (2.0 s < 5.0 s USB).
         * Unobserved AF/card transitions arm s_obs_state for non-blocking background polling. */
        uint32_t prehold_ms = s1_ms;
        if (prehold_ms == 0u) {
            prehold_ms = (mode == PRO_HIL_SHUTTER_WARM) ? 400u : 0u;
        } else if (prehold_ms > 1000u && prehold_ms != PRO_HIL_SHUTTER_NOWAIT) {
            prehold_ms = 1000u;
        }
        uint32_t s2_hold_ms = (s2_ms == 0u) ? 80u
                            : ((s2_ms > 500u && s2_ms != PRO_HIL_SHUTTER_NOWAIT) ? 500u : s2_ms);

        s_obs_t_s1 = t_start;
        s_obs_af_seen = 0u;
        s_obs_state = 0u;

        ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S1], 1u, ops->ctx);
        if (ring) {
            gfx_pro_perf_record(ring, PRO_PERF_TAG_S1_DOWN, t_start, 0u, mode);
        }

        if (!no_wait && prehold_ms > 0u && ops->now_us) {
            uint32_t target_us = prehold_ms * 1000u;
            uint32_t rem = hil_remaining_budget_us(t_start, t_start);
            if (target_us > rem) {
                target_us = rem;
            }
            for (uint32_t guard = 0u; guard < 20000000u; guard++) {
                uint32_t now = (uint32_t)ops->now_us(ops->ctx);
                uint32_t el = hil_elapsed_us(now, t_start);
                if (dt_af == PRO_HIL_DELTA_NONE && ops->read_sys) {
                    ops->read_sys(&sys, ops->ctx);
                    if (sys.af_status == 2u) {
                        dt_af = el;
                        s_obs_af_seen = 1u;
                        if (ring) {
                            gfx_pro_perf_record(ring, PRO_PERF_TAG_AF_LOCK, now, el, sys.af_status);
                        }
                    }
                }
                if (el >= target_us) {
                    break;
                }
            }
        }

        uint32_t t_s2 = ops->now_us ? (uint32_t)ops->now_us(ops->ctx) : t_start;
        dt_s2 = hil_elapsed_us(t_s2, t_start);
        s_obs_t_s2 = t_s2;
        ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S2], 1u, ops->ctx);
        if (ring) {
            gfx_pro_perf_record(ring, PRO_PERF_TAG_S2_DOWN, t_s2, dt_s2, mode);
        }

        if (no_wait) {
            /* Return immediately (< 50 us); background polls observe AF_LOCK/CARD_BUSY/CARD_DONE */
            s_obs_state = 1u;
        } else {
            /* Hold S2 briefly (within 2.0 s cap), release S2 + S1, then bounded card poll */
            (void)hil_wait_us(ops, s2_hold_ms * 1000u, t_start);
            ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S2], 0u, ops->ctx);
            ops->key_post(kHilPhysKeyMap[PRO_HIL_KEY_S1], 0u, ops->ctx);
            if (ring) {
                uint32_t t_rel = ops->now_us ? (uint32_t)ops->now_us(ops->ctx) : t_s2;
                gfx_pro_perf_record(ring, PRO_PERF_TAG_RELEASE, t_rel,
                                    hil_elapsed_us(t_rel, t_start), mode);
            }
            if (ops->read_sys && ops->now_us) {
                uint32_t t_busy_abs = 0u;
                uint32_t rem_busy = hil_remaining_budget_us((uint32_t)ops->now_us(ops->ctx), t_start);
                uint32_t busy_cap = (rem_busy > 400000u) ? 400000u : rem_busy;
                for (uint32_t guard = 0u; busy_cap > 0u && guard < 2000000u; guard++) {
                    uint32_t now = (uint32_t)ops->now_us(ops->ctx);
                    ops->read_sys(&sys, ops->ctx);
                    if (sys.card_storing != 0u) {
                        dt_busy = hil_elapsed_us(now, t_s2);
                        t_busy_abs = now;
                        s_obs_t_busy = now;
                        if (ring) {
                            gfx_pro_perf_record(ring, PRO_PERF_TAG_CARD_BUSY, now, dt_busy, sys.card_storing);
                        }
                        break;
                    }
                    if (hil_elapsed_us(now, t_s2) >= busy_cap) {
                        break;
                    }
                }
                if (dt_busy != PRO_HIL_DELTA_NONE) {
                    uint32_t rem_done = hil_remaining_budget_us((uint32_t)ops->now_us(ops->ctx), t_start);
                    uint32_t done_cap = (rem_done > 400000u) ? 400000u : rem_done;
                    for (uint32_t guard = 0u; done_cap > 0u && guard < 4000000u; guard++) {
                        uint32_t now = (uint32_t)ops->now_us(ops->ctx);
                        ops->read_sys(&sys, ops->ctx);
                        if (sys.card_storing == 0u) {
                            dt_done = hil_elapsed_us(now, t_busy_abs);
                            if (ring) {
                                gfx_pro_perf_record(ring, PRO_PERF_TAG_CARD_DONE, now, dt_done, 0u);
                            }
                            break;
                        }
                        if (hil_elapsed_us(now, t_busy_abs) >= done_cap) {
                            break;
                        }
                    }
                    s_obs_state = (dt_done == PRO_HIL_DELTA_NONE) ? 2u : 0u;
                } else {
                    s_obs_state = 1u;
                }
            }
        }
    }

    if (ops->read_sys) {
        ops->read_sys(&sys, ops->ctx);
    }
    res[0] = t_start;
    res[1] = dt_af;
    res[2] = dt_s2;
    res[3] = dt_busy;
    res[4] = dt_done;
    res[5] = ((sys.card_storing & 0xFFu) << 16) |
             ((sys.af_status & 0xFFu) << 8) |
             (mode & 0xFFu);
    res[6] = ring ? ring->seq : 0u;
    return PRO_HIL_OK;
}

PRO_HIL_NO_NEON
uint32_t gfx_pro_hil_service_with_ops(ProHilMailbox *mb, ProPerfRing *ring,
                                      const ProHilOps *ops) {
    if (!mb || !ops) {
        return 0u;
    }
    if (!hil_claim_lock()) {
        return 0u;
    }

    hil_tick_pending_release(ops);
    hil_obs_tick(ring, ops);

    if (__atomic_load_n(&mb->magic, __ATOMIC_ACQUIRE) != PRO_HIL_MAGIC) {
        hil_release_lock();
        return 0u;
    }

    uint32_t seq_req = __atomic_load_n(&mb->seq_req, __ATOMIC_ACQUIRE);
    uint32_t seq_ack = __atomic_load_n(&mb->seq_ack, __ATOMIC_RELAXED);
    if (seq_req == seq_ack) {
        hil_release_lock();
        return 0u;
    }

    uint32_t op   = mb->op;
    uint32_t arg0 = mb->arg0;
    uint32_t arg1 = mb->arg1;
    uint32_t arg2 = mb->arg2;
    uint32_t status = PRO_HIL_OK;
    uint32_t res[7];
    for (uint32_t i = 0u; i < 7u; i++) {
        res[i] = 0u;
    }

    switch (op) {
    case PRO_HIL_OP_NOP:
        break;

    case PRO_HIL_OP_PING: {
        ProHilSysSnapshot sys;
        hil_zero_sys(&sys);
        if (ops->read_sys) {
            ops->read_sys(&sys, ops->ctx);
        }
        res[0] = PRO_HIL_VERSION;
        res[1] = sys.mvfr0;
        res[2] = sys.mvfr1;
        res[3] = ((sys.last_scr_no & 0xFFFFu) << 16) |
                 ((sys.ui_mode & 0xFFu) << 8) |
                 (sys.sys_mode & 0xFFu);
        res[4] = sys.menu_tbl;
        res[5] = sys.menu_cur_idx;
        res[6] = sys.lcdc1_hits;
        break;
    }

    case PRO_HIL_OP_PRESS_KEY: {
        if (!ops->key_post) {
            status = PRO_HIL_ERR_NO_CALLBACK;
            break;
        }
        uint32_t phys = gfx_pro_hil_resolve_phys_key(arg0);
        if (phys == 0u || arg1 > PRO_HIL_KEY_TAP) {
            status = PRO_HIL_ERR_BAD_ARG;
            break;
        }
        if (s_pending_rel_key != 0u) {
            ops->key_post(s_pending_rel_key, 0u, ops->ctx);
            s_pending_rel_key = 0u;
            s_pending_rel_ticks = 0u;
        }
        if (arg1 == PRO_HIL_KEY_RELEASE) {
            ops->key_post(phys, 0u, ops->ctx);
        } else if (arg1 == PRO_HIL_KEY_PRESS) {
            ops->key_post(phys, 1u, ops->ctx);
        } else {
            ops->key_post(phys, 1u, ops->ctx);
            if (arg2 == PRO_HIL_KEY_IMMEDIATE) {
                ops->key_post(phys, 0u, ops->ctx);
            } else {
                uint32_t hold = (arg2 == 0u) ? PRO_HIL_KEY_DEFAULT_HOLD : arg2;
                if (hold > PRO_HIL_KEY_MAX_HOLD) {
                    hold = PRO_HIL_KEY_MAX_HOLD;
                }
                s_pending_rel_key = phys;
                s_pending_rel_ticks = hold;
            }
        }
        res[0] = phys;
        res[1] = arg1;
        res[2] = s_pending_rel_ticks;
        break;
    }

    case PRO_HIL_OP_TOUCH: {
        if (!ops->tp_post) {
            status = PRO_HIL_ERR_NO_CALLBACK;
            break;
        }
        uint32_t ev_id = (arg0 == 0u) ? PRO_HIL_TP_EV_TAP : arg0;
        if (ev_id < PRO_HIL_TP_EV_MIN || ev_id > PRO_HIL_TP_EV_MAX) {
            status = PRO_HIL_ERR_BAD_ARG;
            break;
        }
        uint32_t cur_x  = arg1 & 0xFFFFu;
        uint32_t cur_y  = (arg1 >> 16) & 0xFFFFu;
        uint32_t prev_x = arg2 & 0xFFFFu;
        uint32_t prev_y = (arg2 >> 16) & 0xFFFFu;
        if (cur_x > PRO_HIL_LCD_MAX_X)  { cur_x  = PRO_HIL_LCD_MAX_X; }
        if (cur_y > PRO_HIL_LCD_MAX_Y)  { cur_y  = PRO_HIL_LCD_MAX_Y; }
        if (prev_x > PRO_HIL_LCD_MAX_X) { prev_x = PRO_HIL_LCD_MAX_X; }
        if (prev_y > PRO_HIL_LCD_MAX_Y) { prev_y = PRO_HIL_LCD_MAX_Y; }
        if (arg2 == 0u && ev_id == PRO_HIL_TP_EV_TAP) {
            prev_x = cur_x;
            prev_y = cur_y;
        }

        /* Exact stock TP_GESTURE_* 56-byte layout (verified @ 0x0124FBF4 / 0x01F3D340) */
        uint32_t ev56[14];
        for (uint32_t i = 0u; i < 14u; i++) {
            ev56[i] = 0u;
        }
        ev56[0] = ev_id;
        ev56[2] = cur_x;
        ev56[3] = cur_y;
        ev56[4] = prev_x;
        ev56[5] = prev_y;

        int32_t rc = ops->tp_post(ev56, ops->ctx);
        res[0] = ev_id;
        res[1] = (cur_y << 16) | cur_x;
        res[2] = (uint32_t)rc;
        if (rc != 0) {
            status = PRO_HIL_ERR_STOCK_FAIL;
        }
        break;
    }

    case PRO_HIL_OP_SYNC_ICACHE: {
        if (!ops->sync_icache) {
            status = PRO_HIL_ERR_NO_CALLBACK;
            break;
        }
        uint32_t hook_cnt = 0u;
        res[0] = ops->sync_icache(&hook_cnt, ops->ctx);
        res[1] = hook_cnt;
        break;
    }

    case PRO_HIL_OP_FB_INFO: {
        ProHilFbSnapshot fb;
        hil_zero_fb(&fb);
        if (ops->read_fb) {
            ops->read_fb(&fb, ops->ctx);
        }
        res[0] = fb.pic_lo;
        res[1] = fb.width;
        res[2] = fb.height;
        res[3] = fb.stride_px;
        res[4] = fb.yuv_lo;
        res[5] = ((fb.yuv_h & 0xFFFFu) << 16) | (fb.yuv_w & 0xFFFFu);
        res[6] = fb.layer_en;
        break;
    }

    case PRO_HIL_OP_SHUTTER:
        status = hil_exec_shutter(ring, ops, arg0, arg1, arg2, res);
        break;

    case PRO_HIL_OP_PERF_NOW: {
        uint64_t t_us = ops->now_us ? ops->now_us(ops->ctx) : 0ULL;
        ProHilSysSnapshot sys;
        hil_zero_sys(&sys);
        if (ops->read_sys) {
            ops->read_sys(&sys, ops->ctx);
        }
        if (ring && hil_ensure_perf_ring_init(ring)) {
            ring->t_now_us = (uint32_t)(t_us & 0xFFFFFFFFULL);
        }
        res[0] = (uint32_t)(t_us & 0xFFFFFFFFULL);
        res[1] = (uint32_t)(t_us >> 32);
        res[2] = sys.lcdc1_hits;
        res[3] = ((sys.card_storing & 0xFFu) << 24) |
                 ((sys.af_status & 0xFFu) << 16) |
                 ((sys.ui_mode & 0xFFu) << 8) |
                 (sys.sys_mode & 0xFFu);
        res[4] = sys.last_scr_no;
        res[5] = ring ? ring->seq : 0u;
        res[6] = sys.tmr7_reload;
        break;
    }

    case PRO_HIL_OP_SET_MOVIE_MODE: {
        if (arg0 > PRO_HIL_MOVIE_QUERY) {
            status = PRO_HIL_ERR_BAD_ARG;
            break;
        }
        if (!ops->set_movie_mode) {
            status = PRO_HIL_ERR_NO_CALLBACK;
            break;
        }
        uint32_t mres[4] = { 0u, 0u, 0u, 0u };
        status = ops->set_movie_mode(arg0, mres, ops->ctx);
        res[0] = mres[0];
        res[1] = mres[1];
        res[2] = mres[2];
        res[3] = mres[3];
        break;
    }

    case PRO_HIL_OP_IMX461_DUMP: {
        if ((arg2 & ~(PRO_HIL_IMX461_FLAG_SHADOW | PRO_HIL_IMX461_FLAG_TBL255)) != 0u) {
            status = PRO_HIL_ERR_BAD_ARG;
            break;
        }
        if ((arg2 & PRO_HIL_IMX461_FLAG_TBL255) != 0u) {
            if (arg0 >= PRO_HIL_FW_IMX461_TBL0_COUNT) {
                status = PRO_HIL_ERR_BAD_ARG;
                break;
            }
        } else if (arg0 > 0x0FFFu) {
            status = PRO_HIL_ERR_BAD_ARG;
            break;
        }
        uint32_t count = arg1;
        if (count == 0u) {
            count = 1u;
        } else if (count > PRO_HIL_IMX461_MAX_COUNT) {
            count = PRO_HIL_IMX461_MAX_COUNT;
        }
        if (!ops->imx461_dump) {
            status = PRO_HIL_ERR_NO_CALLBACK;
            break;
        }
        status = ops->imx461_dump(arg0, count, arg2, res, ops->ctx);
        break;
    }

    default:
        status = PRO_HIL_ERR_BAD_OP;
        break;
    }

    for (uint32_t i = 0u; i < 7u; i++) {
        mb->res[i] = res[i];
    }
    mb->status = status;
    hil_dmb_sy();
    __atomic_store_n(&mb->seq_ack, seq_req, __ATOMIC_RELEASE);
    hil_dsb_sy();
    if (ops->clean_dcache_line) {
        ops->clean_dcache_line(mb, ops->ctx);
        if (ring) {
            ops->clean_dcache_line(ring, ops->ctx);
        }
    } else {
        hil_dccmvac_range(mb, (uint32_t)sizeof(*mb));
        if (ring) {
            hil_dccmvac_range(ring, (uint32_t)sizeof(*ring));
        }
    }

    hil_release_lock();
    return 1u;
}

PRO_HIL_NO_NEON
uint64_t gfx_pro_hil_tmr7_to_us(uint32_t t0, uint32_t t1, uint32_t tmr7_cur, uint32_t reload) {
    /* Verified 2.13 54 MHz timer ch 7 (0x012B71DC..0x012B71F4 / 0x0005A7BC / 0x0005A8D8):
     *   0xFFF3C348 is a DOWN-COUNTER (counts reload -> 0 every 10,000 us).
     *   Elapsed counts within the 10 ms tick = (reload - tmr7_cur). */
    uint32_t sub_us = 0u;
    if (t0 == t1) {
        uint32_t elapsed_cnt = (tmr7_cur <= reload) ? (reload - tmr7_cur) : 0u;
        if (reload == PRO_HIL_HW_TMR7_54MHZ_RELOAD) {
            sub_us = elapsed_cnt / 54u; /* Exact Cortex-A7 HW udiv, 0 div64! */
        } else if (reload >= 9999u && reload != 0xFFFFFFFFu) {
            uint32_t per_us = (reload + 1u) / 10000u;
            if (per_us != 0u) {
                sub_us = elapsed_cnt / per_us;
            }
        }
        if (sub_us > 9999u) {
            sub_us = 9999u;
        }
    }
    return ((uint64_t)t1 * 10000ULL) + (uint64_t)sub_us;
}

/* =========================================================================
 * 4. Hardware-Direct GFX100S 2.13 Callbacks (ARMv7 Only)
 * ========================================================================= */

#if defined(__arm__) && !defined(PRO_HIL_HOST_TEST)

PRO_HIL_NO_NEON
uint64_t gfx_pro_hil_hw_now_us(void) {
    /* Double-read 0x0005C104 around down-counter 0xFFF3C348 so rollover never tears. */
    uint32_t reload = *(volatile uint32_t *)(uintptr_t)PRO_HIL_HW_TMR7_RELOAD_ADDR;
    uint32_t t0, sub, t1;
    uint32_t tries = 0u;
    do {
        t0  = *(volatile uint32_t *)(uintptr_t)PRO_HIL_HW_TICK10MS_ADDR;
        sub = *(volatile uint32_t *)(uintptr_t)PRO_HIL_HW_TMR7_CUR_ADDR;
        t1  = *(volatile uint32_t *)(uintptr_t)PRO_HIL_HW_TICK10MS_ADDR;
        tries += 1u;
    } while (t0 != t1 && tries < 8u);

    return gfx_pro_hil_tmr7_to_us(t0, t1, sub, reload);
}

PRO_HIL_NO_NEON
static void hw_key_post(uint32_t phys_key, uint32_t pressed, void *ctx) {
    (void)ctx;
    typedef void (*StockKeyPostFn)(uint32_t, uint32_t);
    StockKeyPostFn fn = (StockKeyPostFn)(uintptr_t)PRO_HIL_FW_KEY_POST_ADDR;
    fn(phys_key, pressed);
}

PRO_HIL_NO_NEON
static int32_t hw_tp_post(const uint32_t ev56[14], void *ctx) {
    (void)ctx;
    typedef int32_t (*StockTpPostFn)(const uint32_t *);
    StockTpPostFn fn = (StockTpPostFn)(uintptr_t)PRO_HIL_FW_TP_POST_ADDR;
    return fn(ev56);
}

PRO_HIL_NO_NEON
static uint32_t hw_sync_icache(uint32_t *out_hook_count, void *ctx) {
    (void)ctx;
    volatile uint32_t *sync_mb = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_SYNC_MAILBOX_ADDR;
    uint32_t hook_cnt = 0u;
    if (sync_mb[0] == PRO_HIL_FW_SYNC_MAGIC && sync_mb[1] >= 1u && sync_mb[1] <= 32u) {
        hook_cnt = sync_mb[1];
    }
    if (out_hook_count) {
        *out_hook_count = hook_cnt;
    }
    typedef void (*SyncCbFn)(void);
    SyncCbFn cb = (SyncCbFn)(uintptr_t)PRO_HIL_FW_SYNC_ICACHE_ADDR;
    cb();
    return 1u;
}

PRO_HIL_NO_NEON
static void hw_read_sys(ProHilSysSnapshot *out, void *ctx) {
    (void)ctx;
    uint32_t cpacr = 0u;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(cpacr));
    uint32_t mvfr0 = 0xDEAD0000u;
    uint32_t mvfr1 = 0xDEAD0000u;
    /* ARMv7-A PL1 check: accept only 0b01 or 0b11 for BOTH CP10 & CP11 (reject reserved 0b10!) */
    if (((cpacr >> 20u) & 1u) != 0u && ((cpacr >> 22u) & 1u) != 0u) {
        __asm__ volatile("vmrs %0, mvfr0" : "=r"(mvfr0));
        __asm__ volatile("vmrs %0, mvfr1" : "=r"(mvfr1));
    }
    out->mvfr0        = mvfr0;
    out->mvfr1        = mvfr1;
    out->ui_mode      = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_UI_MODE_ADDR;
    out->sys_mode     = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_SYS_MODE_ADDR;
    out->last_scr_no  = *(volatile uint16_t *)(uintptr_t)PRO_HIL_FW_LAST_SCR_NO_ADDR;
    out->menu_tbl     = *(volatile uint32_t *)(uintptr_t)PRO_HIL_FW_MENU_TBL_ADDR;
    out->menu_cur_idx = *(volatile uint32_t *)(uintptr_t)PRO_HIL_FW_MENU_CUR_IDX_ADDR;
    out->af_status    = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_AF_STATUS_ADDR;
    uint32_t c0       = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_CARD_STORING_0;
    uint32_t c1       = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_CARD_STORING_1;
    out->card_storing = (c0 != 0u || c1 != 0u) ? 1u : 0u;
    out->tmr7_reload  = *(volatile uint32_t *)(uintptr_t)PRO_HIL_HW_TMR7_RELOAD_ADDR;
    volatile uint32_t *prot = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_TELEM_PROT_ADDR;
    out->lcdc1_hits   = (prot[0] == PRO_HIL_FW_TELEM_PROT_MAGIC) ? prot[1] : 0u;
}

PRO_HIL_NO_NEON
static void hw_read_fb(ProHilFbSnapshot *out, void *ctx) {
    (void)ctx;
    volatile uint32_t *prot = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_TELEM_PROT_ADDR;
    uint32_t pic_lo = 0u, w = 0u, h = 0u, stride = 0u, layer_en = 0u;
    uint32_t got_prot = 0u;

    for (uint32_t tries = 0u; tries < 8u; tries++) {
        uint32_t s0 = prot[15];
        if ((s0 & 1u) != 0u) {
            continue;
        }
        hil_dmb_sy();
        uint32_t mag = prot[0];
        layer_en = prot[3];
        pic_lo   = prot[5];
        stride   = prot[6];
        w        = prot[7];
        h        = prot[8];
        hil_dmb_sy();
        if (prot[15] == s0 && mag == PRO_HIL_FW_TELEM_PROT_MAGIC) {
            got_prot = 1u;
            break;
        }
    }

    volatile uint32_t *lcdc1 = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_LCDC1_BASE;
    if (!got_prot || (layer_en == 0u && pic_lo == 0u)) {
        layer_en = lcdc1[0x08u / 4u];
        pic_lo   = lcdc1[0x44u / 4u];
        stride   = lcdc1[0x50u / 4u] & 0xFFFu;
        uint32_t psize = lcdc1[0x54u / 4u];
        w        = psize & 0xFFFFu;
        h        = (psize >> 16) & 0xFFFFu;
    }
    uint32_t yuv_lo    = 0u;
    uint32_t vid_pitch = 0u;
    uint32_t yuv_size  = 0u;
    /* Guard LCDC1 Video-layer MMIO reads behind bit 4 enable (avoid clock-gated reads). */
    if ((layer_en & 0x10u) != 0u) {
        yuv_lo    = lcdc1[0x168u / 4u];
        vid_pitch = lcdc1[0x16Cu / 4u] & 0xFFFu; /* 8 B/unit per XP4 LCDC spec */
        yuv_size  = lcdc1[0x170u / 4u];
    }

    out->pic_lo    = pic_lo;
    out->width     = w;
    out->height    = h;
    out->stride_px = stride;
    out->yuv_lo    = yuv_lo;
    out->yuv_w     = yuv_size & 0xFFFFu;
    out->yuv_h     = (yuv_size >> 16) & 0xFFFFu;
    /* layer_en uses only bits {4,8,12,16} (0x11110); pack 12-bit vid_pitch into [31:20]. */
    out->layer_en  = (layer_en & 0x000FFFFFu) | (vid_pitch << 20);
}

PRO_HIL_NO_NEON
static uint64_t hw_now_us_cb(void *ctx) {
    (void)ctx;
    return gfx_pro_hil_hw_now_us();
}

PRO_HIL_NO_NEON
static void hw_clean_region(void *addr, void *ctx) {
    (void)ctx;
    /* Clean 192 B if ring, 64 B if mailbox */
    uint32_t bytes = ((uintptr_t)addr == PRO_PERF_RING_ADDR)
                     ? (uint32_t)sizeof(ProPerfRing)
                     : (uint32_t)sizeof(ProHilMailbox);
    hil_dccmvac_range(addr, bytes);
}

PRO_HIL_NO_NEON
static uint32_t hw_set_movie_mode(uint32_t mode, uint32_t res[4], void *ctx) {
    (void)ctx;
    volatile uint32_t *r31_fn  = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_SW_ROW31_FN;
    volatile uint32_t *r31_exp = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_SW_ROW31_EXP;
    volatile uint32_t *r32_fn  = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_SW_ROW32_FN;
    volatile uint32_t *r32_exp = (volatile uint32_t *)(uintptr_t)PRO_HIL_FW_SW_ROW32_EXP;

    /* 100% RW RAM data override (#399): 0 code hooks, 0 I-cache sync, 0 scanner fight! */
    if (mode == PRO_HIL_MOVIE_MOVIE) {
        /* Deactivate STILL first -> dmb sy -> activate MOVIE (mutex_grp 3 invariant) */
        *r32_exp = 1u;
        *r32_fn  = PRO_HIL_FW_SW_RET0_FN;
        hil_dmb_sy();
        *r31_fn  = PRO_HIL_FW_SW_RET0_FN;
        *r31_exp = 0u;
        hil_dsb_sy();
#if defined(__arm__)
        if (pro_format_vid_ee_sync != (uint32_t (*)(void))0) {
            (void)pro_format_vid_ee_sync();
        }
#endif
    } else if (mode == PRO_HIL_MOVIE_STILL) {
        /* Deactivate MOVIE first -> dmb sy -> activate STILL */
        *r31_exp = 1u;
        *r31_fn  = PRO_HIL_FW_SW_RET0_FN;
        hil_dmb_sy();
        *r32_fn  = PRO_HIL_FW_SW_RET0_FN;
        *r32_exp = 0u;
        hil_dsb_sy();
#if defined(__arm__)
        if (pro_format_vid_ee_restore != (uint32_t (*)(void))0) {
            (void)pro_format_vid_ee_restore();
        }
#endif
    } else if (mode == PRO_HIL_MOVIE_RESTORE) {
        *r31_fn  = PRO_HIL_FW_SW_ROW31_STOCK;
        *r31_exp = 1u;
        *r32_fn  = PRO_HIL_FW_SW_ROW32_STOCK;
        *r32_exp = 1u;
        hil_dsb_sy();
#if defined(__arm__)
        if (pro_format_vid_ee_restore != (uint32_t (*)(void))0) {
            (void)pro_format_vid_ee_restore();
        }
#endif
    }

    uint32_t r31_st = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_SW_ROW31_ST;
    uint32_t r32_st = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_SW_ROW32_ST;
    uint32_t mv_bit = ((*(volatile uint32_t *)(uintptr_t)PRO_HIL_FW_MOVIE_SW_WORD) &
                       PRO_HIL_FW_MOVIE_SW_BIT) ? 1u : 0u;
    uint32_t ui_m   = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_UI_MODE_ADDR;
    uint32_t sys_m  = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_SYS_MODE_ADDR;
    uint32_t scr    = *(volatile uint16_t *)(uintptr_t)PRO_HIL_FW_LAST_SCR_NO_ADDR;
    uint32_t rc04   = *(volatile uint32_t *)(uintptr_t)PRO_HIL_FW_RECCONT_04;

    res[0] = ((r31_st & 0xFFu) << 16) | ((r32_st & 0xFFu) << 8) | mv_bit;
    res[1] = ((scr & 0xFFFFu) << 16) | ((ui_m & 0xFFu) << 8) | (sys_m & 0xFFu);
    res[2] = rc04;
    res[3] = mode;
    return PRO_HIL_OK;
}

/* Slot-local 64 B IMX461 dump buffer (0-byte .pro_shared_state shift!). */
static uint8_t g_pro_imx461_dump_buf[PRO_HIL_IMX461_MAX_COUNT]
    __attribute__((aligned(64)));

PRO_HIL_NO_NEON
static uint32_t hil_is_exception_mode(void) {
    uint32_t cpsr = 0u;
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
    uint32_t mode = cpsr & 0x1Fu;
    /* Reject FIQ (0x11), IRQ (0x12), ABT (0x17), UND (0x1B) for live SPI4 reads. */
    return (mode == 0x11u || mode == 0x12u || mode == 0x17u || mode == 0x1Bu) ? 1u : 0u;
}

typedef struct {
    uint32_t reg;
    uint8_t  data[8];
} Imx461ReadReq;

PRO_HIL_NO_NEON
static uint32_t hw_imx461_read_pure_ro(uint32_t reg, uint8_t *out_val) {
    typedef int32_t (*spi4_read_fn)(Imx461ReadReq *req);
    typedef void    (*spi4_flush_fn)(void);
    spi4_read_fn  spi4_read  = (spi4_read_fn)(uintptr_t)PRO_HIL_FW_IMX461_SPI4_READ_FN;
    spi4_flush_fn spi4_flush = (spi4_flush_fn)(uintptr_t)PRO_HIL_FW_IMX461_SPI4_FLUSH_FN;

    for (uint32_t retry = 0u; retry < 3u; retry++) {
        Imx461ReadReq req;
        req.reg = reg;
        for (uint32_t b = 0u; b < 8u; b++) {
            req.data[b] = 0u;
        }
        int32_t rc = spi4_read(&req);
        if (rc == 0) {
            spi4_flush();
            *out_val = req.data[0];
            return PRO_HIL_OK;
        }
        /* Brief backoff if SPI4 was busy (0x81) during a live-view VD burst. */
        for (volatile uint32_t d = 0u; d < 200u; d++) {
        }
    }
    return PRO_HIL_ERR_BUSY;
}

PRO_HIL_NO_NEON
static uint32_t hw_imx461_dump(uint32_t start, uint32_t count, uint32_t flags,
                               uint32_t res[7], void *ctx) {
    (void)ctx;

    uint32_t n = 0u;
    if ((flags & PRO_HIL_IMX461_FLAG_SHADOW) != 0u) {
        /* Instant, lock-free live shadow RAM snapshot (0 SPI4 traffic). */
        uint32_t avail = 0x1000u - start;
        n = (count < avail) ? count : avail;
        const volatile uint8_t *sh = (const volatile uint8_t *)(uintptr_t)PRO_HIL_FW_IMX461_SHADOW_ADDR;
        for (uint32_t i = 0u; i < n; i++) {
            g_pro_imx461_dump_buf[i] = sh[start + i];
        }
    } else {
        /* Pure read-only SPI4 cmd 0x82 (0 writes to 0x004F!): task context ONLY! */
        if (hil_is_exception_mode()) {
            return PRO_HIL_ERR_BUSY;
        }
        if ((flags & PRO_HIL_IMX461_FLAG_TBL255) != 0u) {
            uint32_t avail = PRO_HIL_FW_IMX461_TBL0_COUNT - start;
            n = (count < avail) ? count : avail;
            const volatile uint32_t *tbl0 = (const volatile uint32_t *)(uintptr_t)PRO_HIL_FW_IMX461_TBL0_ADDR;
            for (uint32_t i = 0u; i < n; i++) {
                uint32_t reg = tbl0[(start + i) * 2u];
                uint8_t val = 0u;
                uint32_t rc = hw_imx461_read_pure_ro(reg, &val);
                if (rc != PRO_HIL_OK) {
                    return rc;
                }
                g_pro_imx461_dump_buf[i] = val;
            }
        } else {
            uint32_t avail = 0x1000u - start;
            n = (count < avail) ? count : avail;
            for (uint32_t i = 0u; i < n; i++) {
                uint8_t val = 0u;
                uint32_t rc = hw_imx461_read_pure_ro(start + i, &val);
                if (rc != PRO_HIL_OK) {
                    return rc;
                }
                g_pro_imx461_dump_buf[i] = val;
            }
        }
    }

    for (uint32_t i = n; i < PRO_HIL_IMX461_MAX_COUNT; i++) {
        g_pro_imx461_dump_buf[i] = 0u;
    }
    hil_dsb_sy();
    hil_dccmvac_range(g_pro_imx461_dump_buf, PRO_HIL_IMX461_MAX_COUNT);
    hil_dsb_sy();

    res[0] = n;
    res[1] = (uint32_t)(uintptr_t)g_pro_imx461_dump_buf;
    res[2] = (flags << 16) | (start & 0xFFFFu);
    if (n <= 16u) {
        for (uint32_t w = 0u; w < 4u; w++) {
            uint32_t base = w * 4u;
            res[3u + w] = ((uint32_t)g_pro_imx461_dump_buf[base + 0u])       |
                          ((uint32_t)g_pro_imx461_dump_buf[base + 1u] << 8)  |
                          ((uint32_t)g_pro_imx461_dump_buf[base + 2u] << 16) |
                          ((uint32_t)g_pro_imx461_dump_buf[base + 3u] << 24);
        }
    }
    return PRO_HIL_OK;
}

static const ProHilOps kHwHilOps = {
    hw_key_post,
    hw_tp_post,
    hw_sync_icache,
    hw_read_sys,
    hw_read_fb,
    hw_now_us_cb,
    hw_clean_region,
    (void *)0,
    hw_set_movie_mode,
    hw_imx461_dump
};

PRO_HIL_NO_NEON
void gfx_pro_hil_obs_tick(void) {
    /* ZERO-LOCK, ISR-safe fast path: read 4 RAM bytes/halfword; touch Timer 7 ONLY on change! */
    uint32_t scr  = *(volatile uint16_t *)(uintptr_t)PRO_HIL_FW_LAST_SCR_NO_ADDR;
    uint32_t af   = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_AF_STATUS_ADDR;
    uint32_t c0   = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_CARD_STORING_0;
    uint32_t c1   = *(volatile uint8_t  *)(uintptr_t)PRO_HIL_FW_CARD_STORING_1;
    uint32_t card = (c0 != 0u || c1 != 0u) ? 1u : 0u;

    if (s_isr_inited &&
        scr == s_isr_prev_scr &&
        af == s_isr_prev_af &&
        card == s_isr_prev_card) {
        return;
    }
    uint32_t now_us = (uint32_t)gfx_pro_hil_hw_now_us();
    ProPerfRing *ring = (ProPerfRing *)(uintptr_t)PRO_PERF_RING_ADDR;
    (void)gfx_pro_hil_obs_step(ring, now_us, scr, af, card);
}

PRO_HIL_NO_NEON
uint32_t gfx_pro_hil_poll_or_exec(void) {
    ProHilMailbox *mb = (ProHilMailbox *)(uintptr_t)PRO_HIL_MAILBOX_ADDR;
    ProPerfRing *ring = (ProPerfRing *)(uintptr_t)PRO_PERF_RING_ADDR;
    (void)gfx_pro_hil_service_with_ops(mb, ring, &kHwHilOps);
    /* Stock FF80 borrowed_query forwarder (0x021b2864: cmp r0, #0) requires r0 == 0 for Success! */
    return 0u;
}

#else

PRO_HIL_NO_NEON
uint64_t gfx_pro_hil_hw_now_us(void) {
    return 0ULL;
}

PRO_HIL_NO_NEON
void gfx_pro_hil_obs_tick(void) {
}

PRO_HIL_NO_NEON
uint32_t gfx_pro_hil_poll_or_exec(void) {
    return 0u;
}

#endif

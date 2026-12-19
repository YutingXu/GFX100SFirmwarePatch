#include "pro_shutter_lag_accel.h"
#include "pro_ab_slots.h"

#ifdef __arm__
#define PRO_SHUTTER_NO_NEON __attribute__((target("no-neon,no-d32")))
#else
#define PRO_SHUTTER_NO_NEON
#endif

#define GFX_PRO_S2_DEFAULT_TIMEOUT_US 500000u /* 500 ms safety ceiling */
#define GFX_PRO_SHUTTER_RAIL_TTL_US   2000000u /* 2 s freshness TTL without S1 hold */
#define GFX_PRO_IMX461_REG_STANDBY    0x0000u
#define GFX_PRO_IMX461_ACTIVE_VAL     0x04u

/* Small freestanding helpers (zero libc / memcpy / memset UND dependencies) */
PRO_SHUTTER_NO_NEON
static void zero_u32_words(uint32_t *dst, uint32_t count) {
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        dst[i] = 0u;
    }
}

PRO_SHUTTER_NO_NEON
static void copy_pkt8(uint8_t *dst, const uint8_t *src) {
    uint32_t i;
    if (dst == src) {
        return;
    }
    for (i = 0u; i < 8u; ++i) {
        dst[i] = src[i];
    }
}

/* =========================================================================
 * 1. S1 Pre-Energize Shutter Rail (GPIO 44, SMP / Cross-Task Atomic Safe)
 * ========================================================================= */

PRO_SHUTTER_NO_NEON
static uint32_t rail_lock_acquire(GfxProShutterRailState *st) {
    uint32_t expected;
    uint32_t tries;
    for (tries = 0u; tries < 256u; ++tries) {
        expected = 0u;
        if (__atomic_compare_exchange_n(&st->lock_word, &expected, 1u,
                                        1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return 1u;
        }
    }
    return 0u;
}

PRO_SHUTTER_NO_NEON
static void rail_lock_release(GfxProShutterRailState *st) {
    __atomic_store_n(&st->lock_word, 0u, __ATOMIC_RELEASE);
}

PRO_SHUTTER_NO_NEON
void gfx_pro_rail_init(GfxProShutterRailState *st) {
    if (!st) {
        return;
    }
    __atomic_store_n(&st->energized, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&st->s1_held, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&st->s2_hold, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&st->energize_ts_us, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&st->release_ts_us, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&st->lock_word, 0u, __ATOMIC_RELEASE);
    st->fast_skip_count = 0u;
    st->partial_sleep_count = 0u;
    st->cold_sleep_count = 0u;
    st->total_us_saved = 0u;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_rail_on_s1_press(GfxProShutterRailState *st,
                                  const GfxProRailOps *ops,
                                  uint32_t shutter_mode) {
    uint32_t now;
    uint32_t ret;
    uint32_t locked;
    if (!st || !ops || !ops->gpio_write || !ops->now_us) {
        return 0u;
    }
    locked = rail_lock_acquire(st);
    if (!locked) {
        return 0u;
    }
    __atomic_store_n(&st->s1_held, 1u, __ATOMIC_RELEASE);
    /* Electronic shutter never uses the focal-plane solenoid rail. */
    if (shutter_mode == GFX_PRO_SHUTTER_ES) {
        ret = __atomic_load_n(&st->energized, __ATOMIC_ACQUIRE);
        rail_lock_release(st);
        return ret;
    }
    if (__atomic_load_n(&st->energized, __ATOMIC_ACQUIRE) == 0u) {
        ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 1u, ops->ctx);
        /* Sample rising-edge timestamp AFTER gpio_write completes so settle >= 5000 us. */
        now = ops->now_us(ops->ctx);
        __atomic_store_n(&st->energize_ts_us, now, __ATOMIC_RELAXED);
        __atomic_store_n(&st->energized, 1u, __ATOMIC_RELEASE);
    }
    rail_lock_release(st);
    return 1u;
}

PRO_SHUTTER_NO_NEON
void gfx_pro_rail_on_s1_release(GfxProShutterRailState *st,
                                const GfxProRailOps *ops) {
    uint32_t locked;
    if (!st || !ops || !ops->now_us) {
        return;
    }
    locked = rail_lock_acquire(st);
    if (!locked) {
        return;
    }
    __atomic_store_n(&st->release_ts_us, ops->now_us(ops->ctx), __ATOMIC_RELAXED);
    __atomic_store_n(&st->s1_held, 0u, __ATOMIC_RELEASE);
    rail_lock_release(st);
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_rail_tick(GfxProShutterRailState *st,
                           const GfxProRailOps *ops) {
    uint32_t now;
    uint32_t idle_elapsed;
    uint32_t locked;
    uint32_t turned_off = 0u;
    if (!st || !ops || !ops->gpio_write || !ops->now_us) {
        return 0u;
    }
    locked = rail_lock_acquire(st);
    if (!locked) {
        return 0u; /* Another task is actively mutating rail state — defer to next tick */
    }
    /* NEVER drop GPIO 44 while S1 is held OR an S2 exposure overlap owns the rail! */
    if (__atomic_load_n(&st->energized, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&st->s1_held, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&st->s2_hold, __ATOMIC_ACQUIRE) == 0u) {
        now = ops->now_us(ops->ctx);
        idle_elapsed = (uint32_t)(now - __atomic_load_n(&st->release_ts_us, __ATOMIC_ACQUIRE));
        if (idle_elapsed >= GFX_PRO_SHUTTER_RAIL_IDLE_OFF_US) {
            ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 0u, ops->ctx);
            __atomic_store_n(&st->energized, 0u, __ATOMIC_RELEASE);
            turned_off = 1u;
        }
    }
    rail_lock_release(st);
    return turned_off;
}

PRO_SHUTTER_NO_NEON
static uint32_t rail_ensure_ready_ex(GfxProShutterRailState *st,
                                     const GfxProRailOps *ops,
                                     uint32_t shutter_mode,
                                     uint32_t pre_asserted,
                                     uint32_t cached_now_us) {
    uint32_t now;
    uint32_t elapsed;
    uint32_t rem;
    uint32_t locked;
    uint32_t was_energized;
    uint32_t s1_held;
    uint32_t en_ts;

    if (!st || !ops || !ops->gpio_write || !ops->usleep_us || !ops->now_us) {
        return 0u;
    }
    if (shutter_mode == GFX_PRO_SHUTTER_ES) {
        return 0u;
    }

    locked = rail_lock_acquire(st);
    if (!locked) {
        /* Contended lock: conservatively ensure GPIO 44 HIGH + full 5000 us settle
         * without clobbering the lock holder's energized/timestamp fields. */
        if (!pre_asserted) {
            ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 1u, ops->ctx);
        }
        ops->usleep_us(GFX_PRO_SHUTTER_RAIL_SETTLE_US, ops->ctx);
        __atomic_fetch_add(&st->cold_sleep_count, 1u, __ATOMIC_RELAXED);
        return GFX_PRO_SHUTTER_RAIL_SETTLE_US;
    }
    was_energized = __atomic_load_n(&st->energized, __ATOMIC_ACQUIRE);
    if (!was_energized) {
        if (!pre_asserted) {
            ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 1u, ops->ctx);
        }
        /* Sample rising-edge timestamp AFTER gpio_write completes so settle >= 5000 us. */
        now = cached_now_us ? cached_now_us : ops->now_us(ops->ctx);
        __atomic_store_n(&st->energize_ts_us, now, __ATOMIC_RELAXED);
        __atomic_store_n(&st->release_ts_us, now, __ATOMIC_RELAXED);
        __atomic_store_n(&st->energized, 1u, __ATOMIC_RELEASE);
        rail_lock_release(st);
        ops->usleep_us(GFX_PRO_SHUTTER_RAIL_SETTLE_US, ops->ctx);
        __atomic_fetch_add(&st->cold_sleep_count, 1u, __ATOMIC_RELAXED);
        return GFX_PRO_SHUTTER_RAIL_SETTLE_US;
    }
    now = cached_now_us ? cached_now_us : ops->now_us(ops->ctx);
    en_ts = __atomic_load_n(&st->energize_ts_us, __ATOMIC_ACQUIRE);
    s1_held = __atomic_load_n(&st->s1_held, __ATOMIC_ACQUIRE);

    /* Unsigned subtraction handles 32-bit microsecond timer wraparound safely. */
    elapsed = (uint32_t)(now - en_ts);
    if (s1_held == 0u && elapsed >= GFX_PRO_SHUTTER_RAIL_TTL_US) {
        /* Stale latch (>2 s idle without S1 held): re-timestamp and run full 5 ms settle
         * so another sleep/lens power-off path can never cause us to skip settling. */
        if (!pre_asserted) {
            ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 1u, ops->ctx);
        }
        __atomic_store_n(&st->energize_ts_us, now, __ATOMIC_RELAXED);
        __atomic_store_n(&st->release_ts_us, now, __ATOMIC_RELAXED);
        rail_lock_release(st);
        ops->usleep_us(GFX_PRO_SHUTTER_RAIL_SETTLE_US, ops->ctx);
        __atomic_fetch_add(&st->cold_sleep_count, 1u, __ATOMIC_RELAXED);
        return GFX_PRO_SHUTTER_RAIL_SETTLE_US;
    }
    rail_lock_release(st);

    if (elapsed >= GFX_PRO_SHUTTER_RAIL_SETTLE_US) {
        __atomic_fetch_add(&st->fast_skip_count, 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&st->total_us_saved, GFX_PRO_SHUTTER_RAIL_SETTLE_US, __ATOMIC_RELAXED);
        return 0u;
    }

    rem = GFX_PRO_SHUTTER_RAIL_SETTLE_US - elapsed;
    ops->usleep_us(rem, ops->ctx);
    __atomic_fetch_add(&st->partial_sleep_count, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&st->total_us_saved, elapsed, __ATOMIC_RELAXED);
    return rem;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_rail_ensure_ready(GfxProShutterRailState *st,
                                   const GfxProRailOps *ops,
                                   uint32_t shutter_mode) {
    return rail_ensure_ready_ex(st, ops, shutter_mode, 0u, 0u);
}

PRO_SHUTTER_NO_NEON
static uint32_t rail_power_off_ex(GfxProShutterRailState *st,
                                  const GfxProRailOps *ops) {
    uint32_t locked;
    uint32_t drove = 0u;
    if (!st || !ops || !ops->gpio_write) {
        return 0u;
    }
    locked = rail_lock_acquire(st);
    if (!locked) {
        return 2u; /* Contended: do not mutate shared state or drive GPIO 44 unlocked */
    }
    if (__atomic_load_n(&st->energized, __ATOMIC_ACQUIRE) != 0u) {
        ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 0u, ops->ctx);
        __atomic_store_n(&st->energized, 0u, __ATOMIC_RELEASE);
        drove = 1u;
    }
    __atomic_store_n(&st->s1_held, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&st->s2_hold, 0u, __ATOMIC_RELEASE);
    rail_lock_release(st);
    return drove;
}

PRO_SHUTTER_NO_NEON
void gfx_pro_rail_power_off(GfxProShutterRailState *st,
                            const GfxProRailOps *ops) {
    (void)rail_power_off_ex(st, ops);
}

/* =========================================================================
 * 2. S2 Concurrent Overlap Coordinator
 * ========================================================================= */

PRO_SHUTTER_NO_NEON
void gfx_pro_s2_init(GfxProS2Coordinator *coord) {
    if (!coord) {
        return;
    }
    __atomic_store_n(&coord->active, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->required_mask, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->completed_mask, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->failed_mask, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->aborted, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->vd_target_count, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->vd_seen_count, 0u, __ATOMIC_RELAXED);
    coord->start_ts_us = 0u;
    coord->timeout_us = GFX_PRO_S2_DEFAULT_TIMEOUT_US;
    coord->shutter_mode = GFX_PRO_SHUTTER_MS;
    coord->shots_completed = 0u;
    coord->shots_aborted = 0u;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_s2_required_vd_count(const GfxProS2ShotConfig *cfg) {
    if (!cfg) {
        return 2u;
    }
    /* HARDWARE SAFETY INVARIANT:
     * Disassembly of 0x024db9b8..0x024dba38 proves VD #2 (0x024dba38) is
     * IMX461's mandatory post-mode-change optical-black / SLVS-EC
     * settle frame. NEVER skip VD #2 when switching readout modes!
     * Only when same_sensor_mode != 0 (no IMX461 mode switch) is 1 VD safe. */
    if (cfg->same_sensor_mode != 0u &&
        cfg->vd_policy == GFX_PRO_VD_SINGLE_SAME_MODE_ONLY) {
        return 1u;
    }
    return 2u;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_s2_begin_overlap(GfxProS2Coordinator *coord,
                                  GfxProShutterRailState *rail,
                                  const GfxProRailOps *rail_ops,
                                  const GfxProS2LaunchOps *s2_ops,
                                  const GfxProS2ShotConfig *cfg) {
    uint32_t req = 0u;
    uint32_t done = 0u;
    uint32_t vd_needed;
    uint32_t now;

    if (!coord || !s2_ops || !s2_ops->now_us || !cfg) {
        return GFX_PRO_S2_ERR_INVALID;
    }
    /* Reject double-launch while an active shot owns the coordinator. */
    if (__atomic_load_n(&coord->active, __ATOMIC_ACQUIRE) != 0u) {
        return GFX_PRO_S2_ERR_INVALID;
    }

    vd_needed = gfx_pro_s2_required_vd_count(cfg);
    now = s2_ops->now_us(s2_ops->ctx);

    /* Determine required concurrent stages */
    if (cfg->lens_needs_stop != 0u) {
        req |= GFX_PRO_S2_STAGE_LENS;
    }
    if (cfg->ibis_enabled != 0u && cfg->ibis_already_ready == 0u) {
        /* Shooting-Only IBIS needs async SPI2 BIS_BO_S wakeup; Continuous IS
         * ([0x01be6480+0x14] != 0) & IBIS Off take 0 ms (verified @ 0x012393c0). */
        req |= GFX_PRO_S2_STAGE_IBIS;
    }
    req |= GFX_PRO_S2_STAGE_VD;
    uint32_t cold_energized_here = 0u;
    if (cfg->shutter_mode != GFX_PRO_SHUTTER_ES) {
        req |= GFX_PRO_S2_STAGE_RAIL;
        if (rail && rail_ops && rail_ops->gpio_write && rail_ops->now_us) {
            uint32_t rlocked = rail_lock_acquire(rail);
            if (rlocked) {
                uint32_t rnow = rail_ops->now_us(rail_ops->ctx);
                /* Acquire s2_hold BEFORE energizing so 25 ms rail_tick can NEVER drop GPIO 44 mid-shot! */
                __atomic_store_n(&rail->s2_hold, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&rail->release_ts_us, rnow, __ATOMIC_RELAXED);
                if (__atomic_load_n(&rail->energized, __ATOMIC_ACQUIRE) == 0u) {
                    /* Cold mash without S1 pre-energize: energize GPIO 44 NOW at
                     * S2 +0 ms so the 5000 us settle runs in parallel with Lens/VD! */
                    rail_ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 1u, rail_ops->ctx);
                    /* Sample rising-edge timestamp AFTER gpio_write completes so settle >= 5000 us. */
                    rnow = rail_ops->now_us(rail_ops->ctx);
                    __atomic_store_n(&rail->energize_ts_us, rnow, __ATOMIC_RELAXED);
                    __atomic_store_n(&rail->release_ts_us, rnow, __ATOMIC_RELAXED);
                    __atomic_store_n(&rail->energized, 1u, __ATOMIC_RELEASE);
                    cold_energized_here = 1u;
                } else {
                    uint32_t elapsed = (uint32_t)(rnow -
                                                  __atomic_load_n(&rail->energize_ts_us, __ATOMIC_ACQUIRE));
                    if (elapsed >= GFX_PRO_SHUTTER_RAIL_SETTLE_US) {
                        done |= GFX_PRO_S2_STAGE_RAIL;
                    }
                }
                rail_lock_release(rail);
            }
        }
    }

    coord->start_ts_us = now;
    coord->timeout_us = (cfg->timeout_us != 0u)
                            ? cfg->timeout_us
                            : GFX_PRO_S2_DEFAULT_TIMEOUT_US;
    coord->shutter_mode = cfg->shutter_mode;
    __atomic_store_n(&coord->vd_target_count, vd_needed, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->vd_seen_count, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->failed_mask, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->aborted, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->completed_mask, done, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->required_mask, req, __ATOMIC_RELAXED);
    __atomic_store_n(&coord->active, 1u, __ATOMIC_RELEASE);

    /* Launch all asynchronous stages concurrently at S2 +0 ms!
     * Order: Lens (SPI0) -> IBIS (SPI2) -> LV-VD / CCDTG_TRIG.
     * On any launch error, roll back coord->active and release rail s2_hold cleanly! */
    if ((req & GFX_PRO_S2_STAGE_LENS) != 0u) {
        if (!s2_ops->launch_lens_async ||
            s2_ops->launch_lens_async(s2_ops->ctx) != 0u) {
            gfx_pro_s2_signal_stage_failed(coord, GFX_PRO_S2_STAGE_LENS);
            goto launch_fail;
        }
    }
    if ((req & GFX_PRO_S2_STAGE_IBIS) != 0u) {
        if (!s2_ops->launch_ibis_async ||
            s2_ops->launch_ibis_async(s2_ops->ctx) != 0u) {
            gfx_pro_s2_signal_stage_failed(coord, GFX_PRO_S2_STAGE_IBIS);
            goto launch_fail;
        }
    }
    if ((req & GFX_PRO_S2_STAGE_VD) != 0u) {
        if (!s2_ops->launch_vd_async ||
            s2_ops->launch_vd_async(s2_ops->ctx) != 0u) {
            gfx_pro_s2_signal_stage_failed(coord, GFX_PRO_S2_STAGE_VD);
            goto launch_fail;
        }
    }

    return GFX_PRO_S2_OK;

launch_fail:
    __atomic_store_n(&coord->active, 0u, __ATOMIC_RELEASE);
    coord->shots_aborted += 1u;
    if (rail) {
        uint32_t rlocked = rail_lock_acquire(rail);
        if (rlocked) {
            __atomic_store_n(&rail->s2_hold, 0u, __ATOMIC_RELEASE);
            if (cold_energized_here && rail_ops && rail_ops->gpio_write &&
                __atomic_load_n(&rail->s1_held, __ATOMIC_ACQUIRE) == 0u) {
                rail_ops->gpio_write(GFX_PRO_SHUTTER_RAIL_GPIO, 0u, rail_ops->ctx);
                __atomic_store_n(&rail->energized, 0u, __ATOMIC_RELEASE);
            }
            rail_lock_release(rail);
        }
    }
    return GFX_PRO_S2_ERR_STAGE_FAIL;
}

PRO_SHUTTER_NO_NEON
void gfx_pro_s2_signal_stage_done(GfxProS2Coordinator *coord, uint32_t stage_bit) {
    if (!coord || __atomic_load_n(&coord->active, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    __atomic_fetch_or(&coord->completed_mask, stage_bit, __ATOMIC_ACQ_REL);
}

PRO_SHUTTER_NO_NEON
void gfx_pro_s2_signal_stage_failed(GfxProS2Coordinator *coord, uint32_t stage_bit) {
    if (!coord) {
        return;
    }
    __atomic_fetch_or(&coord->failed_mask, stage_bit, __ATOMIC_ACQ_REL);
}

PRO_SHUTTER_NO_NEON
void gfx_pro_s2_signal_vd_irq(GfxProS2Coordinator *coord) {
    uint32_t seen;
    uint32_t target;
    if (!coord || __atomic_load_n(&coord->active, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    seen = __atomic_add_fetch(&coord->vd_seen_count, 1u, __ATOMIC_ACQ_REL);
    target = __atomic_load_n(&coord->vd_target_count, __ATOMIC_ACQUIRE);
    if (seen >= target) {
        __atomic_fetch_or(&coord->completed_mask,
                          GFX_PRO_S2_STAGE_VD,
                          __ATOMIC_ACQ_REL);
    }
}

PRO_SHUTTER_NO_NEON
void gfx_pro_s2_request_abort(GfxProS2Coordinator *coord) {
    if (!coord) {
        return;
    }
    __atomic_store_n(&coord->aborted, 1u, __ATOMIC_RELEASE);
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_s2_can_fire_exposure(const GfxProS2Coordinator *coord) {
    uint32_t req;
    uint32_t done;
    if (!coord) {
        return 0u;
    }
    if (__atomic_load_n(&coord->active, __ATOMIC_ACQUIRE) == 0u) {
        return 0u;
    }
    if (__atomic_load_n(&coord->aborted, __ATOMIC_ACQUIRE) != 0u) {
        return 0u;
    }
    if (__atomic_load_n(&coord->failed_mask, __ATOMIC_ACQUIRE) != 0u) {
        return 0u;
    }
    req = __atomic_load_n(&coord->required_mask, __ATOMIC_ACQUIRE);
    done = __atomic_load_n(&coord->completed_mask, __ATOMIC_ACQUIRE);
    return ((done & req) == req) ? 1u : 0u;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_s2_join_before_exposure(GfxProS2Coordinator *coord,
                                         GfxProShutterRailState *rail,
                                         const GfxProRailOps *rail_ops,
                                         const GfxProS2LaunchOps *s2_ops) {
    uint32_t req;
    if (!coord || !s2_ops || !s2_ops->now_us) {
        return GFX_PRO_S2_ERR_INVALID;
    }
    if (__atomic_load_n(&coord->active, __ATOMIC_ACQUIRE) == 0u) {
        return GFX_PRO_S2_ERR_INVALID;
    }

    req = __atomic_load_n(&coord->required_mask, __ATOMIC_ACQUIRE);

    uint32_t ret = GFX_PRO_S2_OK;
    for (;;) {
        uint32_t done;
        uint32_t elapsed;

        if (__atomic_load_n(&coord->aborted, __ATOMIC_ACQUIRE) != 0u) {
            __atomic_store_n(&coord->active, 0u, __ATOMIC_RELEASE);
            coord->shots_aborted += 1u;
            ret = GFX_PRO_S2_ERR_ABORTED;
            break;
        }
        if (__atomic_load_n(&coord->failed_mask, __ATOMIC_ACQUIRE) != 0u) {
            __atomic_store_n(&coord->active, 0u, __ATOMIC_RELEASE);
            coord->shots_aborted += 1u;
            ret = GFX_PRO_S2_ERR_STAGE_FAIL;
            break;
        }

        /* Re-check GPIO 44 rail settle opportunistically while waiting on
         * Lens/IBIS/VD — zero blocking sleep needed if >= 5000 us already! */
        if ((req & GFX_PRO_S2_STAGE_RAIL) != 0u) {
            done = __atomic_load_n(&coord->completed_mask, __ATOMIC_ACQUIRE);
            if ((done & GFX_PRO_S2_STAGE_RAIL) == 0u &&
                rail && rail_ops && rail_ops->now_us &&
                __atomic_load_n(&rail->energized, __ATOMIC_ACQUIRE) != 0u) {
                uint32_t r_el = (uint32_t)(rail_ops->now_us(rail_ops->ctx) -
                                           __atomic_load_n(&rail->energize_ts_us, __ATOMIC_ACQUIRE));
                if (r_el >= GFX_PRO_SHUTTER_RAIL_SETTLE_US) {
                    __atomic_fetch_add(&rail->fast_skip_count, 1u, __ATOMIC_RELAXED);
                    __atomic_fetch_add(&rail->total_us_saved, GFX_PRO_SHUTTER_RAIL_SETTLE_US, __ATOMIC_RELAXED);
                    __atomic_fetch_or(&coord->completed_mask,
                                      GFX_PRO_S2_STAGE_RAIL,
                                      __ATOMIC_ACQ_REL);
                }
            }
        }

        done = __atomic_load_n(&coord->completed_mask, __ATOMIC_ACQUIRE);
        if ((done & req) == req) {
            __atomic_store_n(&coord->active, 0u, __ATOMIC_RELEASE);
            coord->shots_completed += 1u;
            ret = GFX_PRO_S2_OK;
            break;
        }

        /* If ONLY the rail stage remains, sleep the exact microsecond remainder
         * right here instead of spinning on wait_step! */
        if ((req & GFX_PRO_S2_STAGE_RAIL) != 0u &&
            ((done | GFX_PRO_S2_STAGE_RAIL) & req) == req) {
            if (rail && rail_ops && rail_ops->gpio_write &&
                rail_ops->usleep_us && rail_ops->now_us) {
                (void)gfx_pro_rail_ensure_ready(rail, rail_ops, coord->shutter_mode);
                __atomic_fetch_or(&coord->completed_mask,
                                  GFX_PRO_S2_STAGE_RAIL,
                                  __ATOMIC_ACQ_REL);
                continue;
            }
            /* Never mark STAGE_RAIL complete without valid GPIO/timer callbacks. */
            gfx_pro_s2_signal_stage_failed(coord, GFX_PRO_S2_STAGE_RAIL);
            continue;
        }

        elapsed = (uint32_t)(s2_ops->now_us(s2_ops->ctx) - coord->start_ts_us);
        if (elapsed >= coord->timeout_us) {
            __atomic_store_n(&coord->active, 0u, __ATOMIC_RELEASE);
            coord->shots_aborted += 1u;
            ret = GFX_PRO_S2_ERR_TIMEOUT;
            break;
        }

        if (s2_ops->wait_step) {
            s2_ops->wait_step(s2_ops->ctx);
        }
    }

    if (rail) {
        uint32_t rlocked = rail_lock_acquire(rail);
        if (rlocked) {
            if (rail_ops && rail_ops->now_us) {
                __atomic_store_n(&rail->release_ts_us, rail_ops->now_us(rail_ops->ctx), __ATOMIC_RELAXED);
            }
            __atomic_store_n(&rail->s2_hold, 0u, __ATOMIC_RELEASE);
            rail_lock_release(rail);
        }
    }
    return ret;
}

/* =========================================================================
 * 3. Safe Whitelist-Only Differential IMX461 SPI4 Filter
 * ========================================================================= */

PRO_SHUTTER_NO_NEON
void gfx_pro_spi4_shadow_init(GfxProImx461Shadow *sh) {
    if (!sh) {
        return;
    }
    zero_u32_words(sh->valid_bits, GFX_PRO_IMX461_VALID_WORDS);
    sh->total_in_packets = 0u;
    sh->total_out_packets = 0u;
    sh->total_skipped_packets = 0u;
    sh->total_forced_packets = 0u;
    sh->invalidation_count = 0u;
}

PRO_SHUTTER_NO_NEON
void gfx_pro_spi4_shadow_invalidate(GfxProImx461Shadow *sh) {
    if (!sh) {
        return;
    }
    zero_u32_words(sh->valid_bits, GFX_PRO_IMX461_VALID_WORDS);
    sh->invalidation_count += 1u;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_spi4_is_whitelisted_reg(uint16_t reg_addr) {
    /* RULE 1: NEVER skip ANY register < 0x0100.
     * Covers ALL 64 IMX461 core control/mode/standby/hold/PLL/VMAX/
     * HMAX/SHR/gain/crop/EFCS-line-reset registers in 0x028DFC4C. */
    if (reg_addr < 0x0100u) {
        return 0u;
    }

    /* RULE 2: NEVER skip dynamic per-body calibration (0x0A37..0x0A3B, dyn=1
     * in 0x0283d260) or mode-dependent shutter timing regs (0x0A84..0x0A87). */
    if (reg_addr >= 0x0A37u && reg_addr <= 0x0A3Bu) {
        return 0u;
    }
    if (reg_addr >= 0x0A84u && reg_addr <= 0x0A87u) {
        return 0u;
    }

    /* RULE 3: ONLY whitelist proven static IMX461 readout/ADC/bias/LUT banks
     * audited across all 23 modes in 0x028DFC4C:
     *   - 0x0100..0x01FF (1 static reg)
     *   - 0x0200..0x02FF (96 column/ADC drive timing regs)
     *   - 0x0400..0x07FF (74 analog/CDS/bias/drive regs)
     *   - 0x0A00..0x0AFF (reference LUT regs, excluding 0x0A37..3B & 0x0A84..87) */
    if (reg_addr <= 0x02FFu) {
        return 1u;
    }
    if (reg_addr >= 0x0400u && reg_addr <= 0x07FFu) {
        return 1u;
    }
    if (reg_addr >= 0x0A00u && reg_addr <= 0x0AFFu) {
        return 1u;
    }

    /* Anything outside audited banks (e.g. >= 0x0B00, 0x0300..0x03FF,
     * 0x0800..0x09FF) is conservatively FORCED ALWAYS-WRITE. */
    return 0u;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_spi4_filter_batch(GfxProImx461Shadow *sh,
                                   const uint8_t *in_pkts,
                                   uint32_t in_count,
                                   uint8_t *out_pkts,
                                   uint32_t out_cap) {
    uint32_t i;
    uint32_t out_n = 0u;

    if (!sh || !in_pkts || !out_pkts || in_count == 0u) {
        return 0u;
    }
    if (out_cap == 0u || in_count > 0x1FFFFFFFu ||
        (out_pkts == in_pkts && out_cap < in_count)) {
        /* Refuse zero-cap, offset-overflow, or aliasing overflow before mutating in_pkts. */
        gfx_pro_spi4_shadow_invalidate(sh);
        return GFX_PRO_SPI4_ERR_OVERFLOW;
    }

    for (i = 0u; i < in_count; ++i) {
        const uint8_t *src = in_pkts + (i * 8u);
        uint8_t opcode = src[0];
        uint16_t addr = (uint16_t)(((uint16_t)src[1] << 8) | (uint16_t)src[2]);
        uint8_t val = src[3];

        sh->total_in_packets += 1u;

        /* Non-write opcodes (e.g. 0x82 sensor read) are ALWAYS passed verbatim. */
        if (opcode != GFX_PRO_IMX461_OP_WRITE) {
            if (out_n >= out_cap) {
                gfx_pro_spi4_shadow_invalidate(sh);
                return GFX_PRO_SPI4_ERR_OVERFLOW;
            }
            copy_pkt8(out_pkts + (out_n * 8u), src);
            out_n += 1u;
            sh->total_forced_packets += 1u;
            continue;
        }

        /* Standby/reset guard: writing reg 0x0000 with non-operating value
         * invalidates the entire shadow immediately so wake-up rewrites all. */
        if (addr == GFX_PRO_IMX461_REG_STANDBY && val != GFX_PRO_IMX461_ACTIVE_VAL) {
            gfx_pro_spi4_shadow_invalidate(sh);
        }

        if (gfx_pro_spi4_is_whitelisted_reg(addr) != 0u) {
            uint32_t word_idx = (uint32_t)addr >> 5;
            uint32_t bit_mask = 1u << ((uint32_t)addr & 31u);
            if ((sh->valid_bits[word_idx] & bit_mask) != 0u &&
                sh->values[addr] == val) {
                sh->total_skipped_packets += 1u;
                continue;
            }
            /* Value changed or uncached: emit packet & update shadow cache. */
            if (out_n >= out_cap) {
                gfx_pro_spi4_shadow_invalidate(sh);
                return GFX_PRO_SPI4_ERR_OVERFLOW;
            }
            copy_pkt8(out_pkts + (out_n * 8u), src);
            out_n += 1u;
            sh->values[addr] = val;
            sh->valid_bits[word_idx] |= bit_mask;
        } else {
            /* Non-whitelisted control/trigger/hold/PLL/exposure/cal register:
             * ALWAYS transmit unconditionally. */
            if (out_n >= out_cap) {
                gfx_pro_spi4_shadow_invalidate(sh);
                return GFX_PRO_SPI4_ERR_OVERFLOW;
            }
            copy_pkt8(out_pkts + (out_n * 8u), src);
            out_n += 1u;
            sh->total_forced_packets += 1u;
        }
    }

    sh->total_out_packets += out_n;
    return out_n;
}

PRO_SHUTTER_NO_NEON
uint32_t gfx_pro_spi4_send_filtered(GfxProImx461Shadow *sh,
                                    const uint8_t *in_pkts,
                                    uint32_t in_count,
                                    uint32_t async_flag,
                                    uint8_t *work_pkts,
                                    uint32_t work_cap,
                                    gfx_pro_stock_spi4_send_fn stock_send_fn,
                                    void *ctx) {
    uint32_t filtered;
    uint32_t rc;

    if (!stock_send_fn || !in_pkts) {
        return 1u;
    }
    if (in_count == 0u) {
        return 0u;
    }
    if (!sh || !work_pkts || work_cap < in_count) {
        /* Fail-safe passthrough to stock 0x0250a428 if caller buffer is too small. */
        if (sh) {
            gfx_pro_spi4_shadow_invalidate(sh);
        }
        return stock_send_fn(in_pkts, in_count, async_flag, ctx);
    }

    filtered = gfx_pro_spi4_filter_batch(sh, in_pkts, in_count, work_pkts, work_cap);
    if (filtered == GFX_PRO_SPI4_ERR_OVERFLOW) {
        return stock_send_fn(in_pkts, in_count, async_flag, ctx);
    }
    if (filtered == 0u) {
        return 0u;
    }

    /* Calls stock 0x0250a428 -> 0x023939d8, preserving 0x02393af0 (cmp r4, #9)
     * hardware CS-high deglitch guard 100% intact. */
    rc = stock_send_fn(work_pkts, filtered, async_flag, ctx);
    if (rc != 0u) {
        /* Hardware SPI4 error: invalidate shadow so retry sends full batch! */
        gfx_pro_spi4_shadow_invalidate(sh);
    }
    return rc;
}

/* =========================================================================
 * 4. Verified GFX100S 2.13 Live GPIO 44 Rail BL Hooks (VD #2 Preserved!)
 *    Uses weak gfx_pro_hil_hw_now_us() (Timer 7 down-counter fix!) so this
 *    TU stays 0 *UND* standalone and auto-binds in unified builds.
 * ========================================================================= */

PRO_SHARED_STATE GfxProShutterRailState g_pro_shutter_rail;

#if defined(__arm__)
__attribute__((weak))
uint64_t gfx_pro_hil_hw_now_us(void) {
    return 0ULL;
}

PRO_SHUTTER_NO_NEON
static void hw_rail_gpio_write(uint32_t pin, uint32_t level, void *ctx) {
    (void)ctx;
    typedef void (*StockGpioWriteFn)(uint32_t, uint32_t);
    ((StockGpioWriteFn)(uintptr_t)GFX_PRO_FW_GPIO_WRITE_ADDR)(pin, level);
}

PRO_SHUTTER_NO_NEON
static void hw_rail_usleep_us(uint32_t usec, void *ctx) {
    (void)ctx;
    typedef void (*StockUsleepFn)(uint32_t);
    ((StockUsleepFn)(uintptr_t)GFX_PRO_FW_USLEEP_ADDR)(usec);
}

PRO_SHUTTER_NO_NEON
static uint32_t hw_rail_now_us(void *ctx) {
    (void)ctx;
    return (uint32_t)gfx_pro_hil_hw_now_us();
}

static const GfxProRailOps k_hw_rail_ops = {
    hw_rail_gpio_write,
    hw_rail_usleep_us,
    hw_rail_now_us,
    (void *)0
};

PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_wait_5ms_hook(uint32_t usec) {
    uint32_t now;
    /* Fail-safe: if Timer 7 reader returned 0 or non-5ms delay requested, call stock verbatim. */
    if (usec != GFX_PRO_SHUTTER_RAIL_SETTLE_US || (now = hw_rail_now_us((void *)0)) == 0u) {
        hw_rail_usleep_us(usec, (void *)0);
        return;
    }
    /* Stock already drove GPIO 44 HIGH immediately before calling usleep(5000). */
    (void)rail_ensure_ready_ex(&g_pro_shutter_rail, &k_hw_rail_ops, GFX_PRO_SHUTTER_MS, 1u, now);
}

PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_gpio_off_hook(uint32_t pin, uint32_t level) {
    if (pin == GFX_PRO_SHUTTER_RAIL_GPIO && level == 0u) {
        /* 1 = drove LOW under lock, 2 = lock contended (bail cleanly, zero unlocked GPIO write). */
        if (rail_power_off_ex(&g_pro_shutter_rail, &k_hw_rail_ops) != 0u) {
            return;
        }
    }
    hw_rail_gpio_write(pin, level, (void *)0);
}

PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_s1_press_hw(uint32_t shutter_mode) {
    (void)gfx_pro_rail_on_s1_press(&g_pro_shutter_rail, &k_hw_rail_ops, shutter_mode);
}

PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_s1_release_hw(void) {
    gfx_pro_rail_on_s1_release(&g_pro_shutter_rail, &k_hw_rail_ops);
}

PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_tick_hw(void) {
    (void)gfx_pro_rail_tick(&g_pro_shutter_rail, &k_hw_rail_ops);
}
#else
PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_wait_5ms_hook(uint32_t usec) { (void)usec; }
PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_gpio_off_hook(uint32_t pin, uint32_t level) { (void)pin; (void)level; }
PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_s1_press_hw(uint32_t shutter_mode) { (void)shutter_mode; }
PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_s1_release_hw(void) {}
PRO_SHUTTER_NO_NEON
void gfx_pro_shutter_rail_tick_hw(void) {}
#endif

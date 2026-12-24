/* SPDX-License-Identifier: GPL-2.0-only */
/* PIXEL SHIFT WAIT. How stock waits and why nothing here sleeps: pro_psms_settle.h. */

#include "pro_psms_settle.h"
#ifdef __arm__
#include "pro_native_menus.h"
#endif

#ifdef __arm__
#define PRO_PSMS_NO_NEON __attribute__((target("no-neon,no-d32")))
#else
#define PRO_PSMS_NO_NEON
#endif

#define PRO_PSMS_STATE_MAGIC 0x50534D53u /* 'PSMS' */

ProPsmsSettleState g_pro_psms_settle_state;

#ifdef __arm__
PRO_PSMS_NO_NEON
static uint32_t psms_arm_eeprom_get_u8(uint32_t eep_id, void *ctx) {
    (void)ctx;
    return ((uint32_t (*)(uint32_t))PRO_PSMS_STOCK_EEP_GET_U8)(eep_id);
}

PRO_PSMS_NO_NEON
static void psms_arm_read_position(int16_t raw[3], void *ctx) {
    const volatile int16_t *src = (const volatile int16_t *)(uintptr_t)PRO_PSMS_STOCK_POSITION;
    (void)ctx;
    raw[0] = src[0];
    raw[1] = src[1];
    raw[2] = src[2];
}

PRO_PSMS_NO_NEON
static uint32_t psms_arm_get_menu_settle(void *ctx) {
    (void)ctx;
    return gfx_pro_native_menus_get_val(PRO_MENU_PIXEL_SHIFT_SETTLE);
}

/* Same order as stock at 0x024F46CC: cancel, then clear the handle. */
PRO_PSMS_NO_NEON
static void psms_arm_stop_timer(uint8_t *seq) {
    volatile uint32_t *timer = (volatile uint32_t *)(void *)(seq + PRO_PSMS_SEQ_TIMER);
    uint32_t handle = *timer;
    if (!handle) return;
    (void)((uint32_t (*)(uint32_t))PRO_PSMS_STOCK_TIMER_CANCEL)(handle);
    *timer = 0u;
}

PRO_PSMS_NO_NEON
static void psms_arm_stop_leftover(void *ctx) {
    (void)ctx;
    psms_arm_stop_timer((uint8_t *)(uintptr_t)PRO_PSMS_STOCK_SEQ_A);
    psms_arm_stop_timer((uint8_t *)(uintptr_t)PRO_PSMS_STOCK_SEQ_B);
}

static const ProPsmsSettleOps psms_arm_ops = {
    psms_arm_eeprom_get_u8, psms_arm_read_position, psms_arm_get_menu_settle,
    psms_arm_stop_leftover, (void *)0
};
#endif /* __arm__ */

/* Read the position the way stock does at 0x02381CA0. Returns the change. */
PRO_PSMS_NO_NEON
static uint32_t psms_sample(ProPsmsSettleState *st, const ProPsmsSettleOps *ops) {
    static const uint8_t bits[3] = {12u, 12u, 8u};
    int16_t raw[3];
    uint32_t delta = 0u, i;
    ops->read_position(raw, ops->ctx);
    for (i = 0u; i < 3u; ++i) {
        const int32_t sign = 1 << (bits[i] - 1u);
        const int32_t now = (((int32_t)raw[i] & (2 * sign - 1)) ^ sign) - sign;
        const int32_t d = now - st->pos[i];
        delta += (uint32_t)(d < 0 ? -d : d);
        st->pos[i] = now;
    }
    return delta;
}

PRO_PSMS_NO_NEON
static uint32_t psms_resolve_mode(const ProPsmsSettleState *st, const ProPsmsSettleOps *ops) {
    const uint32_t forced = st->override_mode;
    if (forced >= PRO_PSMS_SETTLE_STOCK && forced <= PRO_PSMS_SETTLE_STEADY) return forced;
    const uint32_t row = ops->get_menu_settle ? ops->get_menu_settle(ops->ctx) : 0u;
    return row <= 4u ? row + 1u : PRO_PSMS_SETTLE_STOCK;
}

PRO_PSMS_NO_NEON
uint32_t gfx_pro_psms_settle_eval(uint32_t eep_id, ProPsmsSettleState *st,
                                  const ProPsmsSettleOps *ops) {
    static const uint8_t extra[6] = {0u, 0u, 15u, 30u, 50u, 15u};
    uint32_t stock = 0u, ticks, mode, headroom;

    if (ops && ops->eeprom_get_u8) stock = ops->eeprom_get_u8(eep_id, ops->ctx) & 0xFFu;
    if (!st || !ops || !ops->eeprom_get_u8 || eep_id != PRO_PSMS_EEP_SETTLE_KEY) return stock;

    st->magic = PRO_PSMS_STATE_MAGIC;
    st->hook_calls++;
    /* A cancelled sequence can leave a wait behind. Stock is about to store a
     * new handle over the old one, so stop the old timer first. */
    if (__atomic_exchange_n(&st->wait_on, 0u, __ATOMIC_ACQ_REL) && ops->stop_leftover) {
        ops->stop_leftover(ops->ctx);
    }

    mode = psms_resolve_mode(st, ops);
    headroom = stock < PRO_PSMS_MAX_TICKS_10MS ? PRO_PSMS_MAX_TICKS_10MS - stock : 0u;
    ticks = stock + (extra[mode] < headroom ? extra[mode] : headroom);
    st->active_mode_last = mode;
    st->stock_ticks_last = stock;
    st->final_ticks_last = ticks;
    if (mode != PRO_PSMS_SETTLE_STEADY || !ops->read_position) return ticks;

    st->wait_min = (ticks + PRO_PSMS_STEP_TICKS - 1u) / PRO_PSMS_STEP_TICKS;
    st->wait_max = PRO_PSMS_STEADY_MAX_TICKS / PRO_PSMS_STEP_TICKS;
    if (st->wait_max < st->wait_min) st->wait_max = st->wait_min;
    st->wait_fires = st->wait_last_jump = 0u;
    st->peak_delta = 0u;
    (void)psms_sample(st, ops);
    st->used = 1u;
    __atomic_store_n(&st->wait_on, 1u, __ATOMIC_RELEASE);
    return PRO_PSMS_STEP_TICKS;
}

PRO_PSMS_NO_NEON
ProPsmsVerdict gfx_pro_psms_settle_fire(ProPsmsSettleState *st, const ProPsmsSettleOps *ops,
                                        const ProPsmsSequence *seq) {
    if (!__atomic_load_n(&st->wait_on, __ATOMIC_ACQUIRE)) return PRO_PSMS_RELEASE;

    if (st->wait_fires++ == 0u) {
        st->seq_time = seq->time;
        st->seq_frames = seq->frames;
    } else if (seq->time != st->seq_time || seq->frames < st->seq_frames) {
        /* A new sequence began, and gfx_pro_psms_settle_begin() did not stop
         * this wait. The new sequence must not be marked as settled. Its first
         * exposure and move take longer than one step, so its own handle is not
         * stored yet and the one cancelled here is the old one. */
        st->wait_on = 0u;
        st->drops++;
        return PRO_PSMS_DROP;
    }

    const uint32_t fires = st->wait_fires;
    if (seq->drive == PRO_PSMS_DRIVE_SHIFT && !(seq->flags & PRO_PSMS_FLAG_SETTLED)) {
        const uint32_t delta = psms_sample(st, ops);
        st->last_delta = delta;
        if (delta > st->peak_delta) st->peak_delta = delta;
        if (delta > PRO_PSMS_STEADY_THRESH) st->wait_last_jump = fires;
        /* Values that never change mean a still sensor or no report at all.
         * Waiting longer would not help in either case: +150 ms, as before. */
        const uint32_t steady = fires >= st->wait_min &&
            (!st->wait_last_jump || fires - st->wait_last_jump >= PRO_PSMS_QUIET_STEPS);
        if (!steady && fires < st->wait_max) return PRO_PSMS_HOLD;
        if (steady) {
            st->steady_hits++;
            if (!st->peak_delta) st->steady_unmoved++;
        } else {
            st->timeouts++;
        }
    }
    st->last_fires = fires;
    st->wait_on = 0u;
    return PRO_PSMS_RELEASE;
}

/* Stock's start of a sequence at 0x024F542C keeps the flags of the one before
 * when the drive mode is Pixel Shift. A wait that outlived a cancelled sequence
 * would leave its settled flag there, and the waits of the new sequence would
 * then end too early. Stock can do the same within its own short wait. */
PRO_PSMS_NO_NEON
uint32_t gfx_pro_psms_settle_begin(ProPsmsSettleState *st, const ProPsmsSettleOps *ops) {
    if (!__atomic_exchange_n(&st->used, 0u, __ATOMIC_ACQ_REL)) return 0u;
    if (__atomic_exchange_n(&st->wait_on, 0u, __ATOMIC_ACQ_REL)) {
        ops->stop_leftover(ops->ctx);
        st->drops++;
    }
    return 1u;
}

PRO_PSMS_NO_NEON
uint32_t gfx_pro_psms_settle_eep_hook(uint32_t eep_id) {
#ifdef __arm__
    return gfx_pro_psms_settle_eval(eep_id, &g_pro_psms_settle_state, &psms_arm_ops);
#else
    return gfx_pro_psms_settle_eval(eep_id, &g_pro_psms_settle_state, (const ProPsmsSettleOps *)0);
#endif
}

/* Runs in the stock timer task in place of the call to 0x024F46A0. */
PRO_PSMS_NO_NEON
void gfx_pro_psms_settled_hook(uint8_t *seq) {
#ifdef __arm__
    const ProPsmsSequence now = {
        seq[PRO_PSMS_SEQ_DRIVE], *(volatile uint8_t *)(seq + PRO_PSMS_SEQ_FLAGS),
        *(volatile uint32_t *)(void *)(seq + PRO_PSMS_SEQ_FRAMES),
        *(volatile uint32_t *)(void *)(seq + PRO_PSMS_SEQ_TIME)
    };
    const ProPsmsVerdict v = gfx_pro_psms_settle_fire(&g_pro_psms_settle_state, &psms_arm_ops, &now);
    if (v == PRO_PSMS_RELEASE) ((void (*)(uint8_t *))PRO_PSMS_STOCK_SETTLED)(seq);
    else if (v == PRO_PSMS_DROP) psms_arm_stop_timer(seq);
#else
    (void)seq;
#endif
}

/* In place of the two calls to 0x024F542C. */
PRO_PSMS_NO_NEON
void gfx_pro_psms_begin_hook(uint8_t *seq) {
#ifdef __arm__
    ((void (*)(uint8_t *))PRO_PSMS_STOCK_SEQ_INIT)(seq);
    if (!gfx_pro_psms_settle_begin(&g_pro_psms_settle_state, &psms_arm_ops)) return;
    if (seq[PRO_PSMS_SEQ_DRIVE] != PRO_PSMS_DRIVE_SHIFT) return;
    ((void (*)(uint32_t))PRO_PSMS_STOCK_LOCK)(PRO_PSMS_STOCK_FLAGS_LOCK);
    *(volatile uint8_t *)(seq + PRO_PSMS_SEQ_FLAGS) &= (uint8_t)~PRO_PSMS_FLAG_SETTLED;
    ((void (*)(uint32_t))PRO_PSMS_STOCK_UNLOCK)(PRO_PSMS_STOCK_FLAGS_LOCK);
#else
    (void)seq;
#endif
}

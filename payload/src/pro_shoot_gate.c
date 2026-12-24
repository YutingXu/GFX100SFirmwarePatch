/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_shoot_gate.h"
#include "pro_multiframe.h"
#include "pro_native_menus.h"
#include "pro_soft_sleep.h"
#ifdef PRO_CAPTURE_MERGE
#include "pro_capture.h"
#include "pro_stack_series.h"
#include "pro_message.h"
#endif
#ifdef PRO_MOVIE_RAW
#include "pro_movie_raw.h"
#endif

#ifdef __arm__
#define SG __attribute__((target("no-neon,no-d32")))
#else
#define SG
#endif

/* $INPUT in the stock UI: +0 mode, +4 drive, +6A focus mode, +84 shutter
 * index (-1 bulb), +8A shutter type (1 electronic). */
#define IN_BASE 0x01C97EB8u
#define IN_FOCUS 0x01C97F22u
#define IN_TYPE 0x01C97F42u
#define EXPOSING 0x01CC27BCu   /* eExposureCancelStatus, 1 or 2 while exposing */
#define UI_MODE 0x01CBFC98u    /* 3 = shooting */
#define UI_NEXT      0x01CBFC9Bu /* the mode stock goes to next, 0 = it stays */
#define MOVIE_SW 0x01CBF518u
#define LAST_SCR 0x01CC6424u
#define ROLL 0x018798E8u       /* 0.1 degree, -1 invalid */
#define DIST_TABLE 0x01C5EE88u
#define PULSE_TABLE 0x01C58D74u

ShootGate g_shoot_gate;

SG uint32_t pro_shoot_pulse(const uint16_t *dist, const int16_t *pulse,
                            uint32_t cm, int32_t *out) {
    uint32_t i;
    for (i = 1; i < 101u; ++i)
        if (dist[i] < dist[i - 1u] || pulse[i] > pulse[i - 1u]) return 0u;
    if (!dist[0] || dist[100] == dist[0] || pulse[100] == pulse[0]) return 0u;
    if (cm <= dist[0]) { *out = pulse[0]; return 1u; }
    if (cm >= dist[100]) { *out = pulse[100]; return 1u; }
    for (i = 1; dist[i] < cm; ++i) {}
    if (dist[i] == SG_FAR) {
        /* Last finite step to infinity: pulse is close to linear in 1/d. */
        uint32_t near = dist[i - 1u];
        *out = pulse[i] + (pulse[i - 1u] - pulse[i]) * (int32_t)near / (int32_t)cm;
        return 1u;
    }
    *out = pulse[i - 1u] + (pulse[i] - pulse[i - 1u]) *
           (int32_t)(cm - dist[i - 1u]) / (int32_t)(dist[i] - dist[i - 1u]);
    return 1u;
}

SG uint32_t pro_shoot_hyperfocal(uint32_t a, uint32_t b) {
    uint32_t near = a < b ? a : b, far = a < b ? b : a;
    if (!near || near == far) return 0u;
    /* far = infinity means the lens is already at or past hyperfocal.
     * Twice the near limit then never falls short of it. */
    if (far == SG_FAR) return near < SG_FAR / 2u ? 2u * near : SG_FAR;
    uint32_t p = near * far, d = far - near, q = p / d;
    if (q > SG_FAR / 2u) return SG_FAR;
    q = 2u * q + 2u * (p % d) / d;
    return q < SG_FAR ? q : SG_FAR;
}

SG uint32_t pro_shoot_bulb_ms(uint32_t ext, uint32_t bulb) {
    static const uint8_t k_ext[4] = { 0, 20, 40, 60 };
    static const uint8_t k_bulb[7] = { 0, 1, 2, 4, 10, 30, 60 };
    if (ext && ext < 4u) return k_ext[ext] * 60000u;
    return bulb < 7u ? k_bulb[bulb] * 30000u : 0u;
}

SG uint32_t pro_shoot_bulb_left(uint32_t ms, uint32_t ticks) {
    return ticks >= ms / 10u ? 0u : (ms - ticks * 10u + 999u) / 1000u;
}

SG uint32_t pro_shoot_off_level(int32_t roll) {
    uint32_t r;
    if (roll < 0 || roll > 3600) return 0u; /* no reading: never hold a shot */
    r = (uint32_t)roll % 900u;
    return r > 450u ? 900u - r : r;
}

#ifdef __arm__
#define R8(a) (*(const volatile uint8_t *)(uintptr_t)(a))
#define R16(a) (*(const volatile uint16_t *)(uintptr_t)(a))
#define R32(a) (*(const volatile uint32_t *)(uintptr_t)(a))
#define FN(a, ...) ((uint32_t (*)(__VA_ARGS__))(uintptr_t)(a))
#define row gfx_pro_native_menus_get_val

/* Stock message queue of the UI task (id, sub code, 48 bytes spare). */
SG static void sg_post(uint32_t id, uint32_t sub) {
    uint32_t m[14];
    uint32_t i;
    m[0] = id;
    m[1] = sub;
    for (i = 2u; i < 14u; ++i) ((volatile uint32_t *)m)[i] = 0u;
    FN(0x012CB064u, void *)(m);
}

/* Runs in the stock timer tick with the timer id. A one-shot slot is already
 * free again here, so forget the id: a later stop must not hit its next owner. */
SG static void sg_tick(uint32_t id) {
    uint32_t t;
    for (t = 1u; t < SG_TIMERS; ++t)
        if (g_shoot_gate.timer[t] == id) {
#ifdef PRO_CAPTURE_MERGE
            if (t != SG_T_LEVEL && t != SG_T_SERIES) g_shoot_gate.timer[t] = 0u;
#else
            if (t != SG_T_LEVEL) g_shoot_gate.timer[t] = 0u;
#endif
            sg_post(SG_EV_TIMER, t | ((uint32_t)g_shoot_gate.gen[t] << 8));
            return;
        }
}

SG static void sg_stop(uint32_t t) {
    uint32_t id = g_shoot_gate.timer[t];
    g_shoot_gate.timer[t] = 0u;
    ++g_shoot_gate.gen[t];      /* events already queued are now stale */
    if (id) FN(0x01296E74u, uint32_t)(id);
}

/* Stock one-shot (or periodic) timer. Returns 1 when running. */
SG static uint32_t sg_start(uint32_t t, uint32_t ms, uint32_t periodic) {
    sg_stop(t);
    if (!FN(0x01296C04u, uint32_t, uint32_t, void (*)(uint32_t), uint32_t *)(
            ms, periodic, sg_tick, &g_shoot_gate.timer[t]) && g_shoot_gate.timer[t]) return 1u;
    g_shoot_gate.timer[t] = 0u;
    return 0u;
}

SG static void sg_key(uint32_t key) {
    ++g_shoot_gate.replay;
    sg_post(SG_EV_KEY, key);
}

/* Hand every held key back to stock in the order it was pressed. */
SG static void sg_flush(uint32_t mark) {
    ShootGate *g = &g_shoot_gate;
    uint32_t i, n = g->queued;
    sg_stop(SG_T_HOLD);
    sg_stop(SG_T_LEVEL);
    g->phase = 0u;
    g->queued = 0u;
    for (i = 0; i < n; ++i) sg_key(g->key[i] | (g->key[i] == SG_S2 ? mark : 0u));
}

SG static uint32_t sg_still(void) {
    return R8(UI_MODE) == 3u && R16(LAST_SCR) != 0x208u && !(R32(MOVIE_SW) & 0x04000000u);
}

SG static uint32_t sg_exposing(void) {
    uint32_t s = R8(EXPOSING);
    return s == 1u || s == 2u;
}

SG static uint32_t sg_snap(void) {
    static const uint16_t k_cm[7] = { 0, 100, 150, 200, 250, 300, 500 };
    uint32_t r = row(PRO_MENU_SNAP_FOCUS), cm;
    struct { int32_t pulse; uint32_t id; } req;
    if (!r || R8(IN_FOCUS) || !FN(0x013320E4u, void)()) return 0u;
    if (r < 7u) cm = k_cm[r];
    else {
        uint16_t a = 0, b = 0;
        uint32_t ia = 0, ib = 0;
        FN(0x021F7578u, uint16_t *, uint16_t *, uint32_t *, uint32_t *)(&a, &b, &ia, &ib);
        cm = pro_shoot_hyperfocal(a, b);
        if (!cm) return 0u;
    }
    if (!pro_shoot_pulse((const uint16_t *)DIST_TABLE, (const int16_t *)PULSE_TABLE,
                         cm, &req.pulse)) return 0u;
    req.id = SG_SNAP_ID;
    if (!sg_start(SG_T_HOLD, 2500u, 0u)) return 0u;
    if (FN(0x021F6BF0u, void *)(&req)) { sg_stop(SG_T_HOLD); return 0u; }
    return 1u;
}

SG static uint32_t sg_level_ok(void) {
    uint32_t r = row(PRO_MENU_IBIS_HORIZON);
    return !r || pro_shoot_off_level((int32_t)R32(ROLL)) <= 5u + 5u * r;
}

/* due: the set time is up, so end the exposure even with the button down. */
SG static void sg_bulb_end(uint32_t due) {
    ShootGate *g = &g_shoot_gate;
    sg_stop(SG_T_BULB);
    sg_stop(SG_T_CHECK);
    if ((g->rel & 2u) || due) sg_key(SG_S2 | SG_REL | SG_K_FINAL);
    if (g->rel & 1u) sg_key(SG_S1 | SG_REL | SG_K_FINAL);
    g->bulb = 0u;
    g->rel = 0u;
}

#ifdef PRO_CAPTURE_MERGE
/* LIVE ND, STAR TRAILS, HDR: see pro_capture.h. In single drive the owner's one press goes to stock as it is. S1 stays down for
 * stock, so focus and exposure stay as they are, and each further full press waits until stock itself says that no
 * photo is taken or saved. The exact number of frames, one file at a time. */
enum { SG_POLL_MS = 50u, SG_POLLS_START = 300u, SG_POLLS_SHOW = 20u };

SG static uint32_t sg_quiet(void) { return FN(0x0210098Cu, void)() && !sg_exposing(); }

/* The camera is as it was when the series began. */
SG static uint32_t sg_series_ok(void) {
    return sg_still() && !R8(UI_NEXT) && gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_AWAKE;
}
SG static uint32_t sg_series_same(void) {
    return !R8(IN_BASE + 4u) && R8(IN_TYPE) == 1u && pro_ser_mode() == g_pro_cap.mode &&
           pro_ser_option(g_pro_cap.mode) == g_pro_cap.option;
}

/* A press of ours that is still in the queue is dropped when it comes out, see sg_series_press. */
SG static void sg_series_end(uint32_t why) {
    ShootGate *g = &g_shoot_gate;
    if (!g->series) return;
    sg_stop(SG_T_SERIES);
    if (g->held) {
        if (g->down) sg_key(SG_S2 | SG_REL | SG_K_FINAL);
        sg_key(SG_S1 | SG_REL | SG_K_FINAL);
    }
    g->series = g->held = g->down = g->due = 0u;
    if (why) pro_cap_stop(why); else pro_cap_quiet();
    gfx_pro_msg_refresh();
}

/* What stock's own row says now, by the number of its choice. */
SG static uint32_t sg_stock_row(uint32_t group) {
    return FN(0x01023538u, uint32_t, uint32_t, uint32_t, uint32_t)(group, FN(0x01021470u, uint32_t, uint32_t)(group, 0u), 1u, 0u);
}

/* A full press is about to reach stock. 1: stock does not get it, and a line on the screen says why. */
SG static uint32_t sg_series_start(void) {
    ShootGate *g = &g_shoot_gate;
    if (g->off || g->bulb || FN(0x020C9F44u, void)() == 0xFFFFFFFFu) return 0u;
    if (pro_ser_mode() == PRO_SER_PAIR && R8(IN_BASE + 4u) == 5u) {
        /* AE BKT SETTING. FRAMES: 0 is -2 and 2 is +2, the only two with fewer than three photos. 1 FRAME/CONTINUOUS: 1. */
        const uint32_t few = !(sg_stock_row(0x4F8u) & ~2u), one = sg_stock_row(0x4FBu) != 1u;
        if (few || one) {
            pro_cap_refuse(!one ? PRO_CAP_NEEDS_3 : few ? PRO_CAP_NEEDS_BOTH : PRO_CAP_NEEDS_CONT);
            gfx_pro_msg_refresh();
            g->eat |= 2u;                           /* nor its release */
            return 1u;
        }
    }
    const uint32_t frames = pro_cap_start(R8(IN_BASE + 4u), R8(IN_TYPE), sg_quiet());
    if (!frames) return 0u;
    if (!sg_start(SG_T_SERIES, SG_POLL_MS, 1u)) { pro_cap_stop(PRO_CAP_LOST); return 0u; }
    g->series = 1u;
    g->frame = 1u;
    g->frames = (uint8_t)frames;
    g->held = g->down = frames > 1u;    /* a bracket of stock's runs by itself, and its keys stay the owner's */
    if (g->held) g->eat = 3u;
    g->due = 0u;
    g->ticks = 0u;
    g->polls = 0u;
    return 0u;
}

/* Our own full press comes out of the queue. What was before it there can have ended the series. 1: stock gets it. */
SG static uint32_t sg_series_press(uint32_t ticket) {
    ShootGate *g = &g_shoot_gate;
    if (!g->series || !g->due || ticket != g->ticket) return 0u;
    g->due = 0u;
    if (!sg_series_ok() || !sg_series_same() || !sg_quiet()) { sg_series_end(PRO_CAP_STOPPED); return 0u; }
    g->down = 1u;
    return 1u;
}

/* A key of the owner. 0: the series has nothing to say about it, 1: stock does not get it. */
SG static uint32_t sg_series_key(uint32_t key) {
    ShootGate *g = &g_shoot_gate;
    const uint32_t bit = (key & 0xFFu) == SG_S2 ? 2u : 1u;
    if (key & SG_REL) {
        const uint32_t ate = g->eat & bit;
        g->eat &= (uint8_t)~bit;
        if (bit == 1u) g->mute = 0u;
        return ate;
    }
    if (g->mute && bit == 1u) g->mute = g->eat = 0u;    /* its release never came */
    if (g->series) {
        /* The button may be let go at any time. Any new press ends the series, and is for that alone: the full press
         * behind it takes no photo either. A merge that runs is told, and its end is waited for here. */
        if (__atomic_load_n(&g_pro_cap.state, __ATOMIC_ACQUIRE) == PRO_CAP_MERGING) pro_cap_stop(PRO_CAP_STOPPED);
        else sg_series_end(PRO_CAP_STOPPED);
        g->mute = 1u;
    }
    if (g->mute) { g->eat |= (uint8_t)bit; return 1u; }
    if (bit == 2u && (g->eat & 1u)) {
        /* S1 has stayed down since the series, and stock got its release from us. */
        g->eat = 0u;
        sg_key(SG_S1 | SG_K_FINAL | SG_K_BACK);
        sg_key(SG_S2 | SG_K_BACK);
        return 1u;
    }
    g->eat &= (uint8_t)~bit;
    return 0u;
}

/* The PLAY button, a card taken out or put in, the ring, Playback and movie position, the card door. */
SG static uint32_t sg_series_leaves(uint32_t id) {
    return id == 0x0Au || id == 0x0Eu || id == 0x0Fu || (id >= 0x2004u && id <= 0x2006u) ||
           id == 0x3000u || id == 0x3001u || id == 0x2032u;
}

SG static void sg_series_poll(void) {
    ShootGate *g = &g_shoot_gate;
    const uint32_t quiet = sg_quiet();
    ++g->polls;
    if (!sg_series_ok()) { sg_series_end(PRO_CAP_STOPPED); return; }
    if (g->series == 1u) {                          /* until stock has begun. A self-timer runs up to 10 s */
        if (quiet || g->due) { if (g->polls > SG_POLLS_START) sg_series_end(PRO_CAP_LOST); return; }
        if (g->held) sg_key(SG_S2 | SG_REL | SG_K_FINAL);
        g->down = 0u;
        g->polls = 0u;
        g->series = 2u;
        if (g->frame == g->frames) {
            if (g->held) sg_key(SG_S1 | SG_REL | SG_K_FINAL);
            g->held = 0u;
            g->series = 3u;
        }
        gfx_pro_msg_refresh();
        return;
    }
    if (g->series == 3u && !(g->polls % SG_POLLS_SHOW)) gfx_pro_msg_refresh();
    if (!quiet) { g->ticks = 0u; return; }
    if (++g->ticks < 2u) return;                    /* seen twice: stock can be between two marks */
    if (g->series == 3u) { sg_series_end(0u); return; }
    /* Every photo so far is on the card. */
    if (g_pro_cap.packed) { sg_series_end(PRO_SER_SAY_PACKED); return; }
    if (g_pro_cap.broken || g_pro_cap.taken != g->frame) { sg_series_end(g_pro_cap.taken ? PRO_CAP_LOST : PRO_CAP_NEEDS_RAW); return; }
    if (!sg_series_same()) { sg_series_end(PRO_CAP_STOPPED); return; }
    if (++g->frame == g->frames) pro_cap_arm();
    pro_cap_shown(g->frame);
    g->series = 1u;
    g->polls = 0u;
    g->ticks = 0u;
    g->due = 1u;
    sg_key(SG_S2 | SG_K_FINAL | SG_K_AUTO | (uint32_t)++g->ticket << 24);
}
#endif

/* Returns 1 to keep a key from stock code. */
SG static uint32_t sg_on_key(uint32_t key, uint32_t physical) {
    ShootGate *g = &g_shoot_gate;
    uint32_t base = key & 0xFFFFu;
#ifdef PRO_CAPTURE_MERGE
    if (key & SG_K_AUTO) return !sg_series_press(key >> 24);
    if ((key & SG_K_BACK) && (g->off || gfx_pro_soft_sleep_get_state() != PRO_SS_STATE_AWAKE)) {
        /* A press that we handed back, but a power event was in the queue before it. No photo, and no release for stock. */
        g->eat |= (key & 0xFFu) == SG_S2 ? 2u : 1u;
        return 1u;
    }
#endif
    if (key & SG_K_FINAL) return 0u;
#ifdef PRO_CAPTURE_MERGE
    /* The button is let go, or pressed anew. A key that has to wait for others counts when its turn comes. */
    if ((base & 0xFFu) == SG_S1 && ((key & SG_REL) || physical) && !(physical && (g->phase || g->replay))) g->off = 0u;
    if (sg_series_key(key)) return 1u;
#endif
    if (g->phase || (physical && g->replay)) {
        if (!g->phase) { sg_key(base); return 1u; }
        if ((key & SG_REL) && (g->phase == 2u || g->queued == 1u)) {
            /* Let go before the camera was ready. Drop the held press. Stock
             * never saw it, so only an S1 it did see needs its release. */
            uint32_t seen = g->phase == 2u && (base & 0xFFu) == SG_S1;
            sg_stop(SG_T_HOLD);
            sg_stop(SG_T_LEVEL);
            g->phase = g->queued = 0u;
            return !seen;
        }
        if (g->queued < 8u) g->key[g->queued++] = base;
        return 1u;
    }
    if (g->bulb) {
        if (g->bulb == 2u && !sg_exposing() && !g->timer[SG_T_CHECK]) {
            sg_bulb_end(0u);       /* the exposure ended on its own */
            sg_key(base);
            return 1u;
        }
        if (key & SG_REL) {
            g->rel |= (key & 0xFFu) == SG_S2 ? 2u : 1u;
            if (g->rel & 2u) g->bulb = 2u;
            return 1u;
        }
        if (g->bulb == 2u && base == SG_S2) sg_bulb_end(0u); /* second press ends it */
        return 1u;
    }
    if (!sg_still()) return 0u;
    if (base == SG_S1 && physical && sg_snap()) {
        g->phase = 1u;
        g->key[0] = SG_S1;
        g->queued = 1u;
        return 1u;
    }
    if (base == SG_S2) {
        uint32_t ms;
        g->bulb_ms = 0u;
        if (!(key & SG_K_LEVEL) && !sg_level_ok() &&
            sg_start(SG_T_LEVEL, 50u, 1u)) {
            g->phase = 2u;
            g->ticks = 0u;
            g->key[0] = SG_S2;
            g->queued = 1u;
            return 1u;
        }
        ms = pro_shoot_bulb_ms(row(PRO_MENU_EXT_SHUTTER), row(PRO_MENU_BULB_TIMER));
        if (ms && FN(0x020C9F44u, void)() == 0xFFFFFFFFu && !R8(IN_BASE + 4u) &&
            sg_start(SG_T_BULB, ms, 0u)) {
            if (sg_start(SG_T_CHECK, 4000u, 0u)) {
                g->bulb = 1u;
                g->rel = 0u;
                g->bulb_from = R32(0x0005C104u);
                __atomic_store_n(&g->bulb_ms, ms, __ATOMIC_RELEASE);
            }
            else sg_stop(SG_T_BULB);
        }
#ifdef PRO_CAPTURE_MERGE
        if (sg_series_start()) return 1u;
#endif
    }
    return 0u;
}

SG static void sg_on_timer(uint32_t sub) {
    ShootGate *g = &g_shoot_gate;
    uint32_t t = sub & 0xFFu;
#ifdef PRO_CAPTURE_MERGE
    if (t == SG_T_SERIES && (sub >> 8) == g->gen[t]) { if (g->series) sg_series_poll(); return; }
#endif
    if (!t || t > SG_T_LEVEL || (sub >> 8) != g->gen[t]) return; /* cancelled */
    if (t == SG_T_LEVEL) {
        /* Three seconds without a level reading in range: take the photo. */
        if (g->phase == 2u && (sg_level_ok() || ++g->ticks >= 60u)) sg_flush(SG_K_LEVEL);
    } else if (t == SG_T_HOLD) {
        if (g->phase == 1u) sg_flush(0u);
    } else if (g->bulb && (t == SG_T_BULB || !sg_exposing())) sg_bulb_end(t == SG_T_BULB);
}

/* Stock keeps a pre-shoot state that its own table allows in P, S, A and M.
 * It takes effect in CH drive with the electronic shutter. */
SG static uint32_t sg_pre_wanted(void) {
    uint32_t mode = R8(IN_BASE);
    return row(PRO_MENU_ES_FAST_PRESHOT) >= 2u &&
           FN(0x010259D4u, uint32_t, uint32_t, uint32_t)(mode, 0x509u, 1u) != 0u;
}

SG void gfx_pro_shoot_preshoot_set(uint32_t value) {
    FN(0x011718D0u, uint32_t)(!value && sg_pre_wanted() ? 1u : value);
}

/* Not while stock leaves the shooting view. g->pre stays as it is then, so the next ordinary event does it. */
SG static void sg_pre_update(void) {
    ShootGate *g = &g_shoot_gate;
    uint32_t want;
    if (!sg_still() || R8(UI_NEXT) || g->phase || g->bulb || sg_exposing() ||
        FN(0x01158E40u, uint32_t)(SG_S1)) return;
    want = sg_pre_wanted();
    if (g->pre == want + 1u || (!g->pre && !want)) return;
    g->pre = (uint8_t)(want + 1u);
    /* Stock settings refresh. It reaches the hooked setter by itself. */
    FN(0x01195BA0u, uint32_t)(0u);
}

SG void gfx_pro_shoot_gate(volatile uint32_t *ev) {
    uint32_t id = ev[0], sub = ev[1];
    volatile uint16_t *mod = (volatile uint16_t *)(ev + 2);
    ShootGate *g = &g_shoot_gate;
    if (id == SG_EV_DONE && sub == SG_SNAP_ID) {
        ev[0] = 0u;
        if (g->phase == 1u) sg_flush(0u);
    } else if (id == SG_EV_TIMER) {
        ev[0] = 0u;
        sg_on_timer(sub);
    } else if (id == SG_EV_KEY) {
        if (g->replay) --g->replay;
        ev[0] = 0u;
        if (!sg_on_key(sub, 0u)) {
            ev[0] = sub & 0xFFu;
            ev[1] = 0u;
            *mod = (uint16_t)(sub & SG_MOD);
        }
    } else if (gfx_pro_soft_sleep_get_state() != PRO_SS_STATE_AWAKE ||
               id == PRO_SS_EVT_KEY_POWER || id == PRO_SS_EVT_KEY_POWER_ALT ||
               id == PRO_SS_EVT_TO_BATTERY_END || id == PRO_SS_EVT_TO_THERMAL_LIMIT ||
               id == PRO_SS_EVT_TO_AUTO_POWER_OFF || id == PRO_SS_EVT_TO_ZOOM_AUTO_PWROFF ||
               id == PRO_SS_EVT_TO_STUDIO_ECO_START || id == PRO_SS_EVT_KEY_PLAY) {
#ifdef PRO_CAPTURE_MERGE
        sg_series_end(PRO_CAP_STOPPED);     /* no further press. The event itself goes on as it is */
        /* And no new series before the button is let go. With the modes OFF nothing is written here. */
        if (pro_ser_mode() && gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_AWAKE) g->off = 1u;
#endif
        return; /* wake keys, power, battery, heat, sleep and Playback events: hands off */
    } else if (id == SG_S1 || id == SG_S2) {
        uint32_t m = *mod & SG_MOD;
        if (m == 0u || m == SG_REL) {
            /* The real button has sub code 0. Stock tests 0x100..0x1B0 for keys
             * that software made (0x0211F354); those stay untouched. */
            if (!sub && sg_on_key(id | m, 1u)) ev[0] = 0u;
        } else if (g->phase || g->bulb) ev[0] = 0u;
    } else {
#ifdef PRO_CAPTURE_MERGE
        if (sg_series_leaves(id)) {
            sg_series_end(PRO_CAP_STOPPED);
            if (pro_ser_mode()) g->off = 1u;
        }
#endif
        sg_pre_update();
    }
}

#ifdef PRO_MOVIE_RAW
/* The unit for compressed RAW hangs: "RESTART THE CAMERA" is on the screen, and a full press takes no photo. Its release is kept
 * from stock too, because stock never saw the press. Half press, movie start, power and all other keys go on. */
SG static void sg_no_photo(volatile uint32_t *ev) {
    static uint32_t kept;           /* UI task only */
    uint32_t m = *(volatile uint16_t *)(ev + 2) & SG_MOD;
    if (ev[0] != SG_S2) return;
    if (m == SG_REL) { if (kept) { kept = 0u; ev[0] = 0u; } }
    else if (!pro_movie_raw_broken()) kept = 0u;
    else if (sg_still() && gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_AWAKE) { kept = 1u; ev[0] = 0u; }
}
#endif

/* Target of the UI event call at 0x020ACB0C. The sleep hook reads the event
 * from the same buffer and then runs the stock handler, so an event the gate
 * leaves alone reaches it unchanged. A consumed one arrives as "no event". */
SG void gfx_pro_shoot_ui_event(void) {
#ifdef PRO_MOVIE_RAW
    sg_no_photo((volatile uint32_t *)(uintptr_t)PRO_SS_FW_UI_EVENT_BUF_ADDR);
#endif
#ifdef PRO_MULTIFRAME
    /* Multi-frame capture reads the real key or power event and gives its
     * borrowed picture planes back. It never changes the event. */
    pro_mf_ui(R32(PRO_SS_FW_UI_EVENT_BUF_ADDR), R16(PRO_SS_FW_UI_EVENT_BUF_ADDR + 8u));
#endif
#ifdef PRO_SHOOTING
    gfx_pro_shoot_gate((volatile uint32_t *)(uintptr_t)PRO_SS_FW_UI_EVENT_BUF_ADDR);
#ifdef PRO_MOVIE_RAW
    sg_no_photo((volatile uint32_t *)(uintptr_t)PRO_SS_FW_UI_EVENT_BUF_ADDR);      /* a press the gate held back */
#endif
#endif
    gfx_pro_soft_sleep_ui_event_hook();
}

/* 0x0239BB00 picks the still sensor request: 1 = 16-bit, 21 = 14-bit. The
 * same function already returns 41 (12-bit, full frame) with flag 0 when the
 * service setting asks for it, so later stages take it from their tables. */
SG static uint32_t sg_fast(void) {
    uint32_t r = row(PRO_MENU_ES_FAST_PRESHOT);
    return (r == 1u || r == 3u) && R8(IN_TYPE) == 1u && R8(IN_BASE + 4u) != 0u && sg_still();
}

/* What a choice of ES FAST / PRESHOT does with the shutter type, drive and mode as they are now:
 * 1 = 12-bit RAW, 2 = stock's pre-shoot drive. For the menu. Only reads, like stock's drive decision 0x011884DC,
 * where setting 0x608 is 3 for CH and 4 for CL. The drive number is 1 for both. */
SG uint32_t gfx_pro_shoot_es_effect(uint32_t choice) {
    if (R8(IN_TYPE) != 1u) return 0u;
    uint32_t pre = choice >= 2u && FN(0x01021470u, uint32_t, uint32_t)(0x608u, 0u) == 3u &&
                   FN(0x010259D4u, uint32_t, uint32_t, uint32_t)(R8(IN_BASE), 0x509u, 1u) != 0u;
    return ((choice & 1u) && R8(IN_BASE + 4u) ? 1u : 0u) | (pre ? 2u : 0u);
}

SG uint32_t gfx_pro_shoot_request(uint32_t request, uint32_t special, uint8_t *flag) {
    if (request != 21u || special || !flag || !sg_fast()) return request;
    *flag = 0u;
    return 41u;
}

/* Drawing task. Stock's bulb clock counts its own redraws. While our timer runs it
 * shows what is left of that timer, the one that ends the exposure. */
__attribute__((used)) SG uint32_t gfx_pro_shoot_bulb_clock(uint32_t stock_seconds) {
    uint32_t ms = __atomic_load_n(&g_shoot_gate.bulb_ms, __ATOMIC_ACQUIRE);
    static uint32_t from, last, over;     /* drawing task only */
    uint32_t start = g_shoot_gate.bulb_from, ticks = R32(0x0005C104u) - start;
    if (start != from) { from = start; last = over = 0u; }
    /* Our timer is over and stock counts from the start again: another exposure, not ours. */
    if (!g_shoot_gate.bulb && (stock_seconds < last || stock_seconds + 5u < ticks / 100u)) over = 1u;
    last = stock_seconds;
    if (!ms || over) return stock_seconds;
    return pro_shoot_bulb_left(ms, ticks);
}

/* From 0x03C42A88, on to 0x03C42A98. Does what the four instructions there do. r1 is the text, r2 the format.
 * Stock has saved lr. Too far away for a direct call. */
__attribute__((naked)) void gfx_pro_tramp_bulb_clock(void) {
    __asm__ volatile(
        "movw  r3, #0x7c2c\n"
        "movt  r3, #0x03ab\n"
        "ldr   r0, [r3, #0x624]\n"
        "push  {r1, lr}\n"
        "bl    gfx_pro_shoot_bulb_clock\n"
        "pop   {r1, lr}\n"
        "mov   r2, #0\n"
        "movw  r3, #0x7c2c\n"
        "movt  r3, #0x03ab\n"
        "movw  r12, #0x2a98\n"
        "movt  r12, #0x03c4\n"
        "bx    r12\n");
}

__attribute__((naked)) void gfx_pro_tramp_shoot_request(void) {
    __asm__ volatile(
        "push  {r1, r2, r3, lr}\n"
        "adr   lr, 1f\n"
        ".word 0xE92D48F0\n"                /* push {r4-r7, r11, lr} */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0239BB04\n"
        "1:\n"
        "ldr   r1, [sp]\n"
        "ldr   r2, [sp, #4]\n"
        "bl    gfx_pro_shoot_request\n"
        "pop   {r1, r2, r3, pc}\n");
}
#endif

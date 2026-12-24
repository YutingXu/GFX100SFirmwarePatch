/* SPDX-License-Identifier: GPL-2.0-only
 * Compiled by test_wifi_sleep.py. Bind the UI wrapper to a private event
 * and dispatch callback. The state machine uses the host HAL throughout. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define PRO_SS_HOST_TEST
#define PRO_SOFT_SLEEP_HOST_TEST
#include "pro_soft_sleep.h"

static struct { uint32_t id, sub; uint16_t flags; } event;
static unsigned dispatched, delivered, usb;
static uint8_t ss_hw_is_usb_host_active(void) { return usb; }
static void dispatch(void) { ++dispatched; delivered = event.id; }
typedef void (*ss_fw_void_void_fn)(void);
#undef PRO_SS_FW_UI_EVENT_BUF_ADDR
#undef PRO_SS_FW_UI_EVENT_STOCK_CALLEE
#define PRO_SS_FW_UI_EVENT_BUF_ADDR ((uintptr_t)&event)
#define PRO_SS_FW_UI_EVENT_STOCK_CALLEE dispatch
/* The multi-frame module has its own replay. */
static unsigned mf_events;
void pro_mf_ui(uint32_t event, uint32_t modifiers) { (void)event; (void)modifiers; ++mf_events; }
#include "sleep.inc"

static GfxProSoftSleepHwSnapshot snap;
static struct Trace {
    unsigned reads, mode, stock, stock_mode, rearms, panel_off, restored;
    unsigned eco_on, eco_off, cold, badge_on, badge_off;
    unsigned panel_on, interrupt, eco_interrupt;
    int panel_rc;
} t;
static void read_snap(uint8_t mode, GfxProSoftSleepHwSnapshot *out) {
    ++t.reads;
    t.mode = mode;
    *out = snap;
    out->ui_mode = mode;
}
static int stock_apo(uint8_t mode) { ++t.stock; t.stock_mode = mode; return 1; }
static void rearm(void) { ++t.rearms; }
static int panels(uint32_t target, uint32_t state) {
    /* An enqueue is still pending. Do not publish success before the result. */
    if (state == PRO_SS_LCDEVF_STATE_OFF) {
        assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_ENTERING);
        assert(target == PRO_SS_LCDEVF_TARGET_BOTH);
        ++t.panel_off;
    } else {
        assert(gfx_pro_soft_sleep_is_sleeping());
        assert(state == PRO_SS_LCDEVF_STATE_ON && !t.restored);
        ++t.panel_on;
        if (!t.panel_rc) t.restored = target;
    }
    if (t.interrupt) {
        uint32_t id = t.interrupt;
        GfxProSoftSleepEventAction result = gfx_pro_soft_sleep_handle_ui_event(
            &id, 0, PRO_SS_MOD_KEY_RELEASE);
        assert(id == t.interrupt);
        assert(result == PRO_SS_EV_COLD_OFF_SWITCH || result == PRO_SS_EV_COLD_OFF_CRITICAL);
    }
    return t.panel_rc;
}
static void eco(int enable) {
    if (!enable) { ++t.eco_off; return; }
    ++t.eco_on;
    if (t.eco_interrupt) {
        assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_ENTERING);
        uint32_t id = t.eco_interrupt;
        gfx_pro_soft_sleep_handle_ui_event(&id, 0, 0);
        assert(id == t.eco_interrupt);
    }
}
static void cold(uint8_t reason) {
    assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_COLD_SHUTDOWN);
    t.cold = reason;
}
static void badge(void) {
    if (gfx_pro_soft_sleep_should_draw_toplcd_badge()) ++t.badge_on;
    else ++t.badge_off;
}
static GfxProSoftSleepStats stats(void) {
    GfxProSoftSleepStats s;
    gfx_pro_soft_sleep_get_stats(&s);
    return s;
}
static void reset(void) {
    static const GfxProSoftSleepHalOps ops = {read_snap,stock_apo,rearm,panels,eco,cold,badge};
    t = (struct Trace){0};
    snap = (GfxProSoftSleepHwSnapshot){.batt_soc_pct=80,.batt_gauge_valid=1,
                                      .batt_temp_c=25,.lcd_panel_on=1,.bat_therm_warn=2};
    dispatched = delivered = usb = 0;
    gfx_pro_soft_sleep_init();
    gfx_pro_soft_sleep_set_hal(&ops);
    assert(gfx_pro_soft_sleep_is_enabled() && gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_AWAKE);
}

static void ui(unsigned id, unsigned mod, unsigned expect) {
    unsigned before = dispatched;
    event.id = id;
    event.sub = 0x76543210;
    event.flags = mod;
    gfx_pro_soft_sleep_ui_event_hook();
    assert(event.sub == 0x76543210 && event.flags == mod);
    assert(event.id == expect && delivered == expect && dispatched == before+1);
}

static void wrappers(void) {
    static int (*const entry[])(void) = {
        gfx_pro_soft_sleep_wrap_apo_rec, gfx_pro_soft_sleep_wrap_apo_play,
        gfx_pro_soft_sleep_wrap_apo_setup_rec, gfx_pro_soft_sleep_wrap_apo_setup_play
    };
    for (unsigned m = 0; m < 4; ++m) {
        reset();
        gfx_pro_soft_sleep_set_enabled(0);
        assert(entry[m]() == 1 && t.stock == 1 && t.stock_mode == 3+m);
        ui(PRO_SS_EVT_KEY_S1,0,PRO_SS_EVT_KEY_S1);
        ui(PRO_SS_EVT_KEY_S2,0,PRO_SS_EVT_KEY_S2);
        ui(PRO_SS_EVT_KEY_S2,PRO_SS_MOD_KEY_RELEASE,PRO_SS_EVT_KEY_S2);
        ui(PRO_SS_EVT_KEY_S1,PRO_SS_MOD_KEY_RELEASE,PRO_SS_EVT_KEY_S1);
        assert(!stats().wake_count && !t.rearms);
        assert(!t.reads && !t.panel_off && stats().last_bypass_reason == PRO_SS_BYPASS_DISABLED);
        for (unsigned mask = 0; mask < 4; ++mask) {
            reset();
            snap.lcd_panel_on = mask&1;
            snap.evf_panel_on = mask>>1;
            assert(entry[m]() == 1 && t.mode == 3+m && gfx_pro_soft_sleep_is_sleeping());
            assert(entry[m]() == 1 && t.reads == 1 && t.panel_off == 1 && t.badge_on == 1);
            assert(t.eco_on == (m == 0) && stats().double_trigger_ignored_count == 1);
            ui(PRO_SS_EVT_KEY_S1,PRO_SS_MOD_KEY_RELEASE,PRO_SS_EVT_KEY_S1);
            ui(PRO_SS_EVT_TO_AUTO_POWER_OFF,0,PRO_SS_EVT_TO_AUTO_POWER_OFF);
            assert(gfx_pro_soft_sleep_is_sleeping() && !t.restored);
            ui(PRO_SS_EVT_KEY_S1,0,PRO_SS_EVT_KEY_S1);
            assert(!gfx_pro_soft_sleep_is_sleeping() && !gfx_pro_soft_sleep_should_draw_toplcd_badge());
            assert(t.restored == (mask ? mask : 1) && t.eco_off == t.eco_on);
            assert(t.badge_off == 1 && t.rearms == 1 && stats().wake_s1_count == 1);
            assert(!t.stock && !t.cold && stats().wake_count == 1);
        }
    }
}

static void keys(void) {
    static const unsigned pass[] = {PRO_SS_EVT_KEY_S2,PRO_SS_EVT_KEY_PLAY,
                                    PRO_SS_EVT_KEY_EYE_SENSOR,PRO_SS_EVT_KEY_EVF_LCD};
    for (unsigned i = 0; i < sizeof pass/sizeof pass[0]; ++i) {
        reset();
        snap.studio_eco_active = 1;
        gfx_pro_soft_sleep_wrap_apo_rec();
        ui(pass[i],0,pass[i]);
        assert(stats().last_wake_ev_id == pass[i] && !t.eco_on && !t.eco_off);
    }
    reset();
    gfx_pro_soft_sleep_wrap_apo_play();
    ui(PRO_SS_EVT_KEY_EXE_OK,0,PRO_SS_EVT_NONE);
    assert(t.restored && stats().last_wake_ev_id == PRO_SS_EVT_KEY_EXE_OK);
    ui(PRO_SS_EVT_KEY_EXE_OK,0,PRO_SS_EVT_KEY_EXE_OK);
    ui(PRO_SS_EVT_TO_STUDIO_ECO_START,0,PRO_SS_EVT_TO_STUDIO_ECO_START);
    usb = 1;
    ui(PRO_SS_EVT_TO_STUDIO_ECO_START,0,PRO_SS_EVT_NONE);
    reset();
    GfxProSoftSleepConfig cfg;
    gfx_pro_soft_sleep_get_config(&cfg);
    cfg.wake_on_eye_sensor = cfg.swallow_non_s1_wake_key = cfg.show_toplcd_badge = 0;
    gfx_pro_soft_sleep_set_config(&cfg);
    gfx_pro_soft_sleep_wrap_apo_rec();
    ui(PRO_SS_EVT_KEY_EYE_SENSOR,0,PRO_SS_EVT_KEY_EYE_SENSOR);
    assert(gfx_pro_soft_sleep_is_sleeping() && !gfx_pro_soft_sleep_should_draw_toplcd_badge());
    ui(0x2010,0,0x2010);
    assert(t.restored && !t.badge_on && !t.badge_off);
}

static void priority(void) {
    for (unsigned mode = 3; mode <= 6; ++mode) {
        reset();
        snap.sd_write_active = PRO_SS_SD_UNKNOWN;
        assert(gfx_pro_soft_sleep_handle_apo_timeout(mode) == PRO_SS_APO_PASSTHROUGH_COLD);
        assert(t.stock == 1 && t.stock_mode == mode && !t.rearms && !t.panel_off);
        assert(stats().last_bypass_reason == PRO_SS_BYPASS_SD_UNKNOWN);
        assert(!gfx_pro_soft_sleep_is_sleeping());
        snap.ui_mode_busy = 1;
        assert(gfx_pro_soft_sleep_handle_apo_timeout(mode) == PRO_SS_APO_DEFERRED_BUSY);
        assert(t.rearms == 1 && t.stock == 1 && !t.panel_off);
    }
    for (unsigned i = 0; i < 4; ++i) {
        reset();
        uint8_t *busy[] = {&snap.sd_write_active,&snap.movie_rec_active,
                           &snap.ui_submode_lock,&snap.ui_mode_busy};
        *busy[i] = 1;
        assert(gfx_pro_soft_sleep_handle_apo_timeout(3) == PRO_SS_APO_DEFERRED_BUSY);
        assert(t.rearms == 1 && !t.stock && !t.panel_off && stats().deferred_busy_count == 1);
    }
    reset();
    assert(gfx_pro_soft_sleep_handle_apo_timeout(PRO_SS_UI_MODE_WIFI) == PRO_SS_APO_PASSTHROUGH_COLD);
    assert(t.stock == 1 && stats().last_bypass_reason == PRO_SS_BYPASS_UNSUPPORTED_UI);
    for (unsigned i = 0; i < 8; ++i) {
        reset();
        snap.movie_rec_active = 1;
        snap.sd_write_active = PRO_SS_SD_UNKNOWN;
        switch (i) {
        case 0: snap.key_power_off_latched = 1; break;
        case 1: snap.batt_therm_sts = 2; break;
        case 2: snap.pwb_therm_warn = 1; break;
        case 3: snap.batt_temp_c = 50; snap.external_power_active = 1; break;
        case 4: snap.batt_gauge_valid = 0; break;
        case 5: snap.batt_soc_pct = 10; break;
        case 6: snap.batt_sts = PRO_SS_BATT_STS_PREEND; break;
        case 7: snap.batt_sts = PRO_SS_BATT_STS_END; break;
        }
        assert(gfx_pro_soft_sleep_handle_apo_timeout(4) == PRO_SS_APO_PASSTHROUGH_COLD);
        assert(t.stock == 1 && !t.rearms && !t.panel_off && !t.eco_on);
        assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_COLD_SHUTDOWN);
        unsigned reason = i == 0 ? PRO_SS_BYPASS_PHYSICAL_SWITCH :
                          i < 4 ? PRO_SS_BYPASS_THERMAL_LIMIT : PRO_SS_BYPASS_LOW_BATTERY;
        assert(stats().last_bypass_reason == reason);
    }
    reset();
    snap.batt_soc_pct = 2;
    snap.external_power_active = 1;
    assert(gfx_pro_soft_sleep_handle_apo_timeout(3) == PRO_SS_APO_ENTERED_SOFT_SLEEP);
    snap.external_power_active = 0;
    snap.batt_soc_pct = 6;
    ui(0,0,0);
    assert(gfx_pro_soft_sleep_is_sleeping());
    snap.batt_soc_pct = 5;
    ui(0,0,0);
    assert(t.cold == PRO_SS_BYPASS_LOW_BATTERY && t.eco_off && !t.restored);
}

static void critical(void) {
    const unsigned shutdown[] = {PRO_SS_EVT_KEY_POWER,PRO_SS_EVT_KEY_POWER_ALT,
                                 PRO_SS_EVT_TO_BATTERY_END,PRO_SS_EVT_TO_THERMAL_LIMIT};
    for (unsigned i = 0; i < 2; ++i) {
        reset();
        snap.sd_write_active = PRO_SS_SD_UNKNOWN;
        ui(shutdown[i], 0, shutdown[i]);
        assert(!t.reads && !t.stock && !t.rearms && !t.panel_off);
    }
    for (unsigned i = 0; i < 4; ++i) {
        reset();
        gfx_pro_soft_sleep_wrap_apo_rec();
        ui(shutdown[i],0,shutdown[i]);
        assert(!t.cold && !t.restored && t.eco_off && !stats().wake_count);
        assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_COLD_SHUTDOWN);
        assert(!gfx_pro_soft_sleep_should_draw_toplcd_badge());
        assert(stats().last_bypass_reason == (i < 2 ? PRO_SS_BYPASS_PHYSICAL_SWITCH :
               i == 2 ? PRO_SS_BYPASS_LOW_BATTERY : PRO_SS_BYPASS_THERMAL_LIMIT));
    }
    for (unsigned i = 0; i < 2; ++i) {
        reset();
        snap.batt_soc_pct = 11;
        snap.batt_temp_c = 49;
        gfx_pro_soft_sleep_wrap_apo_rec();
        if (i) snap.key_power_off_latched = 1;
        else snap.pwb_therm_warn = 1;
        ui(PRO_SS_EVT_KEY_S1,0,PRO_SS_EVT_KEY_S1);
        assert(t.cold == (i ? PRO_SS_BYPASS_PHYSICAL_SWITCH : PRO_SS_BYPASS_THERMAL_LIMIT));
        assert(!t.restored && t.eco_off && !stats().wake_count);
    }
}

static void rejected_panels(void) {
    const unsigned wake[] = {PRO_SS_EVT_KEY_S1, PRO_SS_EVT_KEY_S2, PRO_SS_EVT_KEY_PLAY,
                             PRO_SS_EVT_KEY_EVF_LCD, PRO_SS_EVT_KEY_EYE_SENSOR, PRO_SS_EVT_KEY_EXE_OK};
    for (unsigned mode = 3; mode <= 6; ++mode) {
        reset();
        t.panel_rc = -255;
        assert(gfx_pro_soft_sleep_handle_apo_timeout(mode) == PRO_SS_APO_PASSTHROUGH_COLD);
        assert(t.panel_off == 1 && t.stock == 1 && t.stock_mode == mode && !t.rearms);
        assert(!t.eco_on && !t.badge_on && !stats().soft_sleep_enter_count);
        assert(stats().last_bypass_reason == PRO_SS_BYPASS_PANEL_REJECTED);
        assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_AWAKE);
        for (unsigned i = 0; i < sizeof(wake)/sizeof(wake[0]); ++i) {
            reset();
            snap.evf_panel_on = 1;
            snap.lcd_panel_on = 0;
            assert(gfx_pro_soft_sleep_handle_apo_timeout(mode) == PRO_SS_APO_ENTERED_SOFT_SLEEP);
            t.panel_rc = -255;
            ui(wake[i], 0, PRO_SS_EVT_NONE);
            assert(gfx_pro_soft_sleep_is_sleeping() && gfx_pro_soft_sleep_should_draw_toplcd_badge());
            assert(t.panel_on == 1 && !t.restored && !t.eco_off && !t.badge_off && !t.rearms);
            assert(!stats().wake_count && !stats().wake_s1_count && !stats().last_wake_ev_id);
            assert(stats().saved_panel_mask == PRO_SS_LCDEVF_TARGET_EVF);
            assert(stats().studio_eco_owned == (mode == 3));
            t.panel_rc = 0;
            ui(0, 0, 0);
            ui(PRO_SS_EVT_KEY_S1, PRO_SS_MOD_KEY_RELEASE, PRO_SS_EVT_KEY_S1);
            assert(t.panel_on == 1);
            ui(PRO_SS_EVT_KEY_S1, 0, PRO_SS_EVT_KEY_S1);
            assert(t.panel_on == 2 && t.restored == PRO_SS_LCDEVF_TARGET_EVF);
            assert(!gfx_pro_soft_sleep_is_sleeping() && stats().wake_count == 1);
            assert(t.rearms == 1 && t.badge_off == 1 && t.eco_off == (mode == 3));
        }
    }
    /* Inject a concurrent shutdown inside the panel callback. Both the
     * successful and failed enqueue result must leave shutdown in control. */
    const unsigned stop[] = {PRO_SS_EVT_KEY_POWER, PRO_SS_EVT_KEY_POWER_ALT,
                             PRO_SS_EVT_TO_THERMAL_LIMIT, PRO_SS_EVT_TO_BATTERY_END};
    for (unsigned i = 0; i < sizeof(stop)/sizeof(stop[0]); ++i)
    for (unsigned fail = 0; fail < 2; ++fail)
    for (unsigned waking = 0; waking < 2; ++waking) {
        reset();
        if (waking) gfx_pro_soft_sleep_wrap_apo_rec();
        t.interrupt = stop[i];
        t.panel_rc = fail ? -255 : 0;
        if (waking) ui(PRO_SS_EVT_KEY_S1, 0, PRO_SS_EVT_NONE);
        else assert(gfx_pro_soft_sleep_handle_apo_timeout(3) == PRO_SS_APO_SUPERSEDED);
        assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_COLD_SHUTDOWN);
        assert(!t.stock && !t.rearms && !stats().wake_count && !t.badge_off);
        assert(t.eco_on == waking && t.eco_off == waking && t.panel_on == waking);
        assert(stats().soft_sleep_enter_count == waking);
    }
    for (unsigned i = 0; i < sizeof(stop)/sizeof(stop[0]); ++i) {
        reset();
        t.eco_interrupt = stop[i];
        assert(gfx_pro_soft_sleep_handle_apo_timeout(3) == PRO_SS_APO_SUPERSEDED);
        assert(gfx_pro_soft_sleep_get_state() == PRO_SS_STATE_COLD_SHUTDOWN);
        assert(t.eco_on == 1 && t.eco_off == 1 && !t.panel_on && !t.rearms);
        assert(!stats().studio_eco_owned && !stats().toplcd_refresh_pending);
        assert(!stats().soft_sleep_enter_count && !t.badge_on && !t.stock);
    }
    reset();
    snap.evf_panel_on = 1;
    snap.lcd_panel_on = 0;
    t.eco_interrupt = PRO_SS_EVT_KEY_S1;
    assert(gfx_pro_soft_sleep_handle_apo_timeout(3) == PRO_SS_APO_ENTERED_SOFT_SLEEP);
    assert(!t.panel_on && stats().studio_eco_owned && stats().toplcd_refresh_pending);
    ui(PRO_SS_EVT_KEY_S1, 0, PRO_SS_EVT_KEY_S1);
    assert(t.restored == PRO_SS_LCDEVF_TARGET_EVF && t.eco_off == 1 && t.badge_off == 1);
    reset();
    gfx_pro_soft_sleep_wrap_apo_rec();
    t.panel_rc = -30;
    uint32_t id = PRO_SS_EVT_KEY_EXE_OK;
    assert(gfx_pro_soft_sleep_handle_ui_event(&id, 0, 0) == PRO_SS_EV_WAKE_REJECTED);
    assert(!id && gfx_pro_soft_sleep_is_sleeping() && !stats().wake_count && !t.rearms);
    puts("Rejected entry x4, user-initiated retry x24, shutdown interrupt x16,"
         " eco interrupt x5 and rejected generic key passed");
}

static void badge_bounds(void) {
    uint8_t pixels[PRO_SS_DOTLCD_STRIDE*PRO_SS_DOTLCD_HEIGHT] = {0};
    gfx_pro_soft_sleep_stamp_toplcd_badge(pixels);
    unsigned ink = 0;
    for (unsigned y = 0; y < 230; ++y) for (unsigned x = 0; x < 304; ++x) {
        unsigned offset = (229-y)*38 + (303-x)/8;
        if (pixels[offset] & (128u >> ((303-x)%8))) {
            assert(x >= 76 && x <= 227 && y >= 5 && y <= 21);
            ++ink;
        }
    }
    assert(ink > 1500 && ink < 2500);
}

int main(void) {
    wrappers();
    keys();
    priority();
    critical();
    rejected_panels();
    badge_bounds();
    puts("Mock APO wrappers, event dispatch, panel restoration, busy and critical gates, badge passed");
}

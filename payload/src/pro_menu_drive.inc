/* SPDX-License-Identifier: GPL-2.0-only
 * LIVE ND, HDR MERGE and STAR TRAILS as Drive modes. Included by pro_native_menus.c.
 *
 * Stock draws a Drive list of up to ten rows and nothing at all from eleven. It has eight. LIVE ND
 * has a row, and the other two are choices on the bars of BKT and MULTI EXPOSURE (pro_menu_fold.h). LIVE GND is no Drive
 * mode: it works together with CH, CL and the brackets, which it would replace here. It is a row of the SHOOTING menu.
 *
 * As in stock, a mode is chosen as soon as the cursor stands on it, its values lie on the bar beside it, and it is left
 * by choosing another mode. There is no OFF. The setting numbers, the groups of the values and what a value does are
 * those of the menu rows these modes had before: this file only calls prepare_option().
 *
 * Under our mode stock is set to the drive the mode works with, through stock's own store: STILL IMAGE, and AE BKT for
 * HDR MERGE. So passing MULTI EXPOSURE on the way leaves nothing of it behind. */
typedef struct { uint8_t value, menu; uint16_t base; } ProDriveMode;    /* base: stock group, its value 0 */
static const ProDriveMode k_drive[] = {
    { PRO_DRV_VAL_BASE,      PRO_MENU_LIVE_ND,      0x5F3u },
    { 0x07u,                 PRO_MENU_DRIVE_SW_DGO, 0x609u },       /* on the bar of BKT */
    { 0x0Au,                 PRO_MENU_STAR_TRAILS,  0x5F3u },       /* on the bar of MULTI EXPOSURE */
};
#define DRIVE_MODES (sizeof(k_drive) / sizeof(k_drive[0]))
static uint8_t s_drive_last[DRIVE_MODES];       /* value to start with, 0 = the first one. Kept until the camera is off */

static const ProDriveMode *drive_of_menu(uint32_t menu) {
    for (uint32_t i = 0; i < DRIVE_MODES; ++i) if (k_drive[i].menu == menu) return &k_drive[i];
    return 0;
}
static const ProDriveMode *drive_of_group(uint16_t group) {
    return group >= PRO_DGRP_BASE && group <= PRO_DGRP_LAST ? drive_of_menu((uint32_t)group - PRO_DGRP_BASE) : 0;
}
static const ProDriveMode *drive_of_value(uint16_t group, uint32_t value) {
    return group == FUJI_DGRP_DRV_MENU && value >= PRO_DRV_VAL_BASE && value <= PRO_DRV_VAL_LAST ? &k_drive[value - PRO_DRV_VAL_BASE] : 0;
}

/* The mode that is on, 0 for none. DRIVE has none of ours for movies. Only the menu is told: a stock key handler
 * (0x01FD3338) asks for the drive as well, and has to hear which stock drive is really set. */
static const ProDriveMode *drive_now(void) {
    if (movie_active()) return 0;
    for (uint32_t i = 0; i < DRIVE_MODES; ++i)
        if (mode_offered(k_drive[i].menu) && gfx_pro_native_menus_get_val(k_drive[i].menu)) return &k_drive[i];
    return 0;
}

/* The setting that keeps this mode from working, or PRO_NO_MENU. The bar then names it in place of the values. */
static uint32_t drive_blocked_by(uint32_t menu) {
#ifdef PRO_SAVED_SERIES
    (void)menu;
#else
    if (menu == PRO_MENU_LIVE_ND) {
        if (gfx_pro_native_menus_get_val(PRO_MENU_BULB_TIMER) || gfx_pro_native_menus_get_val(PRO_MENU_EXT_SHUTTER))
            return PRO_MENU_BULB_TIMER;
        if (gfx_pro_native_menus_get_val(PRO_MENU_ES_FAST_PRESHOT) >= 2u) return PRO_MENU_ES_FAST_PRESHOT;
    }
#endif
    return PRO_NO_MENU;
}

/* What the bar of this mode has the cursor on. */
static uint32_t drive_value(const ProDriveMode *d) {
    const uint32_t by = drive_blocked_by(d->menu), on = gfx_pro_native_menus_get_val(d->menu), last = s_drive_last[d - k_drive];
    if (by != PRO_NO_MENU) return PRO_BLOCKED + by;
    return on ? on : last ? last : 1u;
}

static uint32_t menu_option_available(uint32_t idx, uint32_t val);
/* 0 = can be chosen, 3 = not on the bar. */
static uint32_t drive_value_pred(const ProDriveMode *d, uint32_t v) {
    const uint32_t by = drive_blocked_by(d->menu);
    if (by != PRO_NO_MENU) return v == PRO_BLOCKED + by ? 0u : 3u;
    return v && menu_option_available(d->menu, v) ? 0u : 3u;
}

static uint32_t prepare_option(uint32_t idx, uint32_t val);
static void drive_off(const ProDriveMode *but) {
    for (uint32_t i = 0; i < DRIVE_MODES; ++i) {
        if (&k_drive[i] == but || !gfx_pro_native_menus_get_val(k_drive[i].menu)) continue;
        (void)prepare_option(k_drive[i].menu, 0u);
        __atomic_store_n(&g_pro_menu_state.values[k_drive[i].menu], 0u, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
    }
    pro_menu_dmb_sy();
}

/* A mode or one of its values was chosen. */
static uint32_t drive_store(const ProDriveMode *d, uint32_t v) {
    if (!v) {                                                           /* no list offers it, the replays use it */
        if (gfx_pro_native_menus_get_val(d->menu)) drive_off(0);
        return 1u;
    }
    if (drive_value_pred(d, v)) return 1u;
#if defined(__arm__)
    ((void (*)(uint32_t, uint32_t))0x0215DEBCu)(d->base, 0u);           /* comes back here as a stock mode: all of ours off */
#endif
    drive_off(d);
    if (v >= PRO_BLOCKED || !prepare_option(d->menu, v)) return 1u;
    s_drive_last[d - k_drive] = (uint8_t)v;
    __atomic_store_n(&g_pro_menu_state.values[d->menu], (uint8_t)v, __ATOMIC_RELEASE);
    __atomic_or_fetch(&g_pro_menu_state.dirty_mask[d->menu >> 5], 1u << (d->menu & 31u), __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
    pro_menu_dmb_sy();
    return 1u;
}
static uint32_t drive_store_menu(uint32_t menu, uint32_t v) { return drive_store(drive_of_menu(menu), v); }

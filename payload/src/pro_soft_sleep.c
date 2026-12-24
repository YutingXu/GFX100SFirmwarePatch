/*
 * GFX100S (Firmware 2.13) DRAM-Preserving Soft-Sleep Engine (`pro_soft_sleep.c`)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-mcpu=cortex-a7 -mfpu=vfpv4-d16
 * -mfloat-abi=softfp -marm -Os -ffreestanding -fno-builtin -Wall -Wextra -Werror`):
 *   - ZERO NEON (`0xF2/F3/F4`), ZERO `D16..D31` / `Q8..Q15`, ZERO VFP usage
 *   - ZERO libc / `*UND*`, ZERO 64-bit EABI division (`__aeabi_uldivmod`)
 *   - ZERO NAND/NOR flash writes, ZERO stock BKUP NVRAM writes
 */

#include "pro_soft_sleep.h"
#ifdef PRO_FEATURE_TESTS
#include "pro_live_nd_dgo_hook.h"
#endif
#ifdef PRO_SHUTTER_TRACE
#include "pro_shutter_release.h"
#endif
#include "pro_ab_slots.h"
#ifndef PRO_SHARED_STATE
#if defined(__arm__) && !defined(PRO_SS_HOST_TEST)
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#else
#define PRO_SHARED_STATE
#endif
#endif

#if defined(__arm__)
#define PRO_SS_TARGET __attribute__((target("no-neon,no-d32")))
#else
#define PRO_SS_TARGET
#endif

#if defined(__GNUC__) || defined(__clang__)
#define PRO_SS_NOINLINE __attribute__((noinline))
#else
#define PRO_SS_NOINLINE
#endif

/* =========================================================================
 * Freestanding Memory Helpers (Guaranteed 0 NEON & 0 *UND* memcpy/memset)
 * ========================================================================= */
PRO_SS_TARGET PRO_SS_NOINLINE
static void ss_copy_bytes(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n > 0u) {
        *d++ = *s++;
        --n;
        __asm__ volatile("" ::: "memory");
    }
}

PRO_SS_TARGET PRO_SS_NOINLINE
static void ss_zero_bytes(void *dst, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n > 0u) {
        *d++ = 0u;
        --n;
        __asm__ volatile("" ::: "memory");
    }
}

/* =========================================================================
 * Compact 5x7 Glyphs for `[ SOFT SLEEP ]` Top Sub-LCD Pill (Only 8 Glyphs!)
 * Called ONLY on `TSK_DOTLCD` via `gfx_pro_soft_sleep_stamp_toplcd_badge()`.
 * ========================================================================= */
typedef struct SsGlyph5x7 {
    char    ch;
    uint8_t col[5];
} SsGlyph5x7;

static const SsGlyph5x7 k_ss_glyphs[] = {
    { 'S', { 0x26u, 0x49u, 0x49u, 0x49u, 0x32u } },
    { 'O', { 0x3Eu, 0x41u, 0x41u, 0x41u, 0x3Eu } },
    { 'F', { 0x7Fu, 0x09u, 0x09u, 0x09u, 0x01u } },
    { 'T', { 0x01u, 0x01u, 0x7Fu, 0x01u, 0x01u } },
    { 'L', { 0x7Fu, 0x40u, 0x40u, 0x40u, 0x40u } },
    { 'E', { 0x7Fu, 0x49u, 0x49u, 0x49u, 0x41u } },
    { 'P', { 0x7Fu, 0x09u, 0x09u, 0x09u, 0x06u } },
    { ' ', { 0x00u, 0x00u, 0x00u, 0x00u, 0x00u } }
};

PRO_SS_TARGET
static const uint8_t *ss_lookup_glyph(char c)
{
    uint32_t i;
    for (i = 0u; i < (uint32_t)(sizeof(k_ss_glyphs) / sizeof(k_ss_glyphs[0])); ++i) {
        if (k_ss_glyphs[i].ch == c) {
            return k_ss_glyphs[i].col;
        }
    }
    return k_ss_glyphs[7].col;
}

/* Plot 1 logical pixel into 304x230 180-deg-rotated 1-bit `TSK_DOTLCD` FB */
PRO_SS_TARGET
static void ss_dotlcd_put_px(uint8_t *fb_rot180, uint32_t x, uint32_t y, uint8_t ink)
{
    uint32_t rx, ry, byte_idx;
    uint8_t mask;
    if (fb_rot180 == NULL || x >= PRO_SS_DOTLCD_WIDTH || y >= PRO_SS_DOTLCD_HEIGHT) {
        return;
    }
    rx = (PRO_SS_DOTLCD_WIDTH - 1u) - x;
    ry = (PRO_SS_DOTLCD_HEIGHT - 1u) - y;
    byte_idx = ry * PRO_SS_DOTLCD_STRIDE + (rx >> 3u);
    mask = (uint8_t)(0x80u >> (rx & 7u));
    if (ink != 0u) {
        fb_rot180[byte_idx] |= mask;
    } else {
        fb_rot180[byte_idx] &= (uint8_t)(~mask);
    }
}

/*
 * Stamps a crisp inverted rounded pill `[ SOFT SLEEP ]` at top-center
 * (`x = 76..227`, `y = 5..21`) of a `TSK_DOTLCD` 304x230 1-bit buffer.
 */
PRO_SS_TARGET
void gfx_pro_soft_sleep_stamp_toplcd_badge(uint8_t *fb_rot180)
{
    static const char k_label[10] = { 'S','O','F','T',' ','S','L','E','E','P' };
    const uint32_t x0 = 76u, x1 = 227u; /* 152 px wide */
    const uint32_t y0 = 5u,  y1 = 21u;  /* 17 px tall */
    uint32_t x, y, i;

    if (fb_rot180 == NULL) {
        return;
    }

    for (y = y0 - 1u; y <= y1 + 1u; ++y) {
        for (x = x0 - 1u; x <= x1 + 1u; ++x) {
            uint8_t inside = (uint8_t)(x >= x0 && x <= x1 && y >= y0 && y <= y1);
            if (inside != 0u) {
                uint32_t dx = (x - x0 < x1 - x) ? (x - x0) : (x1 - x);
                uint32_t dy = (y - y0 < y1 - y) ? (y - y0) : (y1 - y);
                if (dx + dy < 2u) {
                    inside = 0u;
                }
            }
            ss_dotlcd_put_px(fb_rot180, x, y, inside);
        }
    }

    for (i = 0u; i < 10u; ++i) {
        const uint8_t *cols = ss_lookup_glyph(k_label[i]);
        uint32_t gx = 93u + i * 12u;
        uint32_t gy = 10u;
        uint32_t c, r;
        for (c = 0u; c < 5u; ++c) {
            uint8_t bits = cols[c];
            for (r = 0u; r < 7u; ++r) {
                if ((bits & (uint8_t)(1u << r)) != 0u) {
                    ss_dotlcd_put_px(fb_rot180, gx + (c << 1u),      gy + r, 0u);
                    ss_dotlcd_put_px(fb_rot180, gx + (c << 1u) + 1u, gy + r, 0u);
                }
            }
        }
    }
}

/* =========================================================================
 * Default Hardware Abstraction Layer (Live GFX100S v2.13 Silicon on ARMv7)
 * ========================================================================= */
#if defined(__arm__) && !defined(PRO_SOFT_SLEEP_HOST_TEST)
#ifdef PRO_SHUTTER_TRACE
PRO_SS_TARGET
static uint8_t ss_hw_is_still_shutter_ready(void)
{
    uint8_t ui_mode = *(volatile const uint8_t *)(uintptr_t)PRO_SS_FW_UI_MODE_ADDR;
    uint32_t movie_sw = *(volatile const uint32_t *)(uintptr_t)PRO_SS_FW_MOVIE_SW_WORD_ADDR;
    uint16_t last_scr = *(volatile const uint16_t *)(uintptr_t)PRO_SS_FW_LAST_SCR_NO_ADDR;
    if (ui_mode != PRO_SS_UI_MODE_REC) {
        return 0u;
    }
    if (last_scr == PRO_SS_SCR_MOVIE_REC || (movie_sw & PRO_SS_FW_MOVIE_SW_BIT) != 0u) {
        return 0u;
    }
    return 1u;
}
#endif

typedef int      (*ss_fw_int_void_fn)(void);
typedef void     (*ss_fw_void_void_fn)(void);
typedef void     (*ss_fw_void_u32_fn)(uint32_t);
typedef void     (*ss_fw_void_int_fn)(int);
typedef uint32_t (*ss_fw_u32_u32_u32_fn)(uint32_t, uint32_t);
typedef int      (*ss_fw_lcdevf_fn)(uint32_t, uint32_t, void (*)(void));
typedef int32_t  (*ss_fw_dotlcd_upd_fn)(uint32_t, uint32_t, uint32_t,
                                        uint32_t, uint32_t, uint32_t);

PRO_SS_TARGET
static uint8_t ss_hw_is_usb_host_active(void)
{
    /*
     * Verified in GFX100S 2.13 RAM (`0x03380FC8` USB gadget ctx):
     *   - +0x4F8 (`0x033814C0`): mode (2=usb_cls_1, 3=04CB:FF80 vendor/debug, 4="usbcont")
     *   - +0x5C8 (`0x03381590`): link state (0=disconnected, 8..11=linked/active per 0x021B2938)
     *   - +0x5C9 (`0x03381591`): configured (`0x021B24D0()`, 1 on SET_CONFIG @ 0x021B4DE0,
     *                             cleared to 0 on disconnect @ 0x021B4F44)
     * Previous `mode == 4u` check missed 04CB:FF80 (`mode == 3u`) and `mode == 2u`.
     * Dumb PD wall chargers leave both `usb_cfg == 0` and `usb_link == 0`, so Soft-Sleep
     * still works on AC/PD-only charging without a data host.
     */
    uint8_t usb_mode = *(volatile const uint8_t *)(uintptr_t)0x033814C0u;
    uint8_t usb_link = *(volatile const uint8_t *)(uintptr_t)0x03381590u;
    uint8_t usb_cfg  = *(volatile const uint8_t *)(uintptr_t)0x03381591u;
    if (usb_cfg != 0u ||
        (usb_mode >= 2u && usb_mode <= 4u && usb_link >= 8u && usb_link <= 11u)) {
        return 1u;
    }
    return 0u;
}

PRO_SS_TARGET
static void ss_lcdevf_noop_cb(void)
{
    /* Non-NULL completion callback required by stock 0x01252A40 validation */
}

PRO_SS_TARGET
static void ss_hw_read_snapshot(uint8_t apo_ui_mode, GfxProSoftSleepHwSnapshot *out)
{
    const volatile uint8_t *batt_ctx =
        (const volatile uint8_t *)(uintptr_t)PRO_SS_FW_BATT_CTX_ADDR;
    uint32_t therm_base;
    uint32_t slot_off;
    uint32_t raw_soc;
    uint8_t batt_slot;
    uint8_t usbc_valid;
    uint8_t batt_present;
    uint8_t usbc_pd;
    uint32_t movie_sw;
    uint16_t last_scr;

    ss_zero_bytes(out, (uint32_t)sizeof(*out));

    out->ui_mode = *(volatile const uint8_t *)PRO_SS_FW_UI_MODE_ADDR;
    out->ui_submode_lock = *(volatile const uint8_t *)PRO_SS_FW_UI_SUBMODE_LOCK_ADDR;
    out->key_power_off_latched = *(volatile const uint8_t *)PRO_SS_FW_REASON_KEY_PWR_FLAG_ADDR;

    /* The former bytes are old/current bTargetChase4 backup values.
     * A zero cannot establish that either slot has finished writing. */
    out->sd_write_active = PRO_SS_SD_UNKNOWN;

    movie_sw = *(volatile const uint32_t *)PRO_SS_FW_MOVIE_SW_WORD_ADDR;
    last_scr = *(volatile const uint16_t *)PRO_SS_FW_LAST_SCR_NO_ADDR;
    if (last_scr == PRO_SS_SCR_MOVIE_REC ||
        (out->ui_mode == PRO_SS_UI_MODE_REC &&
         (movie_sw & PRO_SS_FW_MOVIE_SW_BIT) != 0u)) {
        out->movie_rec_active = 1u;
    }

    /* Defer Soft-Sleep while any USB-C host data session (04CB:FF80 / MTP / Tether)
     * is enumerated/configured so idle transfers or live debug never sleep ISP/LCD. */
    if (ss_hw_is_usb_host_active() != 0u) {
        out->ui_mode_busy = 1u;
    }

    /* Run stock mode-specific UI/capture/dialog idle predicate when entering APO */
    if (apo_ui_mode == PRO_SS_UI_MODE_REC) {
        int rc = ((ss_fw_int_void_fn)PRO_SS_FW_IDLE_CHECK_REC_FN)();
        if (rc != -1) {
            out->ui_mode_busy = 1u;
        } else {
            uint32_t bt = ((ss_fw_u32_u32_u32_fn)PRO_SS_FW_UI_GET_SETTING_FN)(
                PRO_SS_FW_SETTING_BT_HOLD_ID, 0u);
            if (bt == 1u && ((ss_fw_int_void_fn)PRO_SS_FW_APO_BT_ALLOW_FN)() == 0) {
                out->ui_mode_busy = 1u;
            }
        }
    } else if (apo_ui_mode == PRO_SS_UI_MODE_PLAY) {
        if (((ss_fw_int_void_fn)PRO_SS_FW_IDLE_CHECK_PLAY_FN)() != -1) {
            out->ui_mode_busy = 1u;
        }
    } else if (apo_ui_mode == PRO_SS_UI_MODE_SETUP_REC) {
        if (((ss_fw_int_void_fn)PRO_SS_FW_IDLE_CHECK_SETUP_REC_FN)() != -1) {
            out->ui_mode_busy = 1u;
        }
    } else if (apo_ui_mode == PRO_SS_UI_MODE_SETUP_PLAY) {
        if (((ss_fw_int_void_fn)PRO_SS_FW_IDLE_CHECK_SETUP_PLAY_FN)() != -1) {
            out->ui_mode_busy = 1u;
        }
    }

    /* Active display panel flags & built-in eStudioPowerSave state */
    out->lcd_panel_on = (uint8_t)(*(volatile const uint8_t *)PRO_SS_FW_LCDEVF_LCD_ON_ADDR == 1u);
    out->evf_panel_on = (uint8_t)(*(volatile const uint8_t *)PRO_SS_FW_LCDEVF_EVF_ON_ADDR == 1u);
    out->studio_eco_active = *(volatile const uint8_t *)PRO_SS_FW_STUDIO_ECO_FLAG_ADDR;

    /*
     * Active battery slot (0=body, 1=VG-GFX100S grip, stride 16 per 0x0121555C)
     * + boot-sentinel guard: `batt_init` (`0x01214690`) writes `BATT_STS = 10`
     * to both slots (`+0x5C`, `+0x6C`) before first sample. True external supply
     * STRICTLY requires `usbc_valid != 0 && usbc_pd != 0`.
     */
    batt_slot = *(batt_ctx + PRO_SS_FW_BATT_SLOT_OFF);
    slot_off = (batt_slot <= 1u) ? ((uint32_t)batt_slot << 4u) : 0u;
    out->batt_slot = (batt_slot <= 1u) ? batt_slot : 0u;
    out->batt_sts = *(batt_ctx + PRO_SS_FW_BATT_STS_OFF + slot_off);
    out->batt_therm_sts = *(batt_ctx + PRO_SS_FW_BATT_THERM_STS_OFF + slot_off);

    usbc_valid = *(volatile const uint8_t *)PRO_SS_FW_USBC_VALID_ADDR;
    batt_present = (usbc_valid != 0u)
                       ? *(volatile const uint8_t *)PRO_SS_FW_BATT_PRESENT_ADDR
                       : 0u;
    usbc_pd = (usbc_valid != 0u)
                  ? *(volatile const uint8_t *)PRO_SS_FW_USBC_PD_PWR_ADDR
                  : 0u;
    out->external_power_active = (uint8_t)((usbc_valid != 0u) && (usbc_pd != 0u));

    raw_soc = *(const volatile uint32_t *)(batt_ctx + PRO_SS_FW_BATT_SOC_PCT_OFF);
    if (usbc_valid != 0u && batt_present != 0u && raw_soc <= 100u) {
        out->batt_gauge_valid = 1u;
        out->batt_soc_pct = (uint8_t)raw_soc;
        out->batt_temp_c = *(const volatile int16_t *)(batt_ctx + PRO_SS_FW_BATT_TEMP_C_S16_OFF);
    }

    therm_base = *(volatile const uint32_t *)PRO_SS_FW_THERM_WARN_PTR_ADDR;
    if (therm_base >= 0x01000000u && therm_base < 0x04600000u) {
        out->pwb_therm_warn =
            *(volatile const uint8_t *)(therm_base + PRO_SS_FW_THERM_PWB_WARN_OFF);
        out->bat_therm_warn =
            *(volatile const uint8_t *)(therm_base + PRO_SS_FW_THERM_BAT_WARN_OFF);
    }
}

PRO_SS_TARGET
static int ss_hw_call_stock_apo_handler(uint8_t apo_ui_mode)
{
    if (apo_ui_mode == PRO_SS_UI_MODE_REC) {
        return ((ss_fw_int_void_fn)PRO_SS_FW_STOCK_APO_REC_FN)();
    }
    if (apo_ui_mode == PRO_SS_UI_MODE_PLAY) {
        return ((ss_fw_int_void_fn)PRO_SS_FW_STOCK_APO_PLAY_FN)();
    }
    if (apo_ui_mode == PRO_SS_UI_MODE_SETUP_REC) {
        return ((ss_fw_int_void_fn)PRO_SS_FW_STOCK_APO_SETUP_REC_FN)();
    }
    if (apo_ui_mode == PRO_SS_UI_MODE_SETUP_PLAY) {
        return ((ss_fw_int_void_fn)PRO_SS_FW_STOCK_APO_SETUP_PLAY_FN)();
    }
    return 1;
}

PRO_SS_TARGET
static void ss_hw_rearm_apo_timer(void)
{
    ((ss_fw_void_void_fn)PRO_SS_FW_APO_REARM_ACTIVITY_FN)();
}

PRO_SS_TARGET
static int ss_hw_lcdevf_set_power(uint32_t target, uint32_t state)
{
    return ((ss_fw_lcdevf_fn)PRO_SS_FW_LCDEVF_CTRL_FN)(target, state, ss_lcdevf_noop_cb);
}

PRO_SS_TARGET
static void ss_hw_set_studio_eco(int enable)
{
    ((ss_fw_void_int_fn)PRO_SS_FW_STUDIO_ECO_SET_FN)(enable);
}

PRO_SS_TARGET
static void ss_hw_trigger_stock_cold_powoff(uint8_t bypass_reason)
{
    ((ss_fw_void_u32_fn)PRO_SS_FW_UI_PRE_POWOFF_FN)(PRO_SS_FW_UI_ACT_POWOFF);
    if (bypass_reason == (uint8_t)PRO_SS_BYPASS_LOW_BATTERY ||
        bypass_reason == (uint8_t)PRO_SS_BYPASS_THERMAL_LIMIT) {
        /* Matches stock Symbol 14 (0x01F757E4): pre(18) + transition(20), no 0x01CC0035 */
        ((ss_fw_void_u32_fn)PRO_SS_FW_UI_ACT_TRANSITION_FN)(PRO_SS_FW_UI_ACT_FORCE_POWOFF);
    } else if (bypass_reason == (uint8_t)PRO_SS_BYPASS_PHYSICAL_SWITCH) {
        /* Matches stock Symbol 2 (0x01F75634): pre(18) + transition(18), 0x01CC0036 set */
        ((ss_fw_void_u32_fn)PRO_SS_FW_UI_ACT_TRANSITION_FN)(PRO_SS_FW_UI_ACT_POWOFF);
    } else {
        ((ss_fw_void_u32_fn)PRO_SS_FW_UI_ACT_TRANSITION_FN)(PRO_SS_FW_UI_ACT_POWOFF);
        *(volatile uint8_t *)PRO_SS_FW_REASON_APO_FLAG_ADDR = 1u;
    }
}

PRO_SS_TARGET
static void ss_hw_request_toplcd_refresh(void)
{
    /*
     * Thread-safe queued post (msg `0x18F9`, op=6) to `TSK_DOTLCD` Queue #158.
     * NEVER calls `TSK_DOTLCD`-private `0x0124C9F4` from `TSK_UI`.
     */
    (void)((ss_fw_dotlcd_upd_fn)PRO_SS_FW_DOTLCD_UPDATE_RECT_FN)(
        0u, 0u, PRO_SS_DOTLCD_WIDTH, PRO_SS_DOTLCD_HEIGHT, 1u, 0u);
}

#else /* Host build fallback HAL (overridden by test suite via gfx_pro_soft_sleep_set_hal) */

static void ss_hw_read_snapshot(uint8_t apo_ui_mode, GfxProSoftSleepHwSnapshot *out)
{
    ss_zero_bytes(out, (uint32_t)sizeof(*out));
    out->ui_mode = apo_ui_mode;
    out->lcd_panel_on = 1u;
    out->batt_gauge_valid = 1u;
    out->batt_soc_pct = 80u;
    out->batt_temp_c = 25;
}

static int ss_hw_call_stock_apo_handler(uint8_t apo_ui_mode)
{
    (void)apo_ui_mode;
    return 1;
}

static void ss_hw_rearm_apo_timer(void) {}

static int ss_hw_lcdevf_set_power(uint32_t target, uint32_t state)
{
    (void)target;
    (void)state;
    return 0;
}

static void ss_hw_set_studio_eco(int enable)
{
    (void)enable;
}

static void ss_hw_trigger_stock_cold_powoff(uint8_t bypass_reason)
{
    (void)bypass_reason;
}

static void ss_hw_request_toplcd_refresh(void) {}

#endif /* defined(__arm__) && !defined(PRO_SOFT_SLEEP_HOST_TEST) */

static const GfxProSoftSleepHalOps k_default_hal = {
    ss_hw_read_snapshot,
    ss_hw_call_stock_apo_handler,
    ss_hw_rearm_apo_timer,
    ss_hw_lcdevf_set_power,
    ss_hw_set_studio_eco,
    ss_hw_trigger_stock_cold_powoff,
    ss_hw_request_toplcd_refresh
};

static const GfxProSoftSleepConfig k_default_cfg = {
    1u,                                /* enabled */
    1u,                                /* enable_studio_eco_lv */
    1u,                                /* show_toplcd_badge */
    1u,                                /* swallow_non_s1_wake_key */
    1u,                                /* wake_on_eye_sensor */
    PRO_SS_DEFAULT_MIN_SAFE_BATT_PCT,  /* min_safe_batt_pct (10%) */
    PRO_SS_DEFAULT_CRIT_ESCALATE_PCT,  /* crit_escalate_batt_pct (5%) */
    0u
};

/* =========================================================================
 * Module State (BSS in `.app` RAM; ZERO stock BKUP/NVRAM writes!)
 * ========================================================================= */
/* Shared mutable state in NOLOAD `.pro_shared_state` (0x0089A000..0x0089EFFF, preserved across A/B swaps!).
 * `g_ss_hal` holds slot-local function pointers and is lazily re-bound per active slot! */
PRO_SHARED_STATE static uint32_t              g_ss_inited;
PRO_SHARED_STATE static GfxProSoftSleepConfig g_ss_cfg;
PRO_SHARED_STATE static uint32_t              g_ss_state;
PRO_SHARED_STATE static GfxProSoftSleepStats  g_ss_stats;
static GfxProSoftSleepHalOps g_ss_hal;

PRO_SS_TARGET PRO_SS_NOINLINE
static void ss_bind_hal(const GfxProSoftSleepHalOps *src)
{
    /* Store all secondary callbacks FIRST and publish sentinel read_snapshot LAST
     * with release semantics so concurrent cores never observe a torn HAL table. */
    g_ss_hal.call_stock_apo_handler    = src->call_stock_apo_handler;
    g_ss_hal.rearm_apo_timer           = src->rearm_apo_timer;
    g_ss_hal.lcdevf_set_power          = src->lcdevf_set_power;
    g_ss_hal.set_studio_eco            = src->set_studio_eco;
    g_ss_hal.trigger_stock_cold_powoff = src->trigger_stock_cold_powoff;
    g_ss_hal.request_toplcd_refresh    = src->request_toplcd_refresh;
    __atomic_store_n(&g_ss_hal.read_snapshot, src->read_snapshot, __ATOMIC_RELEASE);
}

PRO_SS_TARGET PRO_SS_NOINLINE
static void ss_ensure_init(void)
{
    uint32_t st = __atomic_load_n(&g_ss_inited, __ATOMIC_ACQUIRE);
    if (st == 2u) {
        if (__atomic_load_n(&g_ss_hal.read_snapshot, __ATOMIC_ACQUIRE) == NULL) {
            ss_bind_hal(&k_default_hal);
        }
        return;
    }
    if (st == 0u &&
        __atomic_compare_exchange_n(&g_ss_inited, &st, 1u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        ss_copy_bytes(&g_ss_cfg, &k_default_cfg, (uint32_t)sizeof(g_ss_cfg));
        ss_bind_hal(&k_default_hal);
        ss_zero_bytes(&g_ss_stats, (uint32_t)sizeof(g_ss_stats));
        __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_AWAKE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ss_inited, 2u, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&g_ss_inited, __ATOMIC_ACQUIRE) != 2u) {
#if defined(__arm__)
        __asm__ volatile("yield" ::: "memory");
#endif
    }
    if (__atomic_load_n(&g_ss_hal.read_snapshot, __ATOMIC_ACQUIRE) == NULL) {
        ss_bind_hal(&k_default_hal);
    }
}

PRO_SS_TARGET
void gfx_pro_soft_sleep_init(void)
{
    __atomic_store_n(&g_ss_inited, 1u, __ATOMIC_RELEASE);
    ss_copy_bytes(&g_ss_cfg, &k_default_cfg, (uint32_t)sizeof(g_ss_cfg));
    ss_bind_hal(&k_default_hal);
    ss_zero_bytes(&g_ss_stats, (uint32_t)sizeof(g_ss_stats));
    __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_AWAKE, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ss_inited, 2u, __ATOMIC_RELEASE);
}

PRO_SS_TARGET
void gfx_pro_soft_sleep_set_hal(const GfxProSoftSleepHalOps *hal)
{
    ss_ensure_init();
    if (hal == NULL) {
        ss_bind_hal(&k_default_hal);
    } else {
        ss_bind_hal(hal);
    }
}

PRO_SS_TARGET
void gfx_pro_soft_sleep_set_config(const GfxProSoftSleepConfig *cfg)
{
    ss_ensure_init();
    if (cfg == NULL) {
        return;
    }
    ss_copy_bytes(&g_ss_cfg, cfg, (uint32_t)sizeof(g_ss_cfg));
    if (g_ss_cfg.min_safe_batt_pct > 95u) {
        g_ss_cfg.min_safe_batt_pct = 95u;
    }
    if (g_ss_cfg.crit_escalate_batt_pct > g_ss_cfg.min_safe_batt_pct) {
        g_ss_cfg.crit_escalate_batt_pct = g_ss_cfg.min_safe_batt_pct;
    }
}

PRO_SS_TARGET
void gfx_pro_soft_sleep_get_config(GfxProSoftSleepConfig *out_cfg)
{
    ss_ensure_init();
    if (out_cfg != NULL) {
        ss_copy_bytes(out_cfg, &g_ss_cfg, (uint32_t)sizeof(*out_cfg));
    }
}

PRO_SS_TARGET
void gfx_pro_soft_sleep_set_enabled(uint8_t enabled)
{
    ss_ensure_init();
    __atomic_store_n(&g_ss_cfg.enabled, (uint8_t)(enabled != 0u), __ATOMIC_RELEASE);
}

PRO_SS_TARGET
uint8_t gfx_pro_soft_sleep_is_enabled(void)
{
    ss_ensure_init();
    return __atomic_load_n(&g_ss_cfg.enabled, __ATOMIC_ACQUIRE);
}

PRO_SS_TARGET
GfxProSoftSleepState gfx_pro_soft_sleep_get_state(void)
{
    ss_ensure_init();
    return (GfxProSoftSleepState)__atomic_load_n(&g_ss_state, __ATOMIC_ACQUIRE);
}

PRO_SS_TARGET
int gfx_pro_soft_sleep_is_sleeping(void)
{
    if (__atomic_load_n(&g_ss_inited, __ATOMIC_ACQUIRE) != 2u) {
        return 0;
    }
    return (__atomic_load_n(&g_ss_state, __ATOMIC_ACQUIRE) ==
            (uint32_t)PRO_SS_STATE_SLEEPING) ? 1 : 0;
}

PRO_SS_TARGET
int gfx_pro_soft_sleep_should_draw_toplcd_badge(void)
{
    if (gfx_pro_soft_sleep_is_sleeping() == 0) {
        return 0;
    }
    return (__atomic_load_n(&g_ss_cfg.show_toplcd_badge, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

PRO_SS_TARGET
void gfx_pro_soft_sleep_get_stats(GfxProSoftSleepStats *out_stats)
{
    ss_ensure_init();
    if (out_stats != NULL) {
        ss_copy_bytes(out_stats, &g_ss_stats, (uint32_t)sizeof(*out_stats));
    }
}

/* =========================================================================
 * Internal Safety & Hardware Restoration Helpers
 * ========================================================================= */
PRO_SS_TARGET
static int ss_is_thermal_unsafe(const GfxProSoftSleepHwSnapshot *snap)
{
    /* Verified on real GFX100S 2.13 silicon (2026-12-19): *(therm_ptr+0x6B1)
     * (`bat_therm_warn`) reads `2` at normal 11 C room temp while `batt_therm_sts`
     * (+0x5D) is 0 (NORM) and `pwb_therm_warn` (+0x6A7) is 0. Use `batt_therm_sts`,
     * `pwb_therm_warn`, and `batt_temp_c >= 50 C` (plus stock Symbol 14 0xA05D!). */
    if (snap->batt_therm_sts >= 2u ||
        snap->pwb_therm_warn != 0u) {
        return 1;
    }
    if (snap->batt_gauge_valid != 0u && snap->batt_temp_c >= PRO_SS_MAX_SAFE_BAT_TEMP_C) {
        return 1;
    }
    return 0;
}

PRO_SS_TARGET
static int ss_is_battery_unsafe(const GfxProSoftSleepHwSnapshot *snap, uint8_t min_pct)
{
    /* Only verified USB-C PD external supply (`usbc_valid && usbc_pd`) overrides SOC */
    if (snap->external_power_active != 0u) {
        return 0;
    }
    if (snap->batt_sts == PRO_SS_BATT_STS_PREEND ||
        snap->batt_sts == PRO_SS_BATT_STS_END) {
        return 1;
    }
    /* Never enter/stay in indefinite DRAM sleep with unvalidated fuel gauge or low SOC */
    if (snap->batt_gauge_valid == 0u || snap->batt_soc_pct <= min_pct) {
        return 1;
    }
    return 0;
}

PRO_SS_TARGET
static void ss_cleanup_before_cold_shutdown(void)
{
    if (g_ss_stats.studio_eco_owned != 0u) {
        g_ss_stats.studio_eco_owned = 0u;
        g_ss_hal.set_studio_eco(0);
    }
    g_ss_stats.toplcd_refresh_pending = 0u;
    __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_COLD_SHUTDOWN, __ATOMIC_RELEASE);
}

PRO_SS_TARGET
static GfxProSoftSleepEventAction ss_wake_hardware(uint32_t wake_ev_id)
{
    uint8_t need_toplcd_refresh = g_ss_stats.toplcd_refresh_pending;
    uint8_t target_mask = g_ss_stats.saved_panel_mask;
    if (target_mask == 0u) {
        target_mask = (uint8_t)PRO_SS_LCDEVF_TARGET_LCD;
    }

    /* 0x01252A40 returns the enqueue result for task 66. A rejected
     * request leaves the saved target and ownership intact. Only a later
     * wake input may retry. Never overwrite a concurrent cold shutdown. */
    uint32_t expected = PRO_SS_STATE_SLEEPING;
    if (g_ss_hal.lcdevf_set_power(target_mask, PRO_SS_LCDEVF_STATE_ON) != 0 ||
        !__atomic_compare_exchange_n(&g_ss_state, &expected, PRO_SS_STATE_AWAKE, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return PRO_SS_EV_WAKE_REJECTED;
    }
    g_ss_stats.toplcd_refresh_pending = 0u;

    if (g_ss_stats.studio_eco_owned != 0u) {
        g_ss_stats.studio_eco_owned = 0u;
        g_ss_hal.set_studio_eco(0);
    }

    if (need_toplcd_refresh != 0u) {
        g_ss_hal.request_toplcd_refresh();
    }
    g_ss_hal.rearm_apo_timer();

    g_ss_stats.last_wake_ev_id = wake_ev_id;
    g_ss_stats.wake_count += 1u;
    if (wake_ev_id == PRO_SS_EVT_KEY_S1) {
        g_ss_stats.wake_s1_count += 1u;
    }
    return PRO_SS_EV_WAKE_PASSTHROUGH;
}

/* =========================================================================
 * Core Auto Power Off Timeout Interceptor (`0xA002` -> FSM 0 Symbol 42)
 * ========================================================================= */
PRO_SS_TARGET
GfxProSoftSleepApoAction gfx_pro_soft_sleep_handle_apo_timeout(uint8_t apo_ui_mode)
{
    GfxProSoftSleepHwSnapshot snap;
    uint8_t panel_mask;

    ss_ensure_init();

    /* 1. User disabled Soft-Sleep -> 100% untouched stock cold Auto Power Off */
    if (__atomic_load_n(&g_ss_cfg.enabled, __ATOMIC_ACQUIRE) == 0u) {
        g_ss_stats.cold_passthrough_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_DISABLED;
        (void)g_ss_hal.call_stock_apo_handler(apo_ui_mode);
        return PRO_SS_APO_PASSTHROUGH_COLD;
    }

    /* 2. Double-trigger idempotency if repeated 0xA002 arrives while sleeping */
    if (__atomic_load_n(&g_ss_state, __ATOMIC_ACQUIRE) == (uint32_t)PRO_SS_STATE_SLEEPING) {
        g_ss_stats.double_trigger_ignored_count += 1u;
        return PRO_SS_APO_ALREADY_SLEEPING;
    }

    g_ss_hal.read_snapshot(apo_ui_mode, &snap);

    /* 3. Immutable Safety Gates (evaluated BEFORE busy deferral!) */
    if (snap.key_power_off_latched != 0u) {
        g_ss_stats.physical_switch_off_count += 1u;
        g_ss_stats.cold_passthrough_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_PHYSICAL_SWITCH;
        __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_COLD_SHUTDOWN, __ATOMIC_RELEASE);
        (void)g_ss_hal.call_stock_apo_handler(apo_ui_mode);
        return PRO_SS_APO_PASSTHROUGH_COLD;
    }

    if (ss_is_thermal_unsafe(&snap) != 0) {
        g_ss_stats.critical_thermal_off_count += 1u;
        g_ss_stats.cold_passthrough_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_THERMAL_LIMIT;
        __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_COLD_SHUTDOWN, __ATOMIC_RELEASE);
        (void)g_ss_hal.call_stock_apo_handler(apo_ui_mode);
        return PRO_SS_APO_PASSTHROUGH_COLD;
    }

    if (ss_is_battery_unsafe(&snap, g_ss_cfg.min_safe_batt_pct) != 0) {
        g_ss_stats.critical_battery_off_count += 1u;
        g_ss_stats.cold_passthrough_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_LOW_BATTERY;
        __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_COLD_SHUTDOWN, __ATOMIC_RELEASE);
        (void)g_ss_hal.call_stock_apo_handler(apo_ui_mode);
        return PRO_SS_APO_PASSTHROUGH_COLD;
    }

    if (apo_ui_mode < PRO_SS_UI_MODE_REC || apo_ui_mode > PRO_SS_UI_MODE_SETUP_PLAY) {
        g_ss_stats.cold_passthrough_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_UNSUPPORTED_UI;
        (void)g_ss_hal.call_stock_apo_handler(apo_ui_mode);
        return PRO_SS_APO_PASSTHROUGH_COLD;
    }

    /* 4. SD Card Sync, Capture, Movie & Sub-Dialog Busy Deferral */
    if (snap.sd_write_active == 1u ||
        snap.movie_rec_active != 0u ||
        snap.ui_submode_lock != 0u ||
        snap.ui_mode_busy != 0u) {
        g_ss_stats.deferred_busy_count += 1u;
        g_ss_hal.rearm_apo_timer();
        return PRO_SS_APO_DEFERRED_BUSY;
    }

    /* A missing storage signal must neither enter custom sleep nor keep
     * rearming APO forever. The stock handler owns the normal timeout. */
    if (snap.sd_write_active != 0u) {
        g_ss_stats.cold_passthrough_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_SD_UNKNOWN;
        (void)g_ss_hal.call_stock_apo_handler(apo_ui_mode);
        return PRO_SS_APO_PASSTHROUGH_COLD;
    }

    /*
     * 5. Safe Transition into DRAM-Preserving Soft-Sleep.
     * Default `panel_mask` to Rear LCD (1) if both panel flags read 0 (e.g. eye-sensor
     * transient) so waking NEVER leaves the camera awake with black LCD + EVF.
     */
    panel_mask = 0u;
    if (snap.lcd_panel_on != 0u) {
        panel_mask |= (uint8_t)PRO_SS_LCDEVF_TARGET_LCD;
    }
    if (snap.evf_panel_on != 0u) {
        panel_mask |= (uint8_t)PRO_SS_LCDEVF_TARGET_EVF;
    }
    if (panel_mask == 0u) {
        panel_mask = (uint8_t)PRO_SS_LCDEVF_TARGET_LCD;
    }
    /* The stock task accepts the OFF request before we claim sleep. A
     * physical OFF or critical event during the call supersedes the timeout. */
    uint32_t expected = PRO_SS_STATE_AWAKE;
    if (!__atomic_compare_exchange_n(&g_ss_state, &expected, PRO_SS_STATE_ENTERING, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return PRO_SS_APO_SUPERSEDED;
    }
    int rc = g_ss_hal.lcdevf_set_power(PRO_SS_LCDEVF_TARGET_BOTH, PRO_SS_LCDEVF_STATE_OFF);
    expected = PRO_SS_STATE_ENTERING;
    if (rc != 0) {
        if (!__atomic_compare_exchange_n(&g_ss_state, &expected, PRO_SS_STATE_AWAKE, 0,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return PRO_SS_APO_SUPERSEDED;
        }
        g_ss_stats.cold_passthrough_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_PANEL_REJECTED;
        (void)g_ss_hal.call_stock_apo_handler(apo_ui_mode);
        return PRO_SS_APO_PASSTHROUGH_COLD;
    }
    if (__atomic_load_n(&g_ss_state, __ATOMIC_ACQUIRE) != PRO_SS_STATE_ENTERING) {
        return PRO_SS_APO_SUPERSEDED;
    }
    g_ss_stats.saved_panel_mask = panel_mask;

    /* Engage stock RECCONT live-view sensor/ISP power-save (`eStudioPowerSave`) in REC */
    g_ss_stats.studio_eco_owned = 0u;
    if (g_ss_cfg.enable_studio_eco_lv != 0u &&
        apo_ui_mode == PRO_SS_UI_MODE_REC &&
        snap.studio_eco_active == 0u) {
        g_ss_hal.set_studio_eco(1);
        g_ss_stats.studio_eco_owned = 1u;
    }

    /* Publish only fully initialized sleep state. If stock shutdown took
     * priority inside the eco callback, release just our own eco request. */
    g_ss_stats.toplcd_refresh_pending =
        (uint8_t)(__atomic_load_n(&g_ss_cfg.show_toplcd_badge, __ATOMIC_ACQUIRE) != 0u);
    if (!__atomic_compare_exchange_n(&g_ss_state, &expected, PRO_SS_STATE_SLEEPING, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        ss_cleanup_before_cold_shutdown();
        return PRO_SS_APO_SUPERSEDED;
    }
    g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_NONE;
    g_ss_stats.soft_sleep_enter_count += 1u;

    if (g_ss_stats.toplcd_refresh_pending != 0u) {
        g_ss_hal.request_toplcd_refresh();
    }

    return PRO_SS_APO_ENTERED_SOFT_SLEEP;
}

/* =========================================================================
 * Core `TSK_UI` Event Interceptor (Instant Wake + Safety Escalation)
 * ========================================================================= */
PRO_SS_TARGET
GfxProSoftSleepEventAction gfx_pro_soft_sleep_handle_ui_event(uint32_t *ev_id_inout,
                                                              uint32_t ev_sub,
                                                              uint16_t mod_flags)
{
    uint32_t ev_id;
    uint32_t cur_state;
    GfxProSoftSleepHwSnapshot snap;

    (void)ev_sub;
    ss_ensure_init();

    if (ev_id_inout == NULL) {
        return PRO_SS_EV_PASS_AWAKE;
    }
    ev_id = *ev_id_inout;
    cur_state = __atomic_load_n(&g_ss_state, __ATOMIC_ACQUIRE);

    /*
     * SAFETY INVARIANT A: Physical ON/OFF Power Switch (`KEY_POWER = 6` / `0x2004`)
     * ALWAYS passes straight through to stock cold power-off!
     */
    if (ev_id == PRO_SS_EVT_KEY_POWER || ev_id == PRO_SS_EVT_KEY_POWER_ALT) {
        if (cur_state == PRO_SS_STATE_SLEEPING || cur_state == PRO_SS_STATE_ENTERING) {
            g_ss_stats.physical_switch_off_count += 1u;
            g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_PHYSICAL_SWITCH;
            ss_cleanup_before_cold_shutdown();
            return PRO_SS_EV_COLD_OFF_SWITCH;
        }
        return PRO_SS_EV_PASS_AWAKE;
    }

    /*
     * SAFETY INVARIANT B1: Stock Critical Battery (`0xA00B`) & Thermal (`0xA05D`)
     * Shutdown Events ALWAYS pass straight through to `UI_MODE_FORCE_POWOFF`!
     */
    if (ev_id == PRO_SS_EVT_TO_BATTERY_END) {
        g_ss_stats.critical_battery_off_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_LOW_BATTERY;
        if (cur_state == (uint32_t)PRO_SS_STATE_SLEEPING) {
            ss_cleanup_before_cold_shutdown();
        } else {
            __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_COLD_SHUTDOWN, __ATOMIC_RELEASE);
        }
        return PRO_SS_EV_COLD_OFF_CRITICAL;
    }

    if (ev_id == PRO_SS_EVT_TO_THERMAL_LIMIT) {
        g_ss_stats.critical_thermal_off_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_THERMAL_LIMIT;
        if (cur_state == (uint32_t)PRO_SS_STATE_SLEEPING) {
            ss_cleanup_before_cold_shutdown();
        } else {
            __atomic_store_n(&g_ss_state, (uint32_t)PRO_SS_STATE_COLD_SHUTDOWN, __ATOMIC_RELEASE);
        }
        return PRO_SS_EV_COLD_OFF_CRITICAL;
    }

    /* Stock owns the shutter and GPIOs in every mode, including during wake. */
    if (cur_state != (uint32_t)PRO_SS_STATE_SLEEPING) {
        return PRO_SS_EV_PASS_AWAKE;
    }

    /*
     * SAFETY INVARIANT B2: Mid-Sleep Background Telemetry Watchdog.
     * Critical battery/thermal escalates with `ACT_FORCE_POWOFF (20)` (matching
     * stock Symbol 14 `0x01F757E4`) without polluting `0x01CC0035`.
     */
    g_ss_hal.read_snapshot(0u, &snap);
    if (snap.key_power_off_latched != 0u) {
        g_ss_stats.physical_switch_off_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_PHYSICAL_SWITCH;
        ss_cleanup_before_cold_shutdown();
        g_ss_hal.trigger_stock_cold_powoff((uint8_t)PRO_SS_BYPASS_PHYSICAL_SWITCH);
        return PRO_SS_EV_COLD_OFF_SWITCH;
    }
    if (ss_is_thermal_unsafe(&snap) != 0) {
        g_ss_stats.critical_thermal_off_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_THERMAL_LIMIT;
        ss_cleanup_before_cold_shutdown();
        g_ss_hal.trigger_stock_cold_powoff((uint8_t)PRO_SS_BYPASS_THERMAL_LIMIT);
        return PRO_SS_EV_COLD_OFF_CRITICAL;
    }
    if (ss_is_battery_unsafe(&snap, g_ss_cfg.crit_escalate_batt_pct) != 0) {
        g_ss_stats.critical_battery_off_count += 1u;
        g_ss_stats.last_bypass_reason = (uint8_t)PRO_SS_BYPASS_LOW_BATTERY;
        ss_cleanup_before_cold_shutdown();
        g_ss_hal.trigger_stock_cold_powoff((uint8_t)PRO_SS_BYPASS_LOW_BATTERY);
        return PRO_SS_EV_COLD_OFF_CRITICAL;
    }

    /* Ignore key-release transitions (`0x0800`) while sleeping so stray releases don't wake */
    if ((mod_flags & PRO_SS_MOD_KEY_RELEASE) != 0u) {
        return PRO_SS_EV_IGNORE_WHILE_ASLEEP;
    }

    if (ev_id == PRO_SS_EVT_KEY_EYE_SENSOR && !g_ss_cfg.wake_on_eye_sensor) {
        return PRO_SS_EV_IGNORE_WHILE_ASLEEP;
    }

    /* Never deliver the wake key as a camera operation after a rejected
     * display request. A separate key press may retry. */
    if ((ev_id >= 0x0001u && ev_id <= 0x00FFu) ||
        (ev_id >= 0x2000u && ev_id <= 0x3FFFu)) {
        GfxProSoftSleepEventAction action = ss_wake_hardware(ev_id);
        if (action == PRO_SS_EV_WAKE_REJECTED) {
            *ev_id_inout = PRO_SS_EVT_NONE;
            return action;
        }
        if (g_ss_cfg.swallow_non_s1_wake_key != 0u &&
            ev_id != PRO_SS_EVT_KEY_S1 && ev_id != PRO_SS_EVT_KEY_S2 &&
            ev_id != PRO_SS_EVT_KEY_PLAY && ev_id != PRO_SS_EVT_KEY_EVF_LCD &&
            ev_id != PRO_SS_EVT_KEY_EYE_SENSOR) {
            *ev_id_inout = PRO_SS_EVT_NONE;
            return PRO_SS_EV_WAKE_SWALLOW;
        }
        return action;
    }

    return PRO_SS_EV_IGNORE_WHILE_ASLEEP;
}

/* =========================================================================
 * Live Firmware Zero-Assembly Hook Entrypoints (GFX100S v2.13)
 * ========================================================================= */
PRO_SS_TARGET
int gfx_pro_soft_sleep_wrap_apo_rec(void)
{
    (void)gfx_pro_soft_sleep_handle_apo_timeout(PRO_SS_UI_MODE_REC);
    return 1;
}

PRO_SS_TARGET
int gfx_pro_soft_sleep_wrap_apo_play(void)
{
    (void)gfx_pro_soft_sleep_handle_apo_timeout(PRO_SS_UI_MODE_PLAY);
    return 1;
}

PRO_SS_TARGET
int gfx_pro_soft_sleep_wrap_apo_setup_rec(void)
{
    (void)gfx_pro_soft_sleep_handle_apo_timeout(PRO_SS_UI_MODE_SETUP_REC);
    return 1;
}

PRO_SS_TARGET
int gfx_pro_soft_sleep_wrap_apo_setup_play(void)
{
    (void)gfx_pro_soft_sleep_handle_apo_timeout(PRO_SS_UI_MODE_SETUP_PLAY);
    return 1;
}

PRO_SS_TARGET
void gfx_pro_soft_sleep_ui_event_hook(void)
{
#if defined(__arm__) && !defined(PRO_SOFT_SLEEP_HOST_TEST)
    volatile uint32_t *ev_buf = (volatile uint32_t *)PRO_SS_FW_UI_EVENT_BUF_ADDR;
    uint32_t ev_id = ev_buf[0];
    uint32_t ev_sub = ev_buf[1];
    uint16_t mod_flags = *(volatile const uint16_t *)(PRO_SS_FW_UI_EVENT_BUF_ADDR + 8u);
#ifdef PRO_SHUTTER_TRACE
    /* Timestamp the first UI edge, before a possible wake. Never synthesize a press. */
    if (ev_id == PRO_SS_EVT_KEY_S2 && (mod_flags & 0x0c00u) == 0u &&
        ss_hw_is_still_shutter_ready()) {
        gfx_pro_shutter_s2_observe();
    }
#endif
    GfxProSoftSleepEventAction act =
        gfx_pro_soft_sleep_handle_ui_event(&ev_id, ev_sub, mod_flags);
#ifdef PRO_FEATURE_TESTS
    /* DRIVE accepts cursor changes immediately. Only the real OK press
     * while awake can confirm a previously qualified GND shot. */
    if (ev_id == PRO_SS_EVT_KEY_EXE_OK && mod_flags == PRO_SS_MOD_KEY_PRESS &&
        act == PRO_SS_EV_PASS_AWAKE &&
        __atomic_load_n(&g_ss_state, __ATOMIC_ACQUIRE) == PRO_SS_STATE_AWAKE)
        gfx_pro_lnd_dgo_confirm_live_gnd();
#endif
    if (act == PRO_SS_EV_WAKE_SWALLOW || act == PRO_SS_EV_WAKE_REJECTED) {
        ev_buf[0] = ev_id;
    } else if (act == PRO_SS_EV_PASS_AWAKE &&
               ev_id == PRO_SS_EVT_TO_STUDIO_ECO_START &&
               ss_hw_is_usb_host_active() != 0u) {
        /* Keep LV/sensor awake against stock eStudioPowerSave (0xA02D) while USB-C host active. */
        ev_buf[0] = PRO_SS_EVT_NONE;
    }
    ((ss_fw_void_void_fn)PRO_SS_FW_UI_EVENT_STOCK_CALLEE)();
#endif
}

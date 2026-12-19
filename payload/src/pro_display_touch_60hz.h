#ifndef GFX100S_PRO_DISPLAY_TOUCH_60HZ_H
#define GFX100S_PRO_DISPLAY_TOUCH_60HZ_H

#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * GFX100S Firmware 2.13 — Standalone Rear LCD 60Hz, LCDC1 Hardware Color
 * Profiles (+0x418..+0x4d4), and Native Touch-in-Menus Engine
 *
 * Freestanding ARMv7 (-mfpu=vfpv3-d16, ZERO VFP/NEON, ZERO D16..D31,
 * stack < 256 B per function, zero libc, zero flash/NVRAM/SPI writes).
 * ========================================================================== */

/* --- Verified GFX100S 2.13 Hardware & Firmware Addresses --- */
#define PRO_EEPROM_MIRROR_PTR_ADDR   0x018C3CF0u  /* *(uint8_t **) -> 466,944 B SDRAM mirror */
#define PRO_EEPROM_MIRROR_SIZE       0x00072000u  /* 466,944 B */
#define PRO_LCDC1_MMIO_BASE          0xFFFA9000u  /* Verified xp4-lcdc1 Rear LCD / EVF (0xFFF7A000 is LCDC0 HDMI!) */
#define PRO_LCDC1_SRC_SIZE_OFF       0x0054u      /* [11:0]=width (1024 LCD / 1280 EVF), [27:16]=height */
#define PRO_LCDC_CTX_ARRAY_ADDR      0x01CB0A94u  /* Embedded LcdcCtx[2] array (verified @ 0x01263EE0, 0x01262F10) */
#define PRO_LCDC_CTX_STRIDE          0x0B48u      /* sizeof(LcdcCtx) */
#define PRO_LCDC1_CTX_ADDR           (PRO_LCDC_CTX_ARRAY_ADDR + PRO_LCDC_CTX_STRIDE) /* 0x01CB15DC: LCDC1 (Rear LCD/EVF) */
#define PRO_LCDC1_CTX_PTR_ADDR       PRO_LCDC1_CTX_ADDR /* Back-compat alias (NOT a uint8_t**; embedded struct!) */
#define PRO_LCD_RELOAD_FN_ADDR       0x012642A4u  /* WARNING: int32_t fn(uint8_t *lcdc_ctx, const uint8_t param[13]) — NOT void(void)! */
#define PRO_UI_MENU_CMD_FN_ADDR      0x01F35148u  /* Stock ui_menu_cmd(cmd, a1, a2, a3) */
#define PRO_MENU_OPEN_FLAG_ADDR      0x01B08A24u  /* *(uint8_t *) != 0 when stock menu open (MenuCtx + 0xBA8) */
#define PRO_MENU_CTX_PTR_ADDR        0x01B07E7Cu  /* MenuCtx.tbl pointer (persists non-zero after menu close!) */
#define PRO_MENU_CTX_OPEN_OFF        0x00000BA8u

/* --- Verified Rear LCD EEPROM Mirror Offsets (54 MHz Pixel Clock) --- */
#define PRO_LCD_SLOT_SIZE            26u
#define PRO_LCD_PERIOD_SIZE          4u

#define PRO_LCD_SLOT0_50HZ_OFF       0x04D6u  /* Stock 50.00 Hz (1200x900) */
#define PRO_LCD_SLOT1_60HZ_OFF       0x04F0u  /* Stock 60.00 Hz (1125x800, 900,000 px) */
#define PRO_LCD_SLOT2_50HZ_OFF       0x050Au  /* Stock 50.00 Hz (1200x900) */
#define PRO_LCD_SLOT3_5994HZ_OFF     0x0524u  /* Stock 59.94 Hz (1155x780, 900,900 px) */
#define PRO_LCD_SLOT4_50HZ_OFF       0x053Eu  /* Stock 50.00 Hz (1200x900, Boost slot) */

#define PRO_LCD_PER0_50HZ_OFF        0x05DBu  /* BE32 0x00107AC0 (1,080,000) */
#define PRO_LCD_PER1_60HZ_OFF        0x05DFu  /* BE32 0x000DBBA0 (  900,000) */
#define PRO_LCD_PER2_50HZ_OFF        0x05E3u  /* BE32 0x00107AC0 (1,080,000) */
#define PRO_LCD_PER3_5994HZ_OFF      0x05E7u  /* BE32 0x000DBF24 (  900,900) */
#define PRO_LCD_PER4_50HZ_OFF        0x05EBu  /* BE32 0x00107AC0 (1,080,000) */

#define PRO_LCD_PERIOD_50HZ_VAL      0x00107AC0u
#define PRO_LCD_PERIOD_60HZ_VAL      0x000DBBA0u
#define PRO_LCD_PERIOD_5994HZ_VAL    0x000DBF24u

/* --- Verified LCDC1 Digital Color Register Offsets (ZERO SPI/Bias Touches!) --- */
#define PRO_LCDC1_CCM_REG_OFF        0x0418u  /* +0x418..+0x42c: 6x u32 (3x3 Q10 s12 CCM) */
#define PRO_LCDC1_CCM_REG_COUNT      6u
#define PRO_LCDC1_LUT0_REG_OFF       0x0448u  /* +0x448..+0x48c: 18x u32 (2 hdr + 16 knot) */
#define PRO_LCDC1_LUT1_REG_OFF       0x0490u  /* +0x490..+0x4d4: 18x u32 (2 hdr + 16 knot) */
#define PRO_LCDC1_LUT_BANK_WORDS     18u
#define PRO_LCDC1_LUT_TOTAL_WORDS    36u      /* +0x448..+0x4d4 inclusive */
#define PRO_LCDC1_LUT_KNOT_COUNT     32u      /* 16 words x 2x 10-bit knots (0..1023) */

/* LCDC1 driver context mirror offsets (0x0125b8ec / 0x0125bd4c) */
#define PRO_LCDC1_CTX_CCM_OFF        0x0A3Cu  /* +0xa3c..+0xa50 (6x u32) */
#define PRO_LCDC1_CTX_LUT0_OFF       0x0A6Cu  /* +0xa6c..+0xab0 (18x u32) */
#define PRO_LCDC1_CTX_LUT1_OFF       0x0AB4u  /* +0xab4..+0xaf8 (18x u32) */

/* Q10 s12 hardware CCM bounds */
#define PRO_CCM_Q10_ONE              1024
#define PRO_CCM_S12_MIN              (-2048)
#define PRO_CCM_S12_MAX              2047

/* --- 1. Rear LCD 60.00 Hz / 59.94 Hz RAM-Mirror Controller --- */
typedef enum {
    PRO_LCD_HZ_STOCK   = 0u,  /* Restore exact original 50.00 Hz slots */
    PRO_LCD_HZ_60_00   = 1u,  /* Copy verified mode 1 (60.00 Hz, 1125x800) */
    PRO_LCD_HZ_59_94   = 2u   /* Copy verified mode 3 (59.94 Hz, 1155x780) */
} ProLcdHzMode;

typedef void (*ProLcdReloadFn)(void);

typedef struct {
    uint8_t  saved_valid;
    uint8_t  requested_mode;      /* ProLcdHzMode requested by user */
    uint8_t  applied_mode;        /* ProLcdHzMode currently patched in mirror */
    uint8_t  pal_bypass_active;   /* 1 if PAL 25p/50p forced temporary bypass */
    uint32_t patch_count;
    uint32_t restore_count;
    uint8_t  orig_slot0[PRO_LCD_SLOT_SIZE];
    uint8_t  orig_slot2[PRO_LCD_SLOT_SIZE];
    uint8_t  orig_slot4[PRO_LCD_SLOT_SIZE];
    uint8_t  orig_per0[PRO_LCD_PERIOD_SIZE];
    uint8_t  orig_per2[PRO_LCD_PERIOD_SIZE];
    uint8_t  orig_per4[PRO_LCD_PERIOD_SIZE];
} ProLcd60HzState;

void pro_lcd60_init(ProLcd60HzState *st);

/* Validate that the RAM EEPROM mirror holds intact GFX100S 2.13 Rear LCD templates. */
uint32_t pro_lcd60_validate_mirror(const uint8_t *eeprom_mirror, uint32_t mirror_size);

/*
 * Apply requested Rear LCD refresh mode (0=STOCK, 1=60.00Hz, 2=59.94Hz) to the
 * writable SDRAM EEPROM mirror. If pal_25p_50p_active != 0, automatically
 * bypasses back to stock 50.00 Hz without losing requested_mode.
 * Returns 1 on success (including no-op), 0 on invalid mirror/args.
 */
uint32_t pro_lcd60_apply(
    ProLcd60HzState *st,
    uint8_t *eeprom_mirror,
    uint32_t mirror_size,
    uint32_t mode,
    uint32_t pal_25p_50p_active,
    ProLcdReloadFn reload_cb
);

/* Unconditionally restore original 3x26 B + 3x4 B entries into eeprom_mirror. */
uint32_t pro_lcd60_restore(
    ProLcd60HzState *st,
    uint8_t *eeprom_mirror,
    uint32_t mirror_size,
    ProLcdReloadFn reload_cb
);

/* --- 2. 0% CPU Hardware LCDC1 Display Color Profiles (+0x418..+0x4d4) --- */
typedef enum {
    PRO_COLOR_PROF_STOCK_FUJI      = 0u,  /* Exact saved stock LCDC1 CCM + LUT */
    PRO_COLOR_PROF_NEUTRAL_D65     = 1u,  /* Neutral D65 / Studio sRGB */
    PRO_COLOR_PROF_VIVID_SUNLIGHT  = 2u,  /* Vivid / Sunlight outdoor boost */
    PRO_COLOR_PROF_WARM_5500K      = 3u,  /* Warm 5500K tungsten/daylight trim */
    PRO_COLOR_PROF_COOL_7500K      = 4u,  /* Cool 7500K shade trim */
    PRO_COLOR_PROF_SOFT_ROLLOFF    = 5u,  /* Filmic highlight soft roll-off */
    PRO_COLOR_PROF_COUNT           = 6u
} ProDisplayColorProfile;

typedef struct {
    int16_t m[9];  /* Row-major 3x3 Q10 s12 coefficients, each in [-2048, +2047] */
} ProCcm3x3;

typedef struct {
    uint8_t  saved_valid;
    uint8_t  active_profile;
    uint8_t  reserved[2];
    uint32_t saved_ccm_regs[PRO_LCDC1_CCM_REG_COUNT];
    uint32_t saved_lut_regs[PRO_LCDC1_LUT_TOTAL_WORDS];
    ProCcm3x3 stock_ccm;
} ProDisplayColorState;

void pro_color_init(ProDisplayColorState *st);

/* Pack/unpack 3x3 Q10 s12 CCM with strict [-2048, +2047] clamping. */
int16_t  pro_ccm_clamp_s12(int32_t val);
void     pro_ccm_unpack_regs(const uint32_t regs[PRO_LCDC1_CCM_REG_COUNT], ProCcm3x3 *out);
void     pro_ccm_pack_regs(
    const ProCcm3x3 *ccm,
    const uint32_t prev_regs[PRO_LCDC1_CCM_REG_COUNT],
    uint32_t out_regs[PRO_LCDC1_CCM_REG_COUNT]
);

/*
 * Compose out = stock * profile (both Q10), normalize each row to target_row_sum[r]
 * (in Q10, e.g. 1024 for exact neutral white or WB-trimmed sums), and clamp to s12.
 */
void pro_ccm_compose_normalized(
    const ProCcm3x3 *stock,
    const ProCcm3x3 *profile,
    const int16_t target_row_sum[3],
    ProCcm3x3 *out
);

/* Generate 18-word hardware 1D LUT bank (2 segment-spacing headers + 16 knot words). */
void pro_color_build_lut_bank(
    uint32_t profile_id,
    uint32_t bank_idx,
    uint32_t out_words[PRO_LCDC1_LUT_BANK_WORDS]
);

/*
 * Apply hardware LCDC1 Display Color Profile (0..5) strictly to digital MMIO
 * +0x418..+0x42c (CCM) and +0x448..+0x4d4 (LUT0 + LUT1). Optionally mirrors into
 * LCDC1 driver context (ctx_base != NULL) so firmware refreshes preserve it.
 * NEVER touches OLED/LCD SPI voltage or bias registers!
 * Returns 1 on success, 0 on invalid profile or NULL mmio.
 */
uint32_t pro_color_apply_profile(
    ProDisplayColorState *st,
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx_opt,
    uint32_t profile_id
);

/* Invalidate saved stock CCM/LUT snapshot on Rear LCD <-> EVF switch so EVF isn't clobbered! */
void pro_color_notify_panel_switch(ProDisplayColorState *st);

/* Restore exact saved stock LCDC1 CCM (+0x418..+0x42c) & LUT (+0x448..+0x4d4). */
uint32_t pro_color_restore_stock(
    ProDisplayColorState *st,
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx_opt
);

/*
 * Live 0% CPU HW LCDC1 Display Color Profile controller (digital CCM+LUT + 0x01CB15DC shadow ONLY,
 * zero SPI/bias/voltage writes). Guards ctx[0x40]!=0 && ctx[0x00]==1, auto-invalidates snapshot on
 * Rear LCD (1024x768) <-> EVF (1280x960) switch, and O(1) skips unchanged frames.
 */
uint32_t pro_color_profile_apply(uint32_t profile_id);
void     gfx_pro_display_color_sync(void);

/*
 * Safe live Rear LCD 60.00Hz / 59.94Hz SDRAM EEPROM mirror sync (ZERO flash/NVRAM writes).
 * Intentionally passes reload_cb=NULL: verified 0x012642A4 loads static ROM HDMI table 0x016D4DC8,
 * NOT the EEPROM mirror (real mirror period reader is 0x01270458/0x012708BC).
 */
uint32_t pro_lcd60_sync_live(uint32_t mode, uint32_t pal_25p_50p_active);
void     gfx_pro_lcd60_sync(uint32_t pal_25p_50p_active);

/* --- 3. Native Touch-in-Menus Engine (I2C 0x55 1024x768 -> ui_menu_cmd) --- */
#define PRO_TOUCH_LCD_W              1024u
#define PRO_TOUCH_LCD_H              768u

/* Verified GFX100S 2.13 ui_menu_cmd (0x01F35148) command IDs */
#define PRO_MCMD_DOWN                4u
#define PRO_MCMD_UP                  5u
#define PRO_MCMD_RIGHT_ENTER         6u
#define PRO_MCMD_LEFT_BACK           7u
#define PRO_MCMD_PAGE_DOWN           8u
#define PRO_MCMD_PAGE_UP             9u
#define PRO_MCMD_TAB_DOWN            10u
#define PRO_MCMD_TAB_UP              11u
#define PRO_MCMD_OK                  22u
#define PRO_MCMD_BACK                23u

typedef enum {
    PRO_TOUCH_STATE_UP      = 0u,
    PRO_TOUCH_STATE_DOWN    = 1u,
    PRO_TOUCH_STATE_MOVE    = 2u,
    PRO_TOUCH_STATE_CANCEL  = 3u
} ProTouchContactState;

typedef enum {
    PRO_TMENU_CLOSED = 0u,
    PRO_TMENU_MAIN   = 1u,  /* Left tab bar (x<145), 8-row list, right scroll rail */
    PRO_TMENU_DRIVE  = 2u,  /* Left 10-item vertical Drive icon column + sub-list */
    PRO_TMENU_QMENU  = 3u   /* 4x4 (16-tile) Quick Menu grid */
} ProTouchMenuMode;

typedef struct {
    uint8_t  state;         /* ProTouchContactState */
    uint8_t  id;            /* Finger tracking ID from I2C 0x55 */
    uint16_t x;             /* 0..1023 logical Rear LCD X */
    uint16_t y;             /* 0..767  logical Rear LCD Y */
    uint16_t pad;
    uint32_t time_ms;       /* Monotonic millisecond timestamp */
} ProTouchContact;

typedef uint32_t (*ProMenuCmdSink)(
    uint32_t cmd,
    uint32_t menu_handle,
    uint32_t arg2,
    uint32_t arg3,
    void *user
);

typedef struct {
    uint8_t  menu_mode;       /* ProTouchMenuMode */
    uint8_t  tracking;        /* 1 while a primary finger is down */
    uint8_t  active_id;       /* Primary finger ID */
    uint8_t  gesture_kind;    /* 0=NONE, 1=DRAG_V, 2=SWIPE_BACK, 3=Q_SWIPE */

    uint16_t start_x;
    uint16_t start_y;
    uint16_t last_x;
    uint16_t last_y;
    uint32_t start_ms;

    int32_t  drag_accum_y;    /* Remainder pixels for continuous vertical drag */

    /* Logical cursor state tracked for delta navigation & double-tap OK */
    uint8_t  active_tab;      /* Main Menu tab 0..6 */
    uint8_t  active_row;      /* Main Menu row 0..7 or Drive row 0..9 */
    uint8_t  q_col;           /* Q-Menu col 0..3 */
    uint8_t  q_row;           /* Q-Menu row 0..3 */

    uint8_t  last_tap_valid;
    uint8_t  last_tap_zone;   /* 1=MAIN_ROW, 2=DRIVE_ROW, 3=Q_TILE */
    uint8_t  last_tap_idx;    /* Row or tile index of previous tap */
    uint8_t  drag_emitted;    /* Steps emitted during active MOVE (suppresses flick double-scroll!) */
    uint32_t last_tap_ms;
    uint32_t last_event_ms;   /* Last touch timestamp (recovers from dropped I2C UP packets) */
    uint8_t  cursor_synced;   /* 1=shadow cursor synced; 0=physical key moved cursor -> avoid ghost OK */
    uint8_t  reserved1[3];

    uint32_t cmds_emitted;    /* Cumulative commands dispatched */
} ProTouchMenuState;

void pro_touch_menu_init(ProTouchMenuState *st);

/* Notify engine that a physical joystick/dial moved the cursor (prevents ghost single-tap OK). */
void pro_touch_menu_mark_external_nav(ProTouchMenuState *st);

/* Resync shadow cursor from live stock menu state without resetting gesture tracking. */
void pro_touch_menu_sync_cursor(
    ProTouchMenuState *st,
    uint8_t cur_tab,
    uint8_t cur_row,
    uint8_t q_col,
    uint8_t q_row
);

/* Safe live-firmware menu-open check from *(volatile uint8_t *)0x01B08A24 (never 0x01B07E7C!). */
uint32_t pro_touch_menu_is_open_flag(uint32_t stock_menu_word);

/* Switch active menu mode & reset transient gesture tracking cleanly. */
void pro_touch_menu_set_mode(
    ProTouchMenuState *st,
    uint32_t menu_mode,
    uint8_t cur_tab,
    uint8_t cur_row,
    uint8_t q_col,
    uint8_t q_row
);

/*
 * Feed one I2C 0x55 contact event into the Touch-in-Menus engine.
 * Emits native ui_menu_cmd (0x01F35148) actions via sink.
 * Returns number of menu commands emitted for this event (0 if CLOSED/ignored).
 */
uint32_t pro_touch_menu_process(
    ProTouchMenuState *st,
    const ProTouchContact *contact,
    uint32_t menu_handle,
    ProMenuCmdSink sink,
    void *sink_user
);

/* Helper for live GFX100S firmware: checks menu_ctx (+0xba8) open state safely. */
uint32_t pro_touch_menu_is_native_open(const uint8_t *menu_ctx_ptr);

/* ============================================================================
 * 5. Live GFX100S 2.13 TSK_UI Touch-in-Menus Hook (0x020ACA9C BL -> 0x021F856C)
 * ============================================================================ */

#define PRO_TOUCH_UI_RECV_HOOK_ADDR  0x020ACA9Cu  /* Single-word BL 0x021F856C in 0x020ACA6C */
#define PRO_TOUCH_UI_RECV_ORIG_WORD  0xEB052EB2u  /* Expected stock instruction at 0x020ACA9C */
#define PRO_TOUCH_UI_QUEUE_RECV_FN   0x021F856Cu  /* Stock TSK_UI event dequeue helper */
#define PRO_MENU_GET_INFO_FN_ADDR    0x010223E4u  /* Stock menu info query (root & child) */
#define PRO_MENU_OPEN_BYTE_ADDR      0x01B08A24u  /* u8: 0x01B07E7C + 0xBA8 (1 = menu open) */
#define PRO_TP_GATE_HOOK_ADDR        0x0124DFD8u  /* ldrb r3, [r4, #3] in TSK_TOUCHPANEL */
#define PRO_TP_GATE_ORIG_WORD        0xE5D43003u  /* Expected stock instruction at 0x0124DFD8 */
#define PRO_TP_ENABLE_BYTE_ADDR      0x018A404Bu  /* u8: 0x018A4048 + 3 (stock tp_set_en flag) */
#define PRO_TP_GESTURE_CLEAR_FN_ADDR 0x0124FC70u  /* Leaf void(void): zeros 0x018A4098..0x018A40F3 */
/* ABI-stable getter gfx_pro_native_menus_get_touch_menu() from pro_native_menus.h */

/* Stock GFX100S 2.13 TSK_UI Touch Gesture & Physical Key Event IDs */
#define PRO_EV_KEY_EXE_OK            1u           /* EXE_M (MENU/OK press) */
#define PRO_EV_KEY_DISP_BACK         9u           /* DISP_B (DISP/BACK press) */
#define PRO_EV_KEY_8DIR_U            58u          /* Focus lever UP */
#define PRO_EV_KEY_8DIR_R            60u          /* Focus lever RIGHT */
#define PRO_EV_KEY_8DIR_D            62u          /* Focus lever DOWN */
#define PRO_EV_KEY_8DIR_L            64u          /* Focus lever LEFT */
#define PRO_EV_KEY_8DIR_PUSH         66u          /* Focus lever PUSH */
#define PRO_EV_TP_GESTURE_UNTOUCH    0xB00Cu
#define PRO_EV_TP_GESTURE_PRESS      0xB00Du
#define PRO_EV_TP_GESTURE_LONGPRESS  0xB00Eu
#define PRO_EV_TP_GESTURE_TAP        0xB00Fu
#define PRO_EV_TP_GESTURE_DOUBLETAP  0xB010u
#define PRO_EV_TP_GESTURE_DRAG       0xB011u
#define PRO_EV_TP_GESTURE_FLICK      0xB012u
#define PRO_EV_TP_GESTURE_LONGFLICK  0xB013u
#define PRO_EV_TP_GESTURE_PINCH      0xB014u
#define PRO_EV_TP_GESTURE_DRAG_END   0xB015u      /* Emitted as 2-finger drag / pinch move @ 0x0124EB74 */
#define PRO_EV_TP_GESTURE_PINCH_END  0xB016u      /* Emitted as 2-finger drag / pinch end  @ 0x0124EBD8 */

typedef struct {
    uint32_t touch_mode;     /* 0=OFF, 1=TAP+DRAG, 2=TAP ONLY */
    uint32_t menu_open;      /* 1 if native menu is open */
    uint32_t is_child;       /* 1 if focused inside child submenu */
    uint32_t menu_type;      /* FujiMenuTable.menu_type (13 = DRIVE, else MAIN/SUB) */
    uint32_t menu_handle;    /* Active FujiMenuTable table_id for ui_menu_cmd */
    uint32_t cur_idx;        /* Current item index in active menu */
    uint32_t page_top;       /* Top visible item index on current page */
    uint32_t total_items;    /* Total items in active menu */
    uint32_t items_per_page; /* Visible rows per page (typically 8) */
} ProTouchLiveMenuCtx;

/* Persistent live gesture state for TSK_UI TP_GESTURE_* event translation */
typedef struct {
    uint8_t  drag_active;
    uint8_t  drag_emitted;
    uint8_t  swipe_emitted;
    uint8_t  active_tab;
    int32_t  start_drag_x;
    int32_t  start_drag_y;
    int32_t  prev_drag_y;
    int32_t  drag_accum_y;
    uint32_t last_menu_handle;
    uint32_t touch_hits;
    uint32_t cmds_dispatched;
} ProTouchUiLiveState;

void pro_touch_ui_live_init(ProTouchUiLiveState *st);

/*
 * Pure, host-testable & ARM-live TSK_UI touch-in-menus dispatcher.
 * Translates stock TP_GESTURE_* (0xB00C..0xB015) events when a menu is open:
 *   - Tap on non-selected row -> steps cursor via cmd_sink(DOWN/UP)
 *   - Tap on already-selected row / Double-Tap / Right rail / Left flick -> rewrites event to EXE_M (1)
 *   - Tap on Back corner / Right swipe / Right flick -> rewrites event to DISP_B (9)
 *   - Vertical drag (mode=1 TAP+DRAG) -> smooth row steps via cmd_sink(DOWN/UP)
 *   - Vertical flick (mode=1 TAP+DRAG) -> page jump via cmd_sink(PAGE_DOWN/PAGE_UP)
 *   - Mode=2 (TAP ONLY) -> suppresses DRAG/FLICK while keeping TAP & BACK active.
 * Returns number of actions emitted (including key event rewrites).
 */
uint32_t gfx_pro_touch_ui_dispatch_event(
    ProTouchUiLiveState *st,
    uint32_t *ev_id_ptr,
    uint32_t *ev_sub_ptr,
    uint32_t *ev_payload_ptr,
    const ProTouchLiveMenuCtx *ctx,
    ProMenuCmdSink cmd_sink,
    void *sink_user
);

/* Live C hook invoked from gfx_pro_tramp_touch_ui_recv on TSK_UI after stock 0x021F856C */
void gfx_pro_hook_touch_ui_recv(
    uint32_t *ev_id_ptr,
    uint32_t *ev_sub_ptr,
    uint32_t *ev_payload_ptr
);

/* Live C hook invoked from gfx_pro_tramp_tp_gate in TSK_TOUCHPANEL (0x0124DFD8) */
uint32_t gfx_pro_hook_tp_gate(void);

#if defined(__arm__)
/* Naked ARMv7 VFPv4-D16 (integer-only) BL trampoline for 0x020ACA9C (exp_orig 0xEB052EB2) */
uint32_t gfx_pro_tramp_touch_ui_recv(uint32_t *req);
/* Naked ARMv7 VFPv4-D16 (integer-only) BL trampoline for 0x0124DFD8 (exp_orig 0xE5D43003) */
void gfx_pro_tramp_tp_gate(void);
#endif

#endif /* GFX100S_PRO_DISPLAY_TOUCH_60HZ_H */

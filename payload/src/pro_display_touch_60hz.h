/* SPDX-License-Identifier: GPL-2.0-only */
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
#define PRO_LCDC1_MMIO_BASE          0xFFFA9000u  /* Verified xp4-lcdc1 Rear LCD / EVF (0xFFF7A000 is LCDC0 HDMI!) */
#define PRO_LCDC1_SRC_SIZE_OFF       0x0054u      /* [11:0]=width (1024 LCD / 1280 EVF), [27:16]=height */
#define PRO_LCDC_CTX_ARRAY_ADDR      0x01CB0A94u  /* Embedded LcdcCtx[2] array (verified @ 0x01263EE0, 0x01262F10) */
#define PRO_LCDC_CTX_STRIDE          0x0B48u      /* sizeof(LcdcCtx) */
#define PRO_LCDC1_CTX_ADDR           (PRO_LCDC_CTX_ARRAY_ADDR + PRO_LCDC_CTX_STRIDE) /* 0x01CB15DC: LCDC1 (Rear LCD/EVF) */
#define PRO_LCDC1_CTX_PTR_ADDR       PRO_LCDC1_CTX_ADDR /* Back-compat alias (NOT a uint8_t**; embedded struct!) */
#define PRO_UI_MENU_CMD_FN_ADDR      0x01F35148u  /* Stock ui_menu_cmd(cmd, a1, a2, a3) */
#define PRO_MENU_OPEN_FLAG_ADDR      0x01B08A24u  /* *(uint8_t *) != 0 when stock menu open (MenuCtx + 0xBA8) */
#define PRO_MENU_CTX_PTR_ADDR        0x01B07E7Cu  /* MenuCtx.tbl pointer (persists non-zero after menu close!) */
#define PRO_MENU_CTX_OPEN_OFF        0x00000BA8u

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

/* --- 1. Rear LCD 60.00 Hz / 59.94 Hz --- */
typedef enum {
    PRO_LCD_HZ_STOCK   = 0u,  /* 50.00 Hz unless stock asks for more */
    PRO_LCD_HZ_60_00   = 1u,  /* stock's index 11 */
    PRO_LCD_HZ_59_94   = 2u   /* stock's index 1 */
} ProLcdHzMode;

/* The index for the screen that stock is about to open: ours for Live View in the
 * stills position, else the one stock picked. Any unexpected value keeps stock's. */
uint32_t pro_lcd_rate_index(uint32_t mode, uint32_t screen, uint32_t index, const uint8_t *rows);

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
    uint8_t  reserved[2];         /* [0] mark, [1] parts whose original isn't known */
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

/* One table (2 words of segment widths, 16 of points): the camera's own with a profile's
 * offsets, or unchanged when its layout is not the one of stock 2.13. */
void pro_color_build_lut_bank(
    const uint32_t stock[PRO_LCDC1_LUT_BANK_WORDS],
    uint32_t profile_id,
    uint32_t bank_idx,
    uint32_t out_words[PRO_LCDC1_LUT_BANK_WORDS]
);

/*
 * Apply hardware LCDC1 Display Color Profile (0..5) strictly to digital MMIO
 * +0x418..+0x42c (CCM) and +0x448..+0x4d4 (LUT0 + LUT1), and to stock's copy in
 * the LCDC1 driver context. That copy also tells our values from stock's, so only
 * stock's are ever saved as originals.
 * NEVER touches OLED/LCD SPI voltage or bias registers!
 * Returns 1 on success. 0: bad arguments, or stock is still changing its values. Try again.
 */
uint32_t pro_color_apply_profile(
    ProDisplayColorState *st,
    volatile uint32_t *lcdc1_mmio,
    uint8_t *lcdc1_ctx,
    uint32_t profile_id
);

/* Take over from a slot with older code that left a profile on. */
void pro_color_adopt_foreign(ProDisplayColorState *st, const uint8_t *lcdc1_ctx);

/*
 * Live 0% CPU HW LCDC1 Display Color Profile controller (digital CCM+LUT + 0x01CB15DC shadow ONLY,
 * zero SPI/bias/voltage writes). Guards ctx[0x40]!=0 && ctx[0x00]==1.
 */
uint32_t pro_color_profile_apply(uint32_t profile_id);
void     gfx_pro_display_color_sync(void);
/* One copy for both slots, in pro_osd_abgr_hook.c. */
ProDisplayColorState *pro_color_shared(void);
uint8_t *pro_color_shared_lock(void);
uint8_t *pro_lcd_armed_shared(void);          /* same area: LCD REFRESH was on since the start */
uint32_t pro_color_shared_last(void);   /* the profile a slot turned on last */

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

#define PRO_TOUCH_NOBODY             1u           /* owner of a touch that is over, or began where no list is drawn */
#define PRO_TOUCH_LATER              2u           /* owner of a touch that began while SET UP was opening */
#define PRO_TOUCH_KEEP               0x1Du        /* what stock's keys pass with commands 22 and 23 */

enum { PRO_TOUCH_KEYS_ONLY, PRO_TOUCH_PAGE, PRO_TOUCH_FULL, PRO_TOUCH_POPUP, PRO_TOUCH_WHEEL, PRO_TOUCH_LIST, PRO_TOUCH_COLUMN, PRO_TOUCH_SLIDER, PRO_TOUCH_PLACE, PRO_TOUCH_GRID };

/* What a touch stands for: the key in the low byte, and what follows it as events of their own. */
#define PRO_TOUCH_KEY(r)       ((r) & 0xFFu)
#define PRO_TOUCH_THEN_OK      0x100u               /* then OK, if the cursor is on entry r >> 16 by then */
#define PRO_TOUCH_AGAIN        0x200u               /* the page was entered: look again, the tap is not used up */
#define PRO_TOUCH_MORE(n)      ((uint32_t)(n) << 12)  /* the same key n times more, up to 7 */
#define PRO_TOUCH_THEN(key, n) ((uint32_t)(key) << 16 | (uint32_t)(n) << 24 | 0x800u)       /* then this key n times */
#define PRO_TOUCH_TAB(k)       (((uint32_t)(k) + 1u) << 16 | 0x400u)   /* then tab k */

typedef struct {
    uint32_t touch_mode;     /* 1=TAP+SCROLL, 2=TAP ONLY */
    uint32_t beside;         /* 1: a list of values nobody has looked at yet. Only a tap beside it acts, as BACK */
    uint32_t kind;           /* how the list is drawn */
    uint32_t level;          /* 0 cursor in the tab column, 1 a page, 2 below it */
    uint32_t menu_handle;    /* FujiMenuTable id for ui_menu_cmd */
    uint32_t row;            /* entry under the cursor */
    uint32_t top;            /* first drawn row, counting only entries that are not hidden */
    uint32_t visible;        /* entries that are not hidden */
    uint32_t entries;
    uint32_t rows;           /* rows on a page */
    uint32_t tab, tabs, setup_tab;   /* tab: also the column the cursor is in */
    uint32_t greyed_tabs;    /* one bit for each */
    uint32_t entered;        /* this touch has just moved the cursor from the tabs to the page */
    uint32_t mid;            /* columns and sliders: where the marked value stands, 0 not known */
    uint32_t split[2];       /* columns: the lines between them, 0 none. A list on a page of its own: where its rows begin */
    uint32_t ends;           /* columns: nothing is drawn beyond the first and the last value. Such a list: its last line says OK */
    uint32_t picker;         /* MY MENU SETTING: 1 its pages with tabs, 2 its lists without. Their rows begin at the top */
    uint32_t boxes;          /* boxes to tick: one tap does it */
    uint32_t left_sets;      /* WHITE BALANCE: LEFT sets the value, OK opens its shift */
    uint32_t lifted;         /* no finger on the panel */
    const uint8_t *state;    /* per entry: 0 or 1 usable, 2 greyed, 3 hidden */
    uint32_t (*row_now)(void *user);
} ProTouchLiveMenuCtx;

/* Shared by both slots. 32 bytes as before: the memory behind it must not move. */
typedef struct {
    uint16_t id[2];          /* stock's numbers of the last two touches, or of the one still down and the last */
    uint16_t from_x, from_y; /* where the one that moved went down: stock gives it with the first DRAG only */
    uint32_t owner[2];       /* the list each began on, PRO_TOUCH_NOBODY, or 0 for stock's own */
    uint32_t quiet;          /* 10 ms tick of the last OK or BACK by touch */
    uint16_t moved_id;
    uint8_t  moved;          /* moved_id has moved a little (2, still a tap), was held (1) or has moved half a row (3): no tap any more */
    int8_t   rows;           /* rows it has scrolled */
    uint32_t touch_hits;
    uint32_t cmds_dispatched;
} ProTouchUiLiveState;

_Static_assert(sizeof(ProTouchUiLiveState) == 32, "shared memory moved");

void     pro_touch_ui_live_init(ProTouchUiLiveState *st);
void     pro_touch_ui_contact(ProTouchUiLiveState *st, uint32_t id, uint32_t held, uint32_t owner);
uint32_t pro_touch_ui_owner(const ProTouchUiLiveState *st, uint32_t id);

/* One touch event (p: number, x, y, x and y of the event before) on the list it began on. A tap on another row moves the cursor
 * there, a tap on the cursor's row is OK, a tap beside a popup, on a page's left strip or on BACK is BACK, and so is a
 * swipe to the right. A drag moves the cursor row by row, a flick turns the page. Returns the key to press, or 0. */
uint32_t gfx_pro_touch_ui_dispatch_event(
    ProTouchUiLiveState *st,
    uint32_t ev,
    const uint32_t *p,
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
/* Entry of 0x0228F8DC, which picks the rate for a screen, and 0x02389BE0 (bl 0x01251370),
 * where Live View reads the running rate back */
uint32_t gfx_pro_hook_lcd_pick(uint32_t index, uint32_t screen);
void     gfx_pro_tramp_lcd_pick(void);
void     gfx_pro_hook_lcd_class(uint8_t *now);
#endif

#endif /* GFX100S_PRO_DISPLAY_TOUCH_60HZ_H */

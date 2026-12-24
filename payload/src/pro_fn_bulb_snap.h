/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro Firmware Suite — Physical Fn Custom Bindings, Minimalist Programmable
 * Bulb Timer (1s - 999m), Hyperfocal Snap Focus (Hyperfocal Fastshot), 3-Arrow
 * Converging MF Guide, and 4 px Red REC Tally Border.
 *
 * Strictly freestanding, pure-integer ARMv7 (`-mfpu=vfpv3-d16`, ZERO VFP/NEON,
 * ZERO D16..D31 registers, max stack < 256 B, zero libc/malloc, zero BKUP writes).
 */

#ifndef GFX100S_PRO_FN_BULB_SNAP_H
#define GFX100S_PRO_FN_BULB_SNAP_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t  u8;
typedef int8_t   i8;
typedef uint16_t u16;
typedef int16_t  i16;
typedef uint32_t u32;
typedef int32_t  i32;
typedef uint64_t u64;

/* ============================================================================
 * 1. Verified GFX100S 2.13 Fn Button Hook Addresses & Action IDs (Zero BKUP!)
 * ============================================================================ */

/* Native Stock FUNCTION (Fn) SETTING addresses verified in stock v2.13 RAM */
#define GFX_FN_MENU_TBL_ADDR         0x01573210u /* FujiMenuTable (root=253, dgrp=0x43c, 61 stock entries) */
#define GFX_FN_MENU_ENTRIES_ADDR     0x01572480u /* 61 x 8B FujiMenuEntry + 0x7FFFFFFE sentinel */
#define GFX_FN_MENU_PROPS_ADDR       0x01572670u /* 61 x 48B FujiMenuItemProps + 0xFFFFFFFF sentinel */
#define GFX_FN_STOCK_ENTRY_COUNT     61u
#define GFX_FN_GET_ASSIGNED_ADDR     0x01159020u /* u32 get_fn_button_assigned_func(u32 btn_id) */
#define GFX_FN_DISPATCH_ADDR         0x020DEBC8u /* Master 110-case Fn dispatcher (jt @ 0x020DEBF4) */
#define GFX_FN_DGRP_BTN_BASE         0x043Du     /* btn 1..20 -> dgrp 0x43d..0x450 */
#define GFX_FN_MAX_BUTTONS           20u         /* 13 physical Fn buttons + 4 Touch-Fn + 3 dial/aux */
#define GFX_FN_MENU_SENTINEL_VAL     0x7FFFFFFEu
#define GFX_FN_PROPS_SENTINEL_WORD   0xFFFFFFFFu
#define GFX_FN_DEFAULT_ICON_ID       0xFF000B43u /* Verified stock Fn icon @ 0x01572670[0].w[1] */

/* Custom Pro Fn dispatch IDs (100..108, 9 assignable Pro actions).
 * NOTE from 2.13 binary audit of 0x01572480: stock table contains dormant IDs 100/101
 * (jumping to default 0x020e0ba0) and active ID 102 (0x020dff50, MSG 0x0ce9).
 * For zero-overlap native menu injection at integration time, PRO_FN_SAFE_HIGH_BASE (110)
 * provides 9 strictly unused contiguous IDs (110..118) above the 0..109 jump table. */
#define PRO_FN_ID_BASE               100u
#define PRO_FN_ID_COUNT              9u
#define PRO_FN_ID_MAX                (PRO_FN_ID_BASE + PRO_FN_ID_COUNT - 1u) /* 108 */
#define PRO_FN_SAFE_HIGH_BASE        110u
#define PRO_FN_ID_SCREENSHOT         119u /* Strictly above stock 0..109 & Pro 110..118 */
#define PRO_FN_SCREENSHOT_DEFAULT_SLOT 1u /* Fn1 (dgrp 0x43D, top shutter-side button) */

enum {
    PRO_SCR_MENU_OFF           = 0u, /* PRO_MENU_PRO_FN_SHORTCUTS = 0: stock passthrough */
    PRO_SCR_MENU_SCREENSHOT_FN = 1u, /* Bind Fn1 (slot 1) -> Screenshot to A:\SCR_XXXX.BMP */
    PRO_SCR_MENU_THEME         = 2u,
    PRO_SCR_MENU_STARLIGHT     = 3u,
    PRO_SCR_MENU_SURROUND      = 4u
};

enum {
    PRO_FN_ID_LIVE_ND          = 100u, /* Cycle Software Live ND (OFF -> ND2..ND128) */
    PRO_FN_ID_SNAP_FOCUS       = 101u, /* Toggle / cycle Hyperfocal Snap Focus fastshot */
    PRO_FN_ID_BULB_TIMER       = 102u, /* Start / stop Minimalist Programmable Bulb Timer */
    PRO_FN_ID_GLASS_EFFECT     = 103u, /* Toggle frosted smoked-glass translucent menu */
    PRO_FN_ID_STARLIGHT_MODE   = 104u, /* Toggle Starlight EVF + Red Night Theme 3 */
    PRO_FN_ID_CINEMA_SCOPES    = 105u, /* Step through the CINEMA SCOPES choices */
    PRO_FN_ID_FOCUS_POINT_DISP = 106u, /* Toggle 3-Arrow MF Guide / Focus Point HUD */
    PRO_FN_ID_IBIS_AUTO_LEVEL  = 107u, /* Toggle IBIS Optical Auto-Horizon (0.00 deg) */
    PRO_FN_ID_SURROUND_VIEW    = 108u  /* Cycle Pro Surround View (XPan/3:4/1:1/Scope/RF) */
};

/* Native Stock MenuTable / MenuEntry / MenuItemProps binary layouts (verified 2.13) */
typedef struct {
    u32 item_val;
    u32 sub_tbl_ptr;
} ProFujiMenuEntry;

typedef struct {
    /* Verified 2.13 kind=10 Fn props @ 0x01572670 (all 61 stock entries):
     * w[0]=0, w[1]=icon ID (0xFF000B30..0xFF000B76), w[2]=label MSG ID / ASCII ptr, w[3..11]=0 */
    u32 w[12];
} ProFujiMenuProps48;

typedef struct {
    u16 root_or_id;
    u8  kind;
    u8  pad0;
    u16 disp_grp;
    u16 pad1;
    u32 items_per_page;
    u32 flags;
    u32 parent_ptr;
    u32 entries_ptr;
    u32 props_ptr;
    u16 tbl_id;
    u16 pad2;
} ProFujiMenuTable32;

/* Pure RAM-resident Fn button state (ZERO writes to stock BKUP NVRAM!) */
typedef struct {
    u16 btn_binding[GFX_FN_MAX_BUTTONS + 1u]; /* Index 1..20: 0 = stock passthrough, else 100..108 */
    u8  live_nd_level;         /* 0=OFF, 1..7 = ND2..ND128 */
    u8  snap_focus_enabled;    /* 0=OFF, 1=ON */
    u8  bulb_timer_active;     /* 0=IDLE, 1=ARMED/EXPOSING */
    u8  glass_effect_on;       /* 0=OFF, 1=ON */
    u8  starlight_mode_on;     /* 0=OFF, 1=ON */
    u8  scopes_mode;           /* 0..7, as in the CINEMA SCOPES row */
    u8  focus_guide_on;        /* 0=OFF, 1=3-ARROW MF GUIDE */
    u8  ibis_auto_level_on;    /* 0=OFF, 1=ON */
    u8  surround_view_mode;    /* Native SURROUND VIEW value 0..8 */
    u8  rec_tally_active;      /* 0=OFF, 1=RECORDING (4px Red Tally Border) */
    u16 dispatch_count;        /* Telemetry counter */
} ProFnState;

typedef struct {
    u8  handled;               /* 1 if custom Pro Fn ID handled, 0 -> pass to stock 0x020DEBC8 */
    u8  action_idx;            /* 0..8 */
    u8  new_value;             /* Updated mode/toggle value */
    u8  reserved;
    const char *toast_label;   /* Short ASCII HUD confirmation label */
} ProFnDispatchResult;

void        gfx_pro_fn_init(ProFnState *st);
u32         gfx_pro_fn_bind(ProFnState *st, u32 btn_id, u32 func_id);
u32         gfx_pro_fn_unbind(ProFnState *st, u32 btn_id);
u32         gfx_pro_fn_get_binding(const ProFnState *st, u32 btn_id, u32 stock_func_id);
u32         gfx_pro_fn_dispatch(ProFnState *st, u32 func_id, ProFnDispatchResult *out);
/* Live-hook-safe variant for 0x020DEBC8: ONLY handles unused IDs 110..118, passing
 * stock Fn IDs 0..109 (incl. active stock 102 @ 0x020dff50 and 100/101) untouched! */
u32         gfx_pro_fn_dispatch_high_only(ProFnState *st, u32 func_id, ProFnDispatchResult *out);
const char *gfx_pro_fn_action_name(u32 func_id);

/* Clone stock Fn menu list into RAM & append all 9 Pro Fn items (preserves stock sentinels) */
u32 gfx_pro_fn_extend_menu_list(
    const ProFujiMenuEntry *stock_entries,
    const ProFujiMenuProps48 *stock_props,
    u32 stock_count,
    ProFujiMenuEntry *out_entries,     /* capacity >= stock_count + PRO_FN_ID_COUNT + 1 */
    ProFujiMenuProps48 *out_props,     /* capacity >= stock_count + PRO_FN_ID_COUNT + 1 */
    u32 out_capacity,
    u32 fn_id_base                     /* PRO_FN_ID_BASE (100) or PRO_FN_SAFE_HIGH_BASE (110) */
);

/* ============================================================================
 * 2. Minimalist Programmable Bulb Timer (1 s .. 999 m = 59,940 s)
 * ============================================================================ */

#define PRO_BULB_MIN_SEC        1u
#define PRO_BULB_MAX_SEC        59940u  /* 999 min 00 sec */
#define PRO_BULB_DIM_AFTER_MS   5000u   /* Auto-dim main screen after 5 s (less heat and light) */
#define PRO_BULB_WAKE_BEFORE_MS 2000u   /* Auto-wake main screen 2 s before completion */

enum {
    BULB_ST_IDLE      = 0,
    BULB_ST_LEAD_IN   = 1, /* Optional 2s/10s self-timer anti-vibration countdown */
    BULB_ST_EXPOSING  = 2, /* Shutter open, counting down */
    BULB_ST_PAUSED    = 3, /* Paused during lead-in (active exposure cancel closes shutter) */
    BULB_ST_DONE      = 4,
    BULB_ST_CANCELLED = 5
};

enum {
    BULB_CMD_NONE          = 0,
    BULB_CMD_OPEN_SHUTTER  = 1,
    BULB_CMD_CLOSE_SHUTTER = 2,
    BULB_CMD_SCREEN_DIM    = 3,
    BULB_CMD_SCREEN_WAKE   = 4,
    BULB_CMD_COMPLETE      = 5,
    BULB_CMD_CANCELLED     = 6
};

typedef struct {
    u32 target_sec;       /* 1 .. 59940 (1 s .. 999 m) */
    u32 lead_in_sec;      /* 0, 2, or 10 s anti-shake delay before shutter opens */
    u32 elapsed_ms;       /* Elapsed ms in current phase */
    u32 remaining_ms;     /* Remaining ms in current phase */
    u16 progress_q12;     /* 0..4096 (0.0..100.0%) */
    u16 disp_min;         /* Remaining minutes 0..999 */
    u8  disp_sec;         /* Remaining seconds 0..59 */
    u8  state;            /* BULB_ST_* */
    u8  screen_dimmed;    /* 1 when main LCD auto-dimmed during long exposure */
    u8  auto_dim_enable;  /* 1 = Minimalist auto-dim after 5s, wake at <=2s */
} ProBulbTimer;

typedef struct {
    u8  cmd_type;         /* BULB_CMD_* */
    u8  shutter_open;     /* 1 while exposure shutter is open */
    u8  screen_dimmed;    /* Current minimalist screen-dim state */
    u8  reserved;
    u16 disp_min;
    u8  disp_sec;
    u8  lead_in_active;
} ProBulbCmd;

void gfx_pro_bulb_init(ProBulbTimer *bt, u32 target_sec, u32 lead_in_sec, u8 auto_dim);
u32  gfx_pro_bulb_set_duration(ProBulbTimer *bt, u32 target_sec);
u32  gfx_pro_bulb_adjust_sec(ProBulbTimer *bt, i32 delta_sec);
u32  gfx_pro_bulb_step_preset(ProBulbTimer *bt, i32 dir);
u32  gfx_pro_bulb_start(ProBulbTimer *bt, ProBulbCmd *cmd);
u32  gfx_pro_bulb_pause_toggle(ProBulbTimer *bt, ProBulbCmd *cmd);
u32  gfx_pro_bulb_cancel(ProBulbTimer *bt, ProBulbCmd *cmd);
u32  gfx_pro_bulb_tick_ms(ProBulbTimer *bt, u32 dt_ms, ProBulbCmd *cmd);

/* Render Native (High-Clarity) Bulb Timer HUD onto XP4 ABGR8888 OSD.
 * `starlight_mode`: 0 = Native Stock (white/sky-blue #6AB4FF/red #D92323),
 *                   1 = Starlight Crimson Red (#E04030) night-vision palette. */
u32 gfx_pro_bulb_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    const ProBulbTimer *bt,
    u8  starlight_mode
);

/* ============================================================================
 * 3. Hyperfocal Snap Focus (Hyperfocal Fastshot) + 3-Arrow MF Guide
 *    + 4 px Red REC Tally Border
 * ============================================================================ */

#define PRO_SNAP_DIST_INF_MM    0xFFFFFFFFu
#define PRO_IMX461_COC_STD_UM   36u  /* IMX461 43.8x32.9 mm medium-format standard CoC */
#define PRO_IMX461_COC_CRIT_UM  25u  /* Critical 102 MP CoC */

enum {
    SNAP_PRESET_1_0M  = 0,
    SNAP_PRESET_1_5M  = 1,
    SNAP_PRESET_2_0M  = 2,
    SNAP_PRESET_2_5M  = 3,
    SNAP_PRESET_3_0M  = 4,
    SNAP_PRESET_5_0M  = 5,
    SNAP_PRESET_INF   = 6,
    SNAP_PRESET_HYPER = 7,
    SNAP_PRESET_COUNT = 8
};

typedef struct {
    u16 focal_mm;          /* Lens focal length in mm (14..500) */
    u16 aperture_x10;      /* F-number x 10 (e.g. 28 = f/2.8, 80 = f/8.0, range 10..640) */
    u16 coc_um;            /* Circle of confusion in microns (default 36 um for IMX461) */
    u16 mfd_mm;            /* Lens minimum focus distance in mm (e.g. 400 mm) */
    i16 spi0_inf_pos;      /* Calibrated SPI0 motor position at infinity */
    i16 spi0_mfd_pos;      /* Calibrated SPI0 motor position at MFD */
    i16 cur_spi0_pos;      /* Current lens SPI0 focus position */
    u8  preset_idx;        /* SNAP_PRESET_* (0..7) */
    u8  enabled;           /* 1 = Snap Focus armed */
} ProSnapConfig;

typedef struct {
    u32 snap_dist_mm;      /* Effective focus distance in mm (PRO_SNAP_DIST_INF_MM if inf) */
    u32 hyperfocal_mm;     /* Computed hyperfocal distance in mm */
    u32 dof_near_mm;       /* Near sharpness limit in mm */
    u32 dof_far_mm;        /* Far sharpness limit in mm (PRO_SNAP_DIST_INF_MM if inf) */
    i16 spi0_target_pos;   /* Deterministic SPI0 focus motor target */
    i16 spi0_delta;        /* Signed SPI0 step command from cur_spi0_pos */
    u8  preset_idx;
    u8  is_hyperfocal;     /* 1 if far limit reaches infinity */
    u16 reserved;
} ProSnapResult;

u32 gfx_pro_snap_compute(const ProSnapConfig *cfg, ProSnapResult *out);
u32 gfx_pro_snap_cycle_preset(ProSnapConfig *cfg, i32 dir, ProSnapResult *out);

/* Render Native EV-meter-style Snap Focus DoF scale onto XP4 ABGR8888 OSD */
u32 gfx_pro_snap_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    const ProSnapConfig *cfg,
    const ProSnapResult *res,
    u8  starlight_mode
);

/* 3-arrow 3 converging arrows MF Guide anchored on active subject/eye box */
typedef struct {
    i16 box_x0, box_y0, box_x1, box_y1; /* Tracked subject/eye bounding box */
    i16 defocus_q8;        /* Signed defocus: <0 front-focus, >0 back-focus, 0 exact lock */
    u16 lock_thresh_q8;    /* Lock threshold (default 18 -> |defocus| <= 18 = GREEN LOCK) */
    u8  confidence;        /* 0..255 PDAF/CDAF confidence (0 -> hide arrows) */
    u8  draw_subject_box;  /* 1 = also draw corner brackets around subject box */
    u16 reserved;
} ProMfGuideState;

enum {
    MF_GUIDE_HIDDEN      = 0,
    MF_GUIDE_FRONT_FOCUS = 1,
    MF_GUIDE_BACK_FOCUS  = 2,
    MF_GUIDE_APPROACHING = 3,
    MF_GUIDE_LOCKED      = 4
};

u32 gfx_pro_mf_3arrow_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    const ProMfGuideState *mf,
    u8  starlight_mode
);

/* Unmistakable 4 px Stock Red (#D92323) REC Tally frame + [REC] timecode pill */
u32 gfx_pro_rec_tally_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    u32 rec_elapsed_sec,
    u8  blink_phase,       /* 0 or 1 for REC dot blink */
    u8  starlight_mode
);

/* ============================================================================
 * 4. Screenshot to SD Card (`A:\SCR_0001.BMP`, uncompressed 24-bit BGR)
 * ============================================================================ */

#define PRO_SCR_MAX_W                1280u
#define PRO_SCR_MAX_H                960u
#define PRO_SCR_MAX_VID_W            2048u
#define PRO_SCR_MAX_VID_H            1536u
#define PRO_SCR_MAX_INDEX            9999u

typedef struct {
    const u32 *osd_abgr;         /* XP4 ABGR8888: byte0=A, byte1=B, byte2=G, byte3=R */
    u32        osd_w;
    u32        osd_h;
    u32        osd_stride_px;
    const u8  *vid_yycbcr;       /* Optional XP4 YyCbCr422: [Y0, Y1, Cb, Cr] */
    u32        vid_w;
    u32        vid_h;
    u32        vid_stride_bytes;
    u32        vid_active;       /* 1 if Live View / Playback video plane is active */
} ProScreenshotPlane;

typedef struct {
    u32 (*open_fn)(const char *path, u32 mode);
    i32 (*write_fn)(u32 fh, u32 len, const void *buf);
    i32 (*close_fn)(u32 fh);
    void (*sleep_ms_fn)(u32 ms);
    u8 *buf;          /* larger work memory, or 0 for the small one of our own */
    u32 buf_bytes;
} ProScreenshotFsOps;

void gfx_pro_screenshot_format_path(u32 idx, char out[16]);
u32  gfx_pro_screenshot_write_bmp(
    const ProScreenshotPlane *src,
    const char *path,
    const ProScreenshotFsOps *fs
);
u32  gfx_pro_screenshot_to_sd(void);
u32  gfx_pro_fn_tramp_eval_state(
    ProFnState *st,
    u32 menu_val,
    u32 btn_slot,
    u32 stock_func_id,
    ProFnDispatchResult *out
);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_FN_BULB_SNAP_H */

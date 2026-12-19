/*
 * GFX100S (Firmware 2.13) Top Sub-LCD (`TSK_DOTLCD`, 304x230 1-bit) Pro HUD Engine
 *
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-Os -mfpu=vfpv3-d16 -Wall -Wextra -Werror`):
 *   - 100% pure integer math (ZERO VFP/NEON, ZERO D16..D31 / Q8..Q15)
 *   - ZERO undefined external symbols (*UND*)
 *   - ZERO 64-bit EABI division (__aeabi_ldivmod)
 *   - ZERO BKUP / NAND / NOR flash writes
 *   - Automatically respects stock Black-BG vs White-BG SPI polarity (0x0124CB5C)
 *   - Never overlaps Virtual Dials (auto-skips) or active stock widgets
 *   - Lean footprint: <= 12 KiB linked (--gc-sections) across all 6 Pro views!
 */

#ifndef GFX100S_PRO_TOPLCD_HUD_H
#define GFX100S_PRO_TOPLCD_HUD_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Verified GFX100S v2.13 Top Sub-LCD (`TSK_DOTLCD`) Hardware & FW Addresses
 * ========================================================================= */
#define PRO_TOPLCD_WIDTH               304u
#define PRO_TOPLCD_HEIGHT              230u
#define PRO_TOPLCD_STRIDE              38u       /* 304 / 8 bytes per row */
#define PRO_TOPLCD_FB_BYTES            0x2224u   /* 38 * 230 = 8,740 bytes */

#define PRO_TOPLCD_STRUCT_ADDR         0x0187AF04u
#define PRO_TOPLCD_FLAG_AE_ADDR        0x0187AFB2u /* +0xAE: force-invert flag */
#define PRO_TOPLCD_FLAG_AF_ADDR        0x0187AFB3u /* +0xAF: 1=Black BG, 0=White BG */
#define PRO_TOPLCD_FB_ADDR             0x0187AFB4u /* +0xB0: 304x230 1-bit FB (180-deg rotated) */
#define PRO_TOPLCD_SPI_PKT_ADDR        0x0189F418u /* 0x1308 words SPI ch 4 DMA packet */

#define PRO_TOPLCD_FLUSH_FN_ADDR       0x0124C9F4u /* stock dotlcd_flush(uint32_t arg) */
#define PRO_TOPLCD_UPDATE_RECT_FN_ADDR 0x0124BF54u /* stock dotlcd_update_rect(x,y,w,h,flg,cb) */
#define PRO_TOPLCD_BLIT_API_ADDR       0x0124C244u /* stock dotlcd_blit_1bit(bmp,x,y,w,h,cb) */
#define PRO_TOPLCD_FLUSH_CALL_CASE6    0x0124CD7Cu /* bl 0x0124c9f4 (init/power-off flush) */
#define PRO_TOPLCD_FLUSH_CALL_CASE7    0x0124D2F0u /* bl 0x0124c9f4 (TSK_DOTLCD case 7) */
#define PRO_TOPLCD_FLUSH_CALL_CASE8    0x0124D33Cu /* bl 0x0124c9f4 (TSK_DOTLCD case 8) */
#define PRO_TOPLCD_FLUSH_CALL_CASE9    0x0124D390u /* bl 0x0124c9f4 (TSK_DOTLCD case 9) */
#define PRO_TOPLCD_POWEROFF_CALL_ADDR  0x012EEDF0u /* bl 0x0124bf54 (initcont power-off flush) */

#define PRO_TOPLCD_UI_WIDGET_TBL_ADDR  0x03A35F20u /* 128 slots x 204 B */
#define PRO_TOPLCD_UI_WIDGET_SLOTS     128u
#define PRO_TOPLCD_UI_WIDGET_STRIDE    204u
#define PRO_TOPLCD_UI_SCENE_ID_ADDR    0x03AB7F1Cu /* u16 active UILIB scene ID (54=Still, 50=Movie) */

/* Verified GFX100S v2.13 stock `dotlcd` ROM glyph table (zero ROM bytes in source!) */
#define PRO_TOPLCD_ROM_FONT_TBL_ADDR   0x015E0454u /* 5516 entries x {u32 w, u32 h, u32 ptr} */
#define PRO_TOPLCD_ROM_FONT_ENTRIES    5516u
#define PRO_TOPLCD_ROM_BANK_SM_BASE    5103u       /* 47 glyphs, 14x30 (16px ink) rounded sans */
#define PRO_TOPLCD_ROM_BANK_LG_BASE    5150u       /* 47 glyphs, 24x40 (32px ink) hero sans */

/* Verified live battery/USB-C/thermal telemetry RAM (read-only!) */
#define PRO_TOPLCD_BATT_CTX_ADDR       0x01C5F0E0u
#define PRO_TOPLCD_BATT_SLOT_OFF       0x0051u     /* u8 active battery slot 0=body, 1=grip (0x0121555c) */
#define PRO_TOPLCD_BATT_PCT_OFF        0x0054u     /* u32 0..100 % */
#define PRO_TOPLCD_BATT_STS_OFF        0x005Cu     /* u8 BATT_STS_* + slot*16 (10=AC/init; +0x5D=THERM_STS) */
#define PRO_TOPLCD_BATT_STS_AC         10u
#define PRO_TOPLCD_USBC_VALID_ADDR     0x01878F68u /* u8 SubCPU USB-C/batt telemetry valid flag */
#define PRO_TOPLCD_BATT_PRESENT_ADDR   0x01878F6Cu /* u8 smart-battery present/valid (0x0120AF54) */
#define PRO_TOPLCD_USBC_CHG_ADDR       0x01879066u /* u8 USB-C charging active (0x01879014+0x52, 0x0120B1AC) */
#define PRO_TOPLCD_USBC_PD_PWR_ADDR    0x01878F72u /* u8 USB-C PD external power active */

/* Verified safe thermal warning thresholds (strictly display-only; NEVER touches PWBTEMP_LIMIT) */
#define PRO_TOPLCD_TEMP_WARN_PWB_C     55
#define PRO_TOPLCD_TEMP_WARN_BAT_C     48

/* =========================================================================
 * Detected / Selectable Top Sub-LCD Display Views (All 6 Pro Views!)
 * ========================================================================= */
typedef enum GfxProTopLcdMode {
    PRO_TOPLCD_MODE_UNKNOWN        = 0,
    PRO_TOPLCD_MODE_STILL_STANDARD = 1, /* View 1: Zone A + Zone B (DoF/Focus or 3-Axis Level) */
    PRO_TOPLCD_MODE_MOVIE_STANDARD = 2, /* View 2: Cinema Slate (Shutter Angle + Codec + L/R VU + TC) */
    PRO_TOPLCD_MODE_HISTOGRAM      = 3, /* View 4: Shifted/Compacted Full-Space Histogram Pro */
    PRO_TOPLCD_MODE_VIRTUAL_DIALS  = 4, /* Stock full-screen dual dials — strictly untouched! */
    PRO_TOPLCD_MODE_SEQUENCE_SLATE = 5, /* View 3: Unified Bracketing / Long-Exp / Astro Slate */
    PRO_TOPLCD_MODE_POWEROFF       = 6, /* View 5: Zero-Power Persistent Power-Off Owner Screen */
    PRO_TOPLCD_MODE_LEVEL3_FULL    = 7  /* View 6: Full-Canvas 3-Axis Tripod Spirit Level */
} GfxProTopLcdMode;

/* Selectable Zone B (bottom-right Still Standard) widget */
typedef enum GfxProTopLcdZoneB {
    PRO_TOPLCD_ZB_OFF          = 0,
    PRO_TOPLCD_ZB_LEVEL3       = 1, /* Compact 3-axis Roll/Pitch/Yaw mini-level */
    PRO_TOPLCD_ZB_FOCUS_ANGLE  = 2, /* Cinema Shutter Angle + Focus Distance bar */
    PRO_TOPLCD_ZB_DOF_FOCUS    = 3  /* Live Focus Distance & DoF / Hyperfocal Bar + Snap */
} GfxProTopLcdZoneB;

/* Power / Charging state badge */
typedef enum GfxProTopLcdPowerState {
    PRO_TOPLCD_PWR_BATTERY  = 0,
    PRO_TOPLCD_PWR_CHARGING = 1, /* USB-C PD charging bolt */
    PRO_TOPLCD_PWR_AC_EXT   = 2  /* External DC / AC coupler */
} GfxProTopLcdPowerState;

/* Unified Bracketing, Long-Exposure & Sequence Slate Modes */
typedef enum GfxProTopLcdSeqKind {
    PRO_TOPLCD_SEQ_NONE        = 0,
    PRO_TOPLCD_SEQ_AE_BKT      = 1,  /* AE BKT */
    PRO_TOPLCD_SEQ_ISO_BKT     = 2,  /* ISO BKT */
    PRO_TOPLCD_SEQ_FSIM_BKT    = 3,  /* FSIM BKT */
    PRO_TOPLCD_SEQ_DR_BKT      = 4,  /* DR BKT */
    PRO_TOPLCD_SEQ_WB_BKT      = 5,  /* WB BKT */
    PRO_TOPLCD_SEQ_FOCUS_BKT   = 6,  /* FOCUS BKT */
    PRO_TOPLCD_SEQ_PIXEL_SHIFT = 7,  /* PIXEL SHIFT 4/16 */
    PRO_TOPLCD_SEQ_PS_BKT      = 8,  /* PS+BKT */
    PRO_TOPLCD_SEQ_LIVE_ND     = 9,  /* LIVE ND */
    PRO_TOPLCD_SEQ_STAR_TRAILS = 10, /* STAR TRAILS */
    PRO_TOPLCD_SEQ_INTERVAL    = 11, /* INTERVAL */
    PRO_TOPLCD_SEQ_BULB        = 12  /* BULB TIMER */
} GfxProTopLcdSeqKind;

/* =========================================================================
 * Runtime Configuration & Telemetry Structs (Zero BKUP Writes!)
 * ========================================================================= */
typedef struct GfxProTopLcdConfig {
    uint8_t enabled;               /* 0=stock untouched, 1=Pro Top Sub-LCD HUD active */
    uint8_t show_zone_a;           /* 1=Battery % + Thermal + Recipe pill in Zone A */
    uint8_t zone_b_mode;           /* GfxProTopLcdZoneB (default DOF_FOCUS) */
    uint8_t show_hist_bars;        /* 1=Full-Space Shifted Histogram Pro */
    uint8_t hist_compact_shift;    /* 1=Compact/shift 256x144 histogram up to 256x112 */
    uint8_t show_movie_cinema;     /* 1=Cinema Slate in Movie Standard */
    uint8_t enable_poweroff_screen;/* 1=Zero-Power Owner/Telemetry screen on power-off */
    uint8_t stock_batt_visible;    /* 1=reserve bottom-right (248,184,54,40) for stock batt */
    uint8_t force_view;            /* 0=auto-detect, else GfxProTopLcdMode override */
    uint8_t qr_custom_valid;       /* 1=render custom 21x21 QR bits from qr_bits[] */
    uint8_t pad[2];
    char    owner_line1[28];       /* Power-off card line 1 (e.g. "OWNER: YUTING STUDIO") */
    char    owner_line2[28];       /* Power-off card line 2 (e.g. "TEL: +1-555-0199") */
    char    owner_line3[28];       /* Power-off card line 3 (e.g. "MAIL: STUDIO@GFX100S.PRO") */
    uint8_t qr_bits[56];           /* Optional 21x21 = 441-bit packed QR matrix */
} GfxProTopLcdConfig;

typedef struct GfxProTopLcdTelemetry {
    /* Power & Thermal */
    uint8_t  batt_pct;             /* 0..100 */
    uint8_t  power_state;          /* GfxProTopLcdPowerState */
    int16_t  pwb_temp_c;           /* Board temp deg C (-999 = invalid) */
    int16_t  batt_temp_c;          /* Battery temp deg C (-999 = invalid) */

    /* 3-Axis IMU Spirit Level */
    int16_t  roll_deg10;           /* Roll in 0.1 deg (-450..+450) */
    int16_t  pitch_deg10;          /* Pitch in 0.1 deg (-450..+450) */
    int16_t  yaw_rel_deg10;        /* Relative gyro yaw delta in 0.1 deg (-1800..+1800) */

    /* Focus Distance & DoF / Hyperfocal + Snap Focus */
    uint16_t focus_dist_cm;        /* Focus distance in cm (0=unknown, 65535=infinity) */
    uint16_t dof_near_cm;          /* Near DoF limit in cm (0=unknown) */
    uint16_t dof_far_cm;           /* Far DoF limit in cm (65535=infinity / hyperfocal) */
    uint8_t  focus_is_mf;          /* 0=AF, 1=MF */
    uint8_t  snap_focus_on;        /* 1=Snap Focus / Zone Hyperfocal badge */

    /* Cinema Slate: Shutter Angle, Codec/Bitrate, Dual Audio VU, Safety Track, SMPTE TC */
    uint16_t shutter_angle_deg10;  /* Cinema shutter angle in 0.1 deg (1800 = 180.0 deg) */
    uint8_t  audio_l_pct;          /* Left audio VU 0..100 */
    uint8_t  audio_r_pct;          /* Right audio VU 0..100 */
    uint8_t  audio_peak_l_pct;     /* Left peak hold 0..100 */
    uint8_t  audio_peak_r_pct;     /* Right peak hold 0..100 */
    uint8_t  audio_safety_track;   /* 1=show -12dB safety track indicator */
    uint8_t  tc_hh;                /* SMPTE Timecode hours 0..23 */
    uint8_t  tc_mm;                /* SMPTE Timecode minutes 0..59 */
    uint8_t  tc_ss;                /* SMPTE Timecode seconds 0..59 */
    uint8_t  tc_ff;                /* SMPTE Timecode frames 0..59 */
    uint8_t  pad0;

    /* Histogram Pro: Exposure & Shadow/Highlight Clip % (in 0.1% units, e.g. 14 = 1.4%) */
    uint16_t hist_shad_clip_x10;   /* Shadow clip % * 10 */
    uint16_t hist_high_clip_x10;   /* Highlight clip % * 10 */
    int16_t  exp_ev_x10;           /* Exposure comp in 0.1 EV (e.g. +3 = +0.3 EV) */
    uint16_t exp_iso;              /* ISO value (e.g. 160) */
    uint16_t exp_fnum_x10;         /* Aperture f-number * 10 (e.g. 28 = F2.8) */
    uint16_t exp_ss_den;           /* Shutter speed denominator (e.g. 250 = 1/250) */

    /* Unified Bracketing / Long-Exposure / Astro Countdown Slate */
    uint8_t  seq_kind;             /* GfxProTopLcdSeqKind (0 = inactive) */
    uint8_t  seq_show_timer;       /* 1=Giant timer hero (02:14 / 04:00), 0=Giant frame cur/tot */
    uint16_t seq_cur_frame;        /* Current frame/shot index (e.g. 14 or 18) */
    uint16_t seq_total_frames;     /* Total frames/shots (e.g. 40 or 60) */
    uint16_t seq_elapsed_sec;      /* Elapsed seconds (e.g. 134 = 02:14) */
    uint16_t seq_total_sec;        /* Target exposure seconds (e.g. 240 = 04:00) */
    uint16_t sd1_rem_shots;        /* SD1 remaining shots (Power-Off screen) */
    uint16_t sd2_rem_shots;        /* SD2 remaining shots (Power-Off screen) */

    /* Short Display Tags (null-terminated ASCII) */
    char     recipe_tag[8];        /* Active Recipe / LUT: "REALA", "LUT1", "C08" */
    char     codec_tag[16];        /* Cinema codec/bitrate: "H265 720M OG" */
    char     seq_step_tag[16];     /* Bracket step label: "-1.0 EV", "ISO 400", "SOFT", "2.1M" */
} GfxProTopLcdTelemetry;

/* =========================================================================
 * Public API
 * ========================================================================= */

/** Initialize default Pro Top Sub-LCD config. */
void gfx_pro_toplcd_config_defaults(GfxProTopLcdConfig *cfg);

/** Initialize default telemetry with sane neutral values. */
void gfx_pro_toplcd_telemetry_defaults(GfxProTopLcdTelemetry *telem);

/** Global runtime config & telemetry accessors (for native menu & OSD bridge). */
GfxProTopLcdConfig *gfx_pro_toplcd_get_config(void);
GfxProTopLcdTelemetry *gfx_pro_toplcd_get_telemetry(void);

/**
 * Optional host/test binding for Stock's stock `dotlcd` ROM glyph table (`0x015E0454`).
 * On ARMv7 firmware this defaults automatically to the live in-RAM ROM table; on host
 * tests pass the loaded `stock v2.13 RAM` buffer (or NULL to use the 5x7 fallback).
 */
void gfx_pro_toplcd_set_rom_font_base(const uint8_t *rom_base, uint32_t rom_bytes);

/** Return concise uppercase mode badge label for any GfxProTopLcdSeqKind. */
const char *gfx_pro_toplcd_seq_mode_name(GfxProTopLcdSeqKind kind);

/**
 * Pure helper: detect active stock Top Sub-LCD layout from a snapshot of the
 * 128-slot UI widget table (`0x03A35F20`, 26,112 B) and active scene ID (`0x03AB7F1C`).
 */
GfxProTopLcdMode gfx_pro_toplcd_detect_mode(
    const uint8_t *ui_widget_tbl,
    uint32_t ui_widget_tbl_bytes,
    uint16_t scene_id);

/**
 * Pure helper: compute cinema shutter angle (in 0.1 deg, 1..3600) from shutter
 * speed fraction (`ss_num / ss_den` sec) and frame rate (`fps_x100`, e.g. 2398, 2400, 5994).
 */
uint16_t gfx_pro_toplcd_calc_shutter_angle_deg10(
    uint32_t ss_num,
    uint32_t ss_den,
    uint32_t fps_x100);

/**
 * Pure pixel-level renderer: draws all enabled Pro Top Sub-LCD views directly
 * into a 304x230 1-bit monochrome framebuffer (`fb_bytes == 8740`) using stock
 * `TSK_DOTLCD`'s exact 180-degree rotated, MSB-first bit layout (`0x0187AFB4`).
 *
 * Returns bitmask of rendered zones/views:
 *   bit 0 = Zone A (Top-Right Batt/Temp/Recipe)
 *   bit 1 = Zone B (Still Standard DoF/Focus or 3-Axis Level or Focus/Angle)
 *   bit 2 = View 4 (Shifted/Full-Space Histogram Pro)
 *   bit 3 = View 2 (Movie Cinema Slate: Shutter Angle + Codec + L/R VU + TC)
 *   bit 4 = View 3 (Unified Bracketing / Long-Exposure / Sequence Progress Slate)
 *   bit 5 = View 5 (Zero-Power Power-Off Owner Screen)
 *   bit 6 = View 6 (Full-Canvas 3-Axis Tripod Spirit Level)
 */
uint32_t gfx_pro_toplcd_render_fb(
    uint8_t *fb_304x230,
    uint32_t fb_bytes,
    GfxProTopLcdMode mode,
    const GfxProTopLcdConfig *cfg,
    const GfxProTopLcdTelemetry *telem);

/**
 * Render an upright 1-bit MSB-first scratch bitmap (for stock `0x0124c244`)
 * containing Zone A (58x130). Buffer must be >= 8 * 130 = 1,040 bytes.
 */
uint32_t gfx_pro_toplcd_render_zone_a_bitmap(
    uint8_t *out_bmp_58x130,
    uint32_t out_bytes,
    const GfxProTopLcdTelemetry *telem);

/**
 * Live firmware hook replacing `bl 0x0124c9f4` inside `TSK_DOTLCD` (`0x0124cd7c`,
 * `0x0124d2f0`, `0x0124d33c`, `0x0124d390`). Refreshes live battery/AC status,
 * composites the active Pro view onto `0x0187AFB4`, and calls stock `0x0124c9f4(arg)`.
 */
int32_t gfx_pro_toplcd_flush_hook(uint32_t arg);

/**
 * Live firmware hook replacing `bl 0x0124bf54` at `0x012eedf0` inside `initcont`
 * power-off Top Sub-LCD flush. Latches the Zero-Power Power-Off Owner Screen so
 * `TSK_DOTLCD` flushes it cleanly to the Sharp Memory LCD right before power down.
 */
int32_t gfx_pro_toplcd_poweroff_hook(
    uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t flag, uint32_t cb);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_TOPLCD_HUD_H */

/*
 * GFX100S Pro v0.1 — Surround View Overlay & Still Digital Crop Geometry Helper
 *
 * Standalone pure-integer helper ready for integration into `pro_osd_abgr_hook.c`
 * (LCDC1 60 Hz ABGR8888 OSD) without modifying `pro_osd_abgr_hook.c` directly.
 *
 * Verified stock GFX100S v2.13 runtime aspect/crop metadata (read/override in RAM ONLY;
 * NEVER write BKUP/NVRAM):
 *   - `eAspect`              @ 0x01C97F28 (0x01C97EB8 + 0x70, setter 0x0115C260):
 *       0 = 4:3 (NORMAL), 1 = 3:2, 2 = 16:9 (WIDE), 3 = 1:1,
 *       4 = 65:24, 5 = 5:4, 6 = 7:6, 7 = 17:9
 *   - `eRafAspect`           @ 0x01CC0AA2 (0x01CBFB70 + 0x0F32, setter 0x0116B7F8)
 *   - `bo35mmCropAutoSetFlg` @ 0x01CC050B (0x01CBFB70 + 0x099B, setter 0x011648AC)
 *   - `bCropmode` BKUP ID    = 0x0508 (read-only; native 35mm crop toggle)
 *
 * Freestanding ARMv7 Cortex-A7 safe:
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31 / VFP
 *   - ZERO libc / *UND*, ZERO 64-bit EABI division, ZERO flash/BKUP writes
 */

#ifndef PRO_SURROUND_CROP_H
#define PRO_SURROUND_CROP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stock GFX100S v2.13 native full-frame still sensor dimensions (4:3, 102 MP) */
#define PRO_SENSOR_FULL_W              11648u
#define PRO_SENSOR_FULL_H              8736u

/* Verified GFX100S v2.13 runtime aspect/crop RAM addresses */
#define PRO_STOCK_EASPECT_ADDR         0x01C97F28u /* u8: 0..7 per 0x0102E12C */
#define PRO_STOCK_ERAF_ASPECT_ADDR     0x01CC0AA2u /* u8: 0x01CBFB70 + 0x0F32 */
#define PRO_STOCK_35MM_AUTO_FLG_ADDR   0x01CC050Bu /* u8: 0x01CBFB70 + 0x099B */

/* Aspect ratio frame-line masks */
typedef enum {
    PRO_ASPECT_NATIVE_4_3 = 0u, /* Full 4:3 (1.00) */
    PRO_ASPECT_65_24      = 1u, /* 65:24 panoramic wide */
    PRO_ASPECT_17_6       = 2u, /* 17:6 wide panorama */
    PRO_ASPECT_16_9       = 3u, /* 16:9 widescreen */
    PRO_ASPECT_1_1        = 4u, /* 1:1 square */
    PRO_ASPECT_4_5        = 5u, /* 4:5 portrait */
    PRO_ASPECT_5_4        = 6u, /* 5:4 landscape */
    PRO_ASPECT_3_2        = 7u, /* 3:2 classic */
    PRO_ASPECT_COUNT      = 8u
} ProAspectMask;

/* Still digital crop factors (centered ROI) */
typedef enum {
    PRO_CROP_1_00X = 0u, /* Full 44x33 mm sensor (11648x8736) */
    PRO_CROP_1_25X = 1u, /* 35mm format crop (9318x6988, ~65 MP) */
    PRO_CROP_1_50X = 2u, /* APS-C crop       (7764x5824, ~45 MP) */
    PRO_CROP_2_00X = 3u, /* 2.0x tele crop   (5824x4368, ~25 MP) */
    PRO_CROP_COUNT = 4u
} ProCropZoom;

/* Surround View overlay visual styles */
typedef enum {
    PRO_SURROUND_OFF             = 0u,
    PRO_SURROUND_MASK_50         = 1u, /* Semi-transparent ~50% black outer matte */
    PRO_SURROUND_MASK_80         = 2u, /* Dark ~80% black outer matte */
    PRO_SURROUND_BRIGHTLINE      = 3u, /* Crisp 2px brightline frame + corner L-ticks only */
    PRO_SURROUND_BRIGHTLINE_MASK = 4u, /* ~40% translucent matte + brightline frame */
    PRO_SURROUND_STYLE_COUNT     = 5u
} ProSurroundStyle;

/* Computed overlay & sensor crop geometry */
typedef struct {
    int16_t  fb_x0;      /* Inner active frame left   (inclusive, even) */
    int16_t  fb_y0;      /* Inner active frame top    (inclusive, even) */
    int16_t  fb_x1;      /* Inner active frame right  (exclusive, even) */
    int16_t  fb_y1;      /* Inner active frame bottom (exclusive, even) */
    uint16_t sensor_x;   /* Sensor crop X offset in native 11648x8736 */
    uint16_t sensor_y;   /* Sensor crop Y offset in native 11648x8736 */
    uint16_t sensor_w;   /* Sensor crop width  (even) */
    uint16_t sensor_h;   /* Sensor crop height (even) */
    uint8_t  stock_easpect; /* 0..6 matching 0x01C97F28, or 0xFF if custom ratio */
    uint8_t  is_cropped;    /* 1 if inner box < full frame */
    uint8_t  reserved[2];
} ProSurroundCropRect;

/* Dirty rectangle for scoped DCCMVAC cache clean */
typedef struct {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
} ProSurroundDirtyRect;

/* Map ProAspectMask to verified stock eAspect enum (0x01C97F28), or 0xFF if custom */
uint8_t pro_surround_aspect_to_stock_easpect(uint32_t aspect);

/* Compute exact even-aligned OSD inner frame and native sensor crop ROI (zero float/div64) */
uint32_t pro_surround_calc_rect(
    int32_t fb_w,
    int32_t fb_h,
    uint32_t aspect,
    uint32_t crop,
    ProSurroundCropRect *out
);

/* Render Surround View matte/brightline into XP4 ABGR8888 (byte0=A, byte1=B, byte2=G, byte3=R).
 * Touches ONLY outer matte strips and/or 2px brightline/corner ticks (never interior pixels).
 * Writes up to 4 dirty rectangles for scoped DCCMVAC clean. Returns dirty-rect count (0..4). */
uint32_t pro_surround_render_abgr(
    uint32_t *fb,
    int32_t stride_px,
    int32_t fb_w,
    int32_t fb_h,
    uint32_t aspect,
    uint32_t crop,
    uint32_t style,
    uint32_t bright_abgr,
    ProSurroundDirtyRect out_rects[4]
);

/* Clear outer matte/brightline regions back to transparent 0x00000000 (prevents ghosting).
 * Returns dirty-rect count (0..4). */
uint32_t pro_surround_clear_abgr(
    uint32_t *fb,
    int32_t stride_px,
    int32_t fb_w,
    int32_t fb_h,
    uint32_t aspect,
    uint32_t crop,
    uint32_t style,
    ProSurroundDirtyRect out_rects[4]
);

#ifdef __cplusplus
}
#endif

#endif /* PRO_SURROUND_CROP_H */

/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro v0.1 — Surround View Overlay & Still Digital Crop Geometry Helper
 *
 * Pure integer, freestanding ARMv7 Cortex-A7 safe (ZERO NEON, ZERO D16..D31,
 * ZERO libc, ZERO 64-bit EABI division, ZERO flash/BKUP writes).
 */

#include "pro_surround_crop.h"


/* Aspect ratio (num, den) table indexed by ProAspectMask */
static const uint8_t k_aspect_num[PRO_ASPECT_COUNT] = { 4u, 65u, 17u, 16u, 1u, 4u, 5u, 3u, 3u, 7u, 239u };
static const uint8_t k_aspect_den[PRO_ASPECT_COUNT] = { 3u, 24u,  6u,  9u, 1u, 5u, 4u, 2u, 4u, 6u, 100u };

/* Verified stock eAspect codes @ 0x01C97F28 (0xFF = custom ratio, no direct stock enum) */
static const uint8_t k_stock_easpect[PRO_ASPECT_COUNT] = {
    0u,    /* 4:3  -> MODE_ASPECT_NORMAL */
    4u,    /* 65:24 -> MODE_ASPECT_65_24 */
    0xFFu, /* 17:6 -> custom frame-line */
    2u,    /* 16:9 -> MODE_ASPECT_WIDE */
    3u,    /* 1:1  -> MODE_ASPECT_1_1 */
    0xFFu, /* 4:5  -> custom portrait frame-line */
    5u,    /* 5:4  -> MODE_ASPECT_5_4 */
    1u,    /* 3:2  -> MODE_ASPECT_3_2 */
    0xFFu, /* 3:4  -> custom portrait frame-line */
    6u,    /* 7:6  -> MODE_ASPECT_7_6 */
    0xFFu  /* 2.39:1 -> custom scope frame-line */
};

/* Digital crop rational scale (inv_num / inv_den) indexed by ProCropZoom:
 *   1.00x = 1/1, 1.25x = 4/5, 1.50x = 2/3, 2.00x = 1/2 */
static const uint8_t k_crop_num[PRO_CROP_COUNT] = { 1u, 4u, 2u, 1u };
static const uint8_t k_crop_den[PRO_CROP_COUNT] = { 1u, 5u, 3u, 2u };

uint8_t pro_surround_aspect_to_stock_easpect(uint32_t aspect) {
    if (aspect >= (uint32_t)PRO_ASPECT_COUNT) return 0xFFu;
    return k_stock_easpect[aspect];
}

static void fit_aspect_box(
    uint32_t base_w,
    uint32_t base_h,
    uint32_t anum,
    uint32_t aden,
    uint32_t *out_w,
    uint32_t *out_h
) {
    /* Compare base_w / base_h vs anum / aden via exact 32-bit cross product
     * (max 11648 * 239 = 2,783,872 << UINT32_MAX). */
    uint32_t lhs = base_w * aden;
    uint32_t rhs = base_h * anum;
    uint32_t rw, rh;
    if (lhs >= rhs) {
        /* Height-limited (pillarboxed) */
        rh = base_h;
        rw = (base_h * anum) / aden;
    } else {
        /* Width-limited (letterboxed) */
        rw = base_w;
        rh = (base_w * aden) / anum;
    }
    rw &= ~1u;
    rh &= ~1u;
    if (rw < 2u) rw = 2u;
    if (rh < 2u) rh = 2u;
    if (rw > base_w) rw = base_w & ~1u;
    if (rh > base_h) rh = base_h & ~1u;
    *out_w = rw;
    *out_h = rh;
}

uint32_t pro_surround_calc_rect(
    int32_t fb_w,
    int32_t fb_h,
    uint32_t aspect,
    uint32_t crop,
    ProSurroundCropRect *out
) {
    if (!out || fb_w < 16 || fb_h < 16) return 0u;
    if (aspect >= (uint32_t)PRO_ASPECT_COUNT) aspect = (uint32_t)PRO_ASPECT_NATIVE_4_3;
    if (crop >= (uint32_t)PRO_CROP_COUNT) crop = (uint32_t)PRO_CROP_1_00X;

    const uint32_t cnum = (uint32_t)k_crop_num[crop];
    const uint32_t cden = (uint32_t)k_crop_den[crop];
    const uint32_t anum = (uint32_t)k_aspect_num[aspect];
    const uint32_t aden = (uint32_t)k_aspect_den[aspect];

    /* 1. Compute zoomed base box in FB pixels */
    uint32_t zfb_w = (((uint32_t)fb_w * cnum) / cden) & ~1u;
    uint32_t zfb_h = (((uint32_t)fb_h * cnum) / cden) & ~1u;
    uint32_t iw = 0u, ih = 0u;
    fit_aspect_box(zfb_w, zfb_h, anum, aden, &iw, &ih);

    uint32_t x0 = (((uint32_t)fb_w - iw) >> 1) & ~1u;
    uint32_t y0 = (((uint32_t)fb_h - ih) >> 1) & ~1u;
    out->fb_x0 = (int16_t)x0;
    out->fb_y0 = (int16_t)y0;
    out->fb_x1 = (int16_t)(x0 + iw);
    out->fb_y1 = (int16_t)(y0 + ih);

    /* 2. Compute matching native sensor ROI in 11648x8736 (exact even coords) */
    uint32_t zsw = ((PRO_SENSOR_FULL_W * cnum) / cden) & ~1u;
    uint32_t zsh = ((PRO_SENSOR_FULL_H * cnum) / cden) & ~1u;
    uint32_t sw = 0u, sh = 0u;
    fit_aspect_box(zsw, zsh, anum, aden, &sw, &sh);

    out->sensor_x = (uint16_t)(((PRO_SENSOR_FULL_W - sw) >> 1) & ~1u);
    out->sensor_y = (uint16_t)(((PRO_SENSOR_FULL_H - sh) >> 1) & ~1u);
    out->sensor_w = (uint16_t)sw;
    out->sensor_h = (uint16_t)sh;
    out->stock_easpect = k_stock_easpect[aspect];
    out->is_cropped = (iw < (uint32_t)fb_w || ih < (uint32_t)fb_h) ? 1u : 0u;
    out->reserved[0] = 0u;
    out->reserved[1] = 0u;
    return 1u;
}

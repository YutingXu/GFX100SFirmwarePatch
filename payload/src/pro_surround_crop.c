/*
 * GFX100S Pro v0.1 — Surround View Overlay & Still Digital Crop Geometry Helper
 *
 * Pure integer, freestanding ARMv7 Cortex-A7 safe (ZERO NEON, ZERO D16..D31,
 * ZERO libc, ZERO 64-bit EABI division, ZERO flash/BKUP writes).
 */

#include "pro_surround_crop.h"

/* Pack XP4 ABGR8888 straight-alpha pixel (byte0=A, byte1=B, byte2=G, byte3=R) */
static inline uint32_t pack_abgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)a | ((uint32_t)b << 8) | ((uint32_t)g << 16) | ((uint32_t)r << 24);
}

/* Aspect ratio (num, den) table indexed by ProAspectMask */
static const uint8_t k_aspect_num[PRO_ASPECT_COUNT] = { 4u, 65u, 17u, 16u, 1u, 4u, 5u, 3u };
static const uint8_t k_aspect_den[PRO_ASPECT_COUNT] = { 3u, 24u,  6u,  9u, 1u, 5u, 4u, 2u };

/* Verified stock eAspect codes @ 0x01C97F28 (0xFF = custom ratio, no direct stock enum) */
static const uint8_t k_stock_easpect[PRO_ASPECT_COUNT] = {
    0u,    /* 4:3  -> MODE_ASPECT_NORMAL */
    4u,    /* 65:24 -> MODE_ASPECT_65_24 */
    0xFFu, /* 17:6 -> custom frame-line */
    2u,    /* 16:9 -> MODE_ASPECT_WIDE */
    3u,    /* 1:1  -> MODE_ASPECT_1_1 */
    0xFFu, /* 4:5  -> custom portrait frame-line */
    5u,    /* 5:4  -> MODE_ASPECT_5_4 */
    1u     /* 3:2  -> MODE_ASPECT_3_2 */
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
     * (max 11648 * 65 = 757,120 << UINT32_MAX). */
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

static void fill_rect_abgr(
    uint32_t *fb,
    int32_t stride_px,
    int32_t fb_w,
    int32_t fb_h,
    int32_t x0,
    int32_t y0,
    int32_t w,
    int32_t h,
    uint32_t col
) {
    if (x0 < 0) { w += x0; x0 = 0; }
    if (y0 < 0) { h += y0; y0 = 0; }
    if (x0 + w > fb_w) w = fb_w - x0;
    if (y0 + h > fb_h) h = fb_h - y0;
    if (w <= 0 || h <= 0) return;

    uint32_t *row = fb + y0 * stride_px + x0;
    for (int32_t y = 0; y < h; ++y) {
        uint32_t *p = row;
        int32_t rem = w;
        while (rem >= 4) {
            p[0] = col; p[1] = col; p[2] = col; p[3] = col;
            p += 4;
            rem -= 4;
        }
        while (rem > 0) {
            *p++ = col;
            --rem;
        }
        row += stride_px;
    }
}

static uint32_t emit_dirty(
    ProSurroundDirtyRect out_rects[4],
    uint32_t count,
    int32_t x,
    int32_t y,
    int32_t w,
    int32_t h
) {
    if (!out_rects || count >= 4u || w <= 0 || h <= 0) return count;
    out_rects[count].x = (int16_t)x;
    out_rects[count].y = (int16_t)y;
    out_rects[count].w = (int16_t)w;
    out_rects[count].h = (int16_t)h;
    return count + 1u;
}

static void draw_brightline_frame(
    uint32_t *fb,
    int32_t stride_px,
    int32_t fb_w,
    int32_t fb_h,
    const ProSurroundCropRect *r,
    uint32_t col
) {
    const int32_t x0 = (int32_t)r->fb_x0;
    const int32_t y0 = (int32_t)r->fb_y0;
    const int32_t x1 = (int32_t)r->fb_x1;
    const int32_t y1 = (int32_t)r->fb_y1;
    const int32_t rw = x1 - x0;
    const int32_t rh = y1 - y0;
    const int32_t t = 2; /* Crisp 2px brightline */
    int32_t tick = (rw < rh ? rw : rh) / 14;
    if (tick < 12) tick = 12;
    if (tick > 28) tick = 28;

    /* 2px perimeter frame strictly on outer boundary (x0-t..x1+t, y0-t..y1+t) */
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x0 - t, y0 - t, rw + 2 * t, t, col);
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x0 - t, y1,     rw + 2 * t, t, col);
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x0 - t, y0,     t,          rh, col);
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x1,     y0,     t,          rh, col);

    /* Subtle thicker corner L-brackets (4px) for rangefinder-style framing */
    const int32_t bt = 4;
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x0 - bt, y0 - bt, tick, bt, col);
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x0 - bt, y0 - bt, bt, tick, col);

    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x1 + bt - tick, y0 - bt, tick, bt, col);
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x1,             y0 - bt, bt, tick, col);

    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x0 - bt, y1,             tick, bt, col);
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x0 - bt, y1 + bt - tick, bt, tick, col);

    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x1 + bt - tick, y1,             tick, bt, col);
    fill_rect_abgr(fb, stride_px, fb_w, fb_h, x1,             y1 + bt - tick, bt, tick, col);
}

static uint32_t apply_overlay_internal(
    uint32_t *fb,
    int32_t stride_px,
    int32_t fb_w,
    int32_t fb_h,
    uint32_t aspect,
    uint32_t crop,
    uint32_t style,
    uint32_t matte_col,
    uint32_t line_col,
    ProSurroundDirtyRect out_rects[4]
) {
    if (!fb || stride_px < fb_w || fb_w < 16 || fb_h < 16) return 0u;
    if (style == (uint32_t)PRO_SURROUND_OFF || style >= (uint32_t)PRO_SURROUND_STYLE_COUNT) {
        return 0u;
    }

    ProSurroundCropRect r;
    if (!pro_surround_calc_rect(fb_w, fb_h, aspect, crop, &r) || r.is_cropped == 0u) {
        return 0u;
    }

    const int32_t x0 = (int32_t)r.fb_x0;
    const int32_t y0 = (int32_t)r.fb_y0;
    const int32_t x1 = (int32_t)r.fb_x1;
    const int32_t y1 = (int32_t)r.fb_y1;
    const uint32_t has_matte = (style == (uint32_t)PRO_SURROUND_MASK_50 ||
                                style == (uint32_t)PRO_SURROUND_MASK_80 ||
                                style == (uint32_t)PRO_SURROUND_BRIGHTLINE_MASK) ? 1u : 0u;
    const uint32_t has_line  = (style == (uint32_t)PRO_SURROUND_BRIGHTLINE ||
                                style == (uint32_t)PRO_SURROUND_BRIGHTLINE_MASK) ? 1u : 0u;

    uint32_t dcnt = 0u;
    const int32_t bt = has_line ? 4 : 0;
    const int32_t top_h   = (y0 > 0) ? y0 : bt;
    const int32_t bot_y   = (y1 < fb_h) ? y1 : (fb_h - bt);
    const int32_t bot_h   = fb_h - bot_y;
    const int32_t left_w  = (x0 > 0) ? x0 : bt;
    const int32_t right_x = (x1 < fb_w) ? x1 : (fb_w - bt);
    const int32_t right_w = fb_w - right_x;

    if (has_matte) {
        /* 4 non-overlapping outer strips (zero interior writes!) */
        if (y0 > 0)    fill_rect_abgr(fb, stride_px, fb_w, fb_h, 0,  0,  fb_w,      y0,        matte_col);
        if (y1 < fb_h) fill_rect_abgr(fb, stride_px, fb_w, fb_h, 0,  y1, fb_w,      fb_h - y1, matte_col);
        if (x0 > 0)    fill_rect_abgr(fb, stride_px, fb_w, fb_h, 0,  y0, x0,        y1 - y0,   matte_col);
        if (x1 < fb_w) fill_rect_abgr(fb, stride_px, fb_w, fb_h, x1, y0, fb_w - x1, y1 - y0,   matte_col);
    }

    if (has_line) {
        draw_brightline_frame(fb, stride_px, fb_w, fb_h, &r, line_col);
    }

    /* Emit up to 4 dirty rects covering every written pixel */
    if (has_matte) {
        if (top_h > 0)   dcnt = emit_dirty(out_rects, dcnt, 0,       0,     fb_w,    top_h);
        if (bot_h > 0)   dcnt = emit_dirty(out_rects, dcnt, 0,       bot_y, fb_w,    bot_h);
        if (left_w > 0)  dcnt = emit_dirty(out_rects, dcnt, 0,       y0,    left_w,  y1 - y0);
        if (right_w > 0) dcnt = emit_dirty(out_rects, dcnt, right_x, y0,    right_w, y1 - y0);
    } else if (has_line) {
        const int32_t lx = (x0 >= bt) ? (x0 - bt) : 0;
        const int32_t ly = (y0 >= bt) ? (y0 - bt) : 0;
        const int32_t rx = (x1 + bt <= fb_w) ? (x1 + bt) : fb_w;
        const int32_t by = (y1 + bt <= fb_h) ? (y1 + bt) : fb_h;
        dcnt = emit_dirty(out_rects, dcnt, lx, ly, rx - lx, y0 - ly > 0 ? (y0 - ly) : bt);
        dcnt = emit_dirty(out_rects, dcnt, lx, (y1 < fb_h) ? y1 : (fb_h - bt), rx - lx, by - y1 > 0 ? (by - y1) : bt);
        dcnt = emit_dirty(out_rects, dcnt, lx, y0, (x0 - lx > 0) ? (x0 - lx) : bt, y1 - y0);
        dcnt = emit_dirty(out_rects, dcnt, (x1 < fb_w) ? x1 : (fb_w - bt), y0, (rx - x1 > 0) ? (rx - x1) : bt, y1 - y0);
    }

    return dcnt;
}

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
) {
    uint8_t matte_a = 0u;
    if (style == (uint32_t)PRO_SURROUND_MASK_50) matte_a = 0x80u;      /* ~50% */
    else if (style == (uint32_t)PRO_SURROUND_MASK_80) matte_a = 0xCCu; /* ~80% */
    else if (style == (uint32_t)PRO_SURROUND_BRIGHTLINE_MASK) matte_a = 0x66u; /* ~40% */

    const uint32_t matte_col = pack_abgr(0u, 0u, 0u, matte_a);
    const uint32_t line_col  = (bright_abgr != 0u) ? bright_abgr : pack_abgr(255u, 255u, 255u, 0xE6u);
    return apply_overlay_internal(
        fb, stride_px, fb_w, fb_h, aspect, crop, style, matte_col, line_col, out_rects
    );
}

uint32_t pro_surround_clear_abgr(
    uint32_t *fb,
    int32_t stride_px,
    int32_t fb_w,
    int32_t fb_h,
    uint32_t aspect,
    uint32_t crop,
    uint32_t style,
    ProSurroundDirtyRect out_rects[4]
) {
    return apply_overlay_internal(
        fb, stride_px, fb_w, fb_h, aspect, crop, style, 0u, 0u, out_rects
    );
}

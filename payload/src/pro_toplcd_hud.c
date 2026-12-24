/*
 * GFX100S (Firmware 2.13) Top Sub-LCD (`TSK_DOTLCD`, 304x230 1-bit) Pro HUD Engine
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-Os -marm -mfpu=vfpv3-d16 -Wall -Wextra -Werror`):
 *   - 100% pure integer math: ZERO VFP/NEON, ZERO D16..D31 / Q8..Q15
 *   - ZERO external libc symbols (*UND*), ZERO __aeabi_ldivmod
 *   - ZERO BKUP / NAND / NOR flash writes
 *   - Safe for both Black-BG (`flag_af=1`) and White-BG (`flag_af=0`) via stock SPI polarity
 *   - Compact <= 12 KiB `-Os` footprint across ALL 6 Pro views + 12-mode Bracketing Slate!
 */

#include "pro_toplcd_hud.h"
#include "pro_ab_slots.h"
#ifndef PRO_SHARED_STATE
#if defined(__arm__)
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#else
#define PRO_SHARED_STATE
#endif
#endif
#if defined(__arm__)
#include "pro_hw_diag_log.h"
#include "pro_native_menus.h"
#include "pro_timecode_sync.h"
extern uint32_t gfx_pro_tc_display_word(void) __attribute__((weak));
__attribute__((weak)) int gfx_pro_soft_sleep_should_draw_toplcd_badge(void) { return 0; }
__attribute__((weak)) void gfx_pro_soft_sleep_stamp_toplcd_badge(uint8_t *fb_rot180) { (void)fb_rot180; }
#endif

#if defined(__arm__) && defined(__clang__)
#define PRO_TLCD_NO_NEON  __attribute__((target("no-neon,no-d32")))
#define PRO_TLCD_NOINLINE __attribute__((noinline, target("no-neon,no-d32")))
#else
#define PRO_TLCD_NO_NEON
#define PRO_TLCD_NOINLINE __attribute__((noinline))
#endif

/* Pack (w <= 511, h <= 255) into one uint32_t register (0 stack spills in AAPCS32!) */
#define WH16(w, h) ((uint32_t)((((uint32_t)(h)) << 9u) | ((uint32_t)(w) & 0x1FFu)))
#define WH16_W(v)  ((int32_t)((v) & 0x1FFu))
#define WH16_H(v)  ((int32_t)((v) >> 9u))

/* =========================================================================
 * Default & Global Runtime State (SDRAM .rodata/.bss — ZERO BKUP writes!)
 * ========================================================================= */
static const GfxProTopLcdConfig k_default_cfg = {
    1u, 1u, PRO_TOPLCD_ZB_DOF_FOCUS, 1u, 1u, 1u, 1u, 0u, 0u, 0u, {0u, 0u},
    "OWNER: GFX100S PRO USER",
    "TEL: +1-555-0199",
    "MAIL: STUDIO@GFX100S.PRO",
    {0u}
};

static const GfxProTopLcdTelemetry k_default_telem = {
    78u,                           /* batt_pct */
    PRO_TOPLCD_PWR_BATTERY,        /* power_state */
    32,                            /* pwb_temp_c */
    27,                            /* batt_temp_c */
    0,                             /* roll_deg10 */
    0,                             /* pitch_deg10 */
    0,                             /* yaw_rel_deg10 */
    250u,                          /* focus_dist_cm (2.5m) */
    140u,                          /* dof_near_cm (1.4m) */
    680u,                          /* dof_far_cm (6.8m) */
    1u,                            /* focus_is_mf */
    1u,                            /* snap_focus_on */
    1800u,                         /* shutter_angle_deg10 (180.0 deg) */
    58u,                           /* audio_l_pct */
    52u,                           /* audio_r_pct */
    76u,                           /* audio_peak_l_pct */
    70u,                           /* audio_peak_r_pct */
    1u,                            /* audio_safety_track (-12 dB) */
    0xFFu, 0u, 0u, 0u, 0u,         /* No recorder timecode until first valid snapshot */
    2u,                            /* hist_shad_clip_x10 (0.2%) */
    14u,                           /* hist_high_clip_x10 (1.4%) */
    3,                             /* exp_ev_x10 (+0.3 EV) */
    160u,                          /* exp_iso */
    28u,                           /* exp_fnum_x10 (F2.8) */
    250u,                          /* exp_ss_den (1/250) */
    PRO_TOPLCD_SEQ_NONE,           /* seq_kind */
    0u,                            /* seq_show_timer */
    18u,                           /* seq_cur_frame */
    60u,                           /* seq_total_frames */
    134u,                          /* seq_elapsed_sec (02:14) */
    240u,                          /* seq_total_sec (04:00) */
    482u,                          /* sd1_rem_shots */
    1240u,                         /* sd2_rem_shots */
    "REALA",                       /* recipe_tag */
    "H265 720M OG",                /* codec_tag */
    "-1.0 EV"                      /* seq_step_tag */
};

PRO_SHARED_STATE static GfxProTopLcdConfig g_toplcd_cfg;
PRO_SHARED_STATE static GfxProTopLcdTelemetry g_toplcd_telem;
PRO_SHARED_STATE static uint32_t g_toplcd_inited; /* 0=uninit, 1=initing, 2=ready */
#if defined(__arm__)
/* 32-bit atomic latches shared between initcont (poweroff_hook) and TSK_DOTLCD (flush_hook) */
PRO_SHARED_STATE static uint32_t g_poweroff_latched;
PRO_SHARED_STATE static uint32_t g_poweroff_drawn;
PRO_SHARED_STATE static uint8_t  g_dotlcd_marked;
#else
/* Optional host ROM image pointer for stock 0x015E0454 dotlcd typography (zero ROM bytes embedded!) */
static const uint8_t *g_rom_base = NULL;
static uint32_t g_rom_bytes = 0u;
#endif

typedef struct TopLcdSurface {
    uint8_t *buf;
    uint16_t width;
    uint16_t height;
    uint16_t stride;
    uint8_t  rotated_180;
    uint8_t  pad;
} TopLcdSurface;

static TopLcdSurface g_s;

PRO_TLCD_NOINLINE static void tlcd_memcpy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n-- > 0u) { *d++ = *s++; }
}

PRO_TLCD_NOINLINE static int tlcd_ensure_init(void)
{
    uint32_t st = __atomic_load_n(&g_toplcd_inited, __ATOMIC_ACQUIRE);
    if (st == 2u) {
        return 1;
    }
    if (st == 0u &&
        __atomic_compare_exchange_n(&g_toplcd_inited, &st, 1u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        tlcd_memcpy(&g_toplcd_cfg, &k_default_cfg, sizeof(g_toplcd_cfg));
#if defined(__arm__)
        /* Host fixtures include example exposure, audio and contact details.
         * The live overlay starts off and uses only measured fields. */
        g_toplcd_cfg.enabled = 0u;
        g_toplcd_cfg.enable_poweroff_screen = 0u;
        g_toplcd_telem.tc_hh = 0xffu;
        g_toplcd_telem.batt_pct = 0xffu;
        g_toplcd_telem.pwb_temp_c = -999;
        g_toplcd_telem.batt_temp_c = -999;
#else
        tlcd_memcpy(&g_toplcd_telem, &k_default_telem, sizeof(g_toplcd_telem));
#endif
        __atomic_store_n(&g_toplcd_inited, 2u, __ATOMIC_RELEASE);
        return 1;
    }
    for (uint32_t tries = 0u; tries < 1024u; ++tries) {
        if (__atomic_load_n(&g_toplcd_inited, __ATOMIC_ACQUIRE) == 2u) {
            return 1;
        }
#if defined(__arm__)
        __asm__ volatile("yield" ::: "memory");
#endif
    }
    return 0;
}

/* =========================================================================
 * Compact Drawing Primitives (ALL <= 4 arguments -> ZERO stack spills!)
 * ========================================================================= */
/* Unified pixel op: op=0 clear, op=1 set, op=2 read */
PRO_TLCD_NOINLINE static uint8_t tlcd_px(int32_t x, int32_t y, uint8_t op)
{
    uint32_t rx, ry, idx;
    uint8_t mask;
    if (x < 0 || y < 0 || (uint32_t)x >= g_s.width || (uint32_t)y >= g_s.height) { return 0u; }
    rx = g_s.rotated_180 ? ((uint32_t)(g_s.width - 1u) - (uint32_t)x) : (uint32_t)x;
    ry = g_s.rotated_180 ? ((uint32_t)(g_s.height - 1u) - (uint32_t)y) : (uint32_t)y;
    idx = ry * (uint32_t)g_s.stride + (rx >> 3u);
    mask = (uint8_t)(1u << (7u - (rx & 7u)));
    if (op == 2u) { return (uint8_t)((g_s.buf[idx] & mask) != 0u); }
    if (op != 0u) { g_s.buf[idx] |= mask; } else { g_s.buf[idx] &= (uint8_t)(~mask); }
    return op;
}

PRO_TLCD_NOINLINE static void tlcd_fill_op(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t on)
{
    int32_t x0 = (x < 0) ? 0 : x, y0 = (y < 0) ? 0 : y;
    int32_t x1 = x + w, y1 = y + h, py;
    uint32_t sw = (uint32_t)g_s.width, sh = (uint32_t)g_s.height, st = (uint32_t)g_s.stride;
    uint32_t rx0, rx1, rx;
    if (w <= 0 || h <= 0 || g_s.buf == NULL) { return; }
    if (x1 > (int32_t)sw) { x1 = (int32_t)sw; }
    if (y1 > (int32_t)sh) { y1 = (int32_t)sh; }
    if (x0 >= x1 || y0 >= y1) { return; }
    /* Fast full-surface word clear/fill (~100x faster on Cortex-A7, vital for power-off!) */
    if (x0 == 0 && y0 == 0 && (uint32_t)x1 == sw && (uint32_t)y1 == sh &&
        (st << 3u) == sw && !((uintptr_t)g_s.buf & 3u)) {
        uint32_t *wp = (uint32_t *)(void *)g_s.buf, fv = on ? ~0u : 0u, n = (st * sh) >> 2u;
        while (n-- > 0u) { *wp++ = fv; }
        return;
    }
    rx0 = g_s.rotated_180 ? (sw - (uint32_t)x1) : (uint32_t)x0;
    rx1 = g_s.rotated_180 ? (sw - (uint32_t)x0) : (uint32_t)x1;
    for (py = y0; py < y1; ++py) {
        uint8_t *row = g_s.buf + (g_s.rotated_180 ? (sh - 1u - (uint32_t)py) : (uint32_t)py) * st;
        for (rx = rx0; rx < rx1; ++rx) {
            uint8_t m = (uint8_t)(0x80u >> (rx & 7u));
            if (on) { row[rx >> 3u] |= m; } else { row[rx >> 3u] &= (uint8_t)(~m); }
        }
    }
}

PRO_TLCD_NOINLINE static void tlcd_fill(int32_t x, int32_t y, int32_t w, int32_t h) { tlcd_fill_op(x, y, w, h, 1u); }
PRO_TLCD_NOINLINE static void tlcd_clr(int32_t x, int32_t y, int32_t w, int32_t h)  { tlcd_fill_op(x, y, w, h, 0u); }
PRO_TLCD_NOINLINE static void tlcd_hl(int32_t x, int32_t y, int32_t w)              { tlcd_fill(x, y, w, 1); }

PRO_TLCD_NOINLINE static void tlcd_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0) { return; }
    tlcd_hl(x, y, w);
    tlcd_hl(x, y + h - 1, w);
    tlcd_fill(x, y, 1, h);
    tlcd_fill(x + w - 1, y, 1, h);
}

PRO_TLCD_NOINLINE static void tlcd_pill_fill(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w < 4 || h < 4) { tlcd_fill(x, y, w, h); return; }
    tlcd_hl(x + 1, y, w - 2);
    tlcd_fill(x, y + 1, w, h - 2);
    tlcd_hl(x + 1, y + h - 1, w - 2);
}

PRO_TLCD_NOINLINE static void tlcd_line_clipped(
    int32_t x0, int32_t y0, int32_t x1, int32_t y1,
    int32_t cx0, int32_t cy0, int32_t cx1, int32_t cy1)
{
    int32_t dx = x1 - x0, dy = y1 - y0;
    int32_t sx = (dx >= 0) ? 1 : -1, sy = (dy >= 0) ? 1 : -1;
    int32_t err, e2;
    if (dx < 0) { dx = -dx; }
    if (dy < 0) { dy = -dy; }
    err = dx - dy;
    for (;;) {
        if (x0 >= cx0 && x0 < cx1 && y0 >= cy0 && y0 < cy1) {
            (void)tlcd_px(x0, y0, 1u);
            if ((y0 + 1) < cy1) { (void)tlcd_px(x0, y0 + 1, 1u); }
        }
        if (x0 == x1 && y0 == y1) { break; }
        e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx)  { err += dx; y0 += sy; }
    }
}

/* =========================================================================
 * Compact 5x7 Column-Packed Bitmap Font (Pure Const ROM — 255 Bytes Total!)
 *   0..9 = digits, 10..35 = A..Z, 36..49 = "-+.:%/^*!@#()_", 50 = space
 * ========================================================================= */
static const char k_punct_chars[] = "-+.:%/^*!@#()_";
static const uint8_t k_font_5x7[51][5] = {
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E},
    {0x7E,0x09,0x09,0x09,0x7E}, {0x7F,0x49,0x49,0x49,0x36},
    {0x3E,0x41,0x41,0x41,0x22}, {0x7F,0x41,0x41,0x22,0x1C},
    {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F},
    {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01},
    {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x02,0x04,0x08,0x7F},
    {0x3E,0x41,0x41,0x41,0x3E}, {0x7F,0x09,0x09,0x09,0x06},
    {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01},
    {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F},
    {0x7F,0x20,0x18,0x20,0x7F}, {0x63,0x14,0x08,0x14,0x63},
    {0x03,0x04,0x78,0x04,0x03}, {0x61,0x51,0x49,0x45,0x43},
    {0x08,0x08,0x08,0x08,0x08}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x00,0x60,0x60,0x00}, {0x00,0x00,0x36,0x36,0x00},
    {0x63,0x13,0x08,0x64,0x63}, {0x40,0x30,0x08,0x06,0x01},
    {0x00,0x06,0x09,0x09,0x06}, {0x18,0x24,0x18,0x24,0x18},
    {0x08,0x4C,0x2A,0x19,0x08}, {0x3E,0x41,0x5D,0x55,0x1E},
    {0x14,0x7F,0x14,0x7F,0x14}, {0x00,0x1C,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1C,0x00}, {0x40,0x40,0x40,0x40,0x40},
    {0x00,0x00,0x00,0x00,0x00}
};

#define ST_1X   0x01u
#define ST_2X   0x02u
#define ST_3X   0x03u
#define ST_INV  0x08u
#define ST_BOLD 0x10u

/* =========================================================================
 * Runtime Stock Stock `dotlcd` ROM Font Renderer (`0x015E0454`, 0 ROM bytes!)
 *   Maps 0..9 and punctuation (-, ^/deg, %, ., +, /, :) to identical offsets in
 *   Bank SM (5103, 16px ink) & Bank LG (5150, 32px ink).
 *   flags: bit 5 (0x20) = draw pixels (else measure-only, returns width or 0).
 * ========================================================================= */
#define ST_ROM_DRAW 0x20u
static const char k_rom_chars[] = "0123456789-^%.+/:";
static const uint8_t k_rom_offs[17] = {
    0u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 13u, 14u, 31u, 32u, 33u, 36u, 45u
};

PRO_TLCD_NOINLINE static uint32_t rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

PRO_TLCD_NOINLINE static int32_t tlcd_rom_str(int32_t x, int32_t y, const char *str, uint32_t style)
{
    uint32_t sc = style & 7u, bank, max_b;
    int32_t cx = x, y_crop = (sc == 3u) ? 4 : 6, track = (sc == 3u) ? 3 : 2;
    uint8_t on = (style & ST_INV) ? 0u : 1u, draw = (style & ST_ROM_DRAW) ? 1u : 0u;
    uintptr_t base_addr;

    if (str == NULL || *str == '\0' || (sc != 2u && sc != 3u)) { return 0; }
#if defined(__arm__)
    base_addr = 0u;
    max_b = 0x01800000u;
#else
    if (g_rom_base == NULL) { return 0; }
    base_addr = (uintptr_t)g_rom_base;
    max_b = g_rom_bytes;
#endif
    bank = (sc == 3u) ? PRO_TOPLCD_ROM_BANK_LG_BASE : PRO_TOPLCD_ROM_BANK_SM_BASE;

    while (*str != '\0') {
        if (*str == ' ') {
            cx += (sc == 3u) ? 8 : 5;
        } else {
            uint32_t i, ent, w, h, ptr, st, gy, gx;
            int32_t x0, x1;
            const uint8_t *bmp;
            for (i = 0u; i < 17u && k_rom_chars[i] != *str; ++i) {}
            if (i >= 17u) { return 0; }
            ent = PRO_TOPLCD_ROM_FONT_TBL_ADDR + (bank + (uint32_t)k_rom_offs[i]) * 12u;
            if (ent > max_b || (max_b - ent) < 12u) { return 0; }
            w   = rd_u32_le((const uint8_t *)(base_addr + ent));
            h   = rd_u32_le((const uint8_t *)(base_addr + ent + 4u));
            ptr = rd_u32_le((const uint8_t *)(base_addr + ent + 8u));
            st = (w + 7u) >> 3u;
            if (w == 0u || w > 32u || h <= (uint32_t)y_crop || h > 44u ||
                ptr < 0x015E0000u || ptr > max_b || (st * h) > (max_b - ptr)) { return 0; }
            bmp = (const uint8_t *)(base_addr + ptr);
            x0 = (int32_t)w; x1 = -1;
            for (gy = (uint32_t)y_crop; gy < h; ++gy) {
                for (gx = 0u; gx < w; ++gx) {
                    if ((bmp[gy * st + (gx >> 3u)] >> (7u - (gx & 7u))) & 1u) {
                        if ((int32_t)gx < x0) { x0 = (int32_t)gx; }
                        if ((int32_t)gx > x1) { x1 = (int32_t)gx; }
                    }
                }
            }
            if (x1 < x0) { return 0; }
            if (draw) {
                for (gy = (uint32_t)y_crop; gy < h; ++gy) {
                    for (gx = (uint32_t)x0; gx <= (uint32_t)x1; ++gx) {
                        if ((bmp[gy * st + (gx >> 3u)] >> (7u - (gx & 7u))) & 1u) {
                            (void)tlcd_px(cx + (int32_t)gx - x0, y + (int32_t)gy - y_crop, on);
                        }
                    }
                }
            }
            cx += (x1 - x0 + 1) + track;
        }
        ++str;
    }
    return draw ? cx : ((cx - x > track) ? (cx - x - track) : (cx - x));
}

PRO_TLCD_NOINLINE static const uint8_t *tlcd_glyph_for(char ch)
{
    uint32_t i;
    if (ch >= 'a' && ch <= 'z') { ch = (char)(ch - 'a' + 'A'); }
    if (ch >= '0' && ch <= '9') { return k_font_5x7[(unsigned)(ch - '0')]; }
    if (ch >= 'A' && ch <= 'Z') { return k_font_5x7[10u + (unsigned)(ch - 'A')]; }
    for (i = 0u; i < 14u; ++i) {
        if (k_punct_chars[i] == ch) { return k_font_5x7[36u + i]; }
    }
    return k_font_5x7[50];
}

PRO_TLCD_NOINLINE static int32_t tlcd_str(int32_t x, int32_t y, const char *str, uint32_t style)
{
    int32_t sc = (int32_t)(style & 7u);
    uint8_t on = (style & ST_INV) ? 0u : 1u;
    uint8_t bold = (style & ST_BOLD) ? 1u : 0u;
    if (sc == 0) { sc = 1; }
    if (str == NULL) { return x; }
    if ((sc == 2 || sc == 3) && tlcd_rom_str(0, 0, str, style) > 0) {
        return tlcd_rom_str(x, y, str, style | ST_ROM_DRAW);
    }
    while (*str != '\0') {
        const uint8_t *cols = tlcd_glyph_for(*str++);
        int32_t rx, ry, sy, sx;
        for (rx = 0; rx < 5; ++rx) {
            uint8_t bits = cols[rx];
            for (ry = 0; ry < 7; ++ry) {
                if ((bits >> ry) & 1u) {
                    for (sy = 0; sy < sc; ++sy) {
                        for (sx = 0; sx < sc; ++sx) {
                            (void)tlcd_px(x + rx * sc + sx, y + ry * sc + sy, on);
                            if (bold) { (void)tlcd_px(x + rx * sc + sx + 1, y + ry * sc + sy, on); }
                        }
                    }
                }
            }
        }
        x += 6 * sc;
    }
    return x;
}

PRO_TLCD_NOINLINE static void tlcd_s1(int32_t x, int32_t y, const char *str) { (void)tlcd_str(x, y, str, ST_1X); }
PRO_TLCD_NOINLINE static void tlcd_s2(int32_t x, int32_t y, const char *str) { (void)tlcd_str(x, y, str, ST_2X); }

typedef struct TlcdLbl {
    uint16_t x;
    uint8_t  y;
    uint8_t  st;
    const char *s;
} TlcdLbl;

PRO_TLCD_NOINLINE static void tlcd_draw_lbls(const TlcdLbl *tbl, uint32_t n)
{
    while (n-- > 0u) {
        (void)tlcd_str((int32_t)tbl->x, (int32_t)tbl->y, tbl->s, (uint32_t)tbl->st);
        ++tbl;
    }
}

/* Draw a batch of crisp 1px rectangles (w bit 15 set => solid filled rect) */
PRO_TLCD_NOINLINE static void tlcd_draw_boxes(const uint16_t (*b)[4], uint32_t n)
{
    while (n-- > 0u) {
        uint16_t w = (*b)[2];
        if (w & 0x8000u) { tlcd_fill((*b)[0], (*b)[1], w & 0x7FFFu, (*b)[3]); }
        else             { tlcd_rect((*b)[0], (*b)[1], w, (*b)[3]); }
        ++b;
    }
}

PRO_TLCD_NOINLINE static uint32_t tlcd_strlen(const char *str)
{
    uint32_t n = 0u;
    if (str != NULL) { while (str[n] != '\0') { ++n; } }
    return n;
}

PRO_TLCD_NOINLINE static void tlcd_str_c(int32_t x, int32_t y, uint32_t w_st, const char *str)
{
    int32_t w = WH16_W(w_st);
    uint32_t st = w_st >> 9u;
    int32_t sc = (int32_t)(st & 7u), len = (int32_t)tlcd_strlen(str), tw;
    if (sc == 0) { sc = 1; }
    tw = tlcd_rom_str(0, 0, str, st);
    if (tw > 0) {
        (void)tlcd_rom_str(x + (w - tw) / 2, y, str, st | ST_ROM_DRAW);
        return;
    }
    tw = (len > 0) ? (len * 6 * sc - sc) : 0;
    (void)tlcd_str(x + (w - tw) / 2, y, str, st);
}

PRO_TLCD_NOINLINE static void tlcd_pill(int32_t x, int32_t y, uint32_t wh16, const char *str)
{
    int32_t w = WH16_W(wh16), h = WH16_H(wh16);
    tlcd_pill_fill(x, y, w, h);
    tlcd_str_c(x, y + (h - 7) / 2, WH16(w, ST_1X | ST_INV), str);
}

/* =========================================================================
 * Shared Pure-Integer Formatters & Micro-Widgets
 * ========================================================================= */
PRO_TLCD_NOINLINE static uint32_t tlcd_fmt_u32(char *out, uint32_t val)
{
    char tmp[12];
    uint32_t n = 0u, i;
    do {
        uint32_t q = val / 10u;
        tmp[n++] = (char)('0' + (val - q * 10u));
        val = q;
    } while (val > 0u && n < 10u);
    for (i = 0u; i < n; ++i) { out[i] = tmp[n - 1u - i]; }
    out[n] = '\0';
    return n;
}

PRO_TLCD_NOINLINE static void tlcd_fmt_u2(char *out, uint32_t val)
{
    uint32_t q = 0u;
    if (val > 99u) { val = 99u; }
    while (val >= 10u) { val -= 10u; ++q; }
    out[0] = (char)('0' + q);
    out[1] = (char)('0' + val);
}

PRO_TLCD_NOINLINE static uint32_t tlcd_fmt_x10(char *out, int32_t val10, uint8_t show_sign)
{
    uint32_t p = 0u, mag, whole;
    if (val10 < 0) { out[p++] = '-'; mag = (uint32_t)(-val10); }
    else { if (show_sign) { out[p++] = '+'; } mag = (uint32_t)val10; }
    if (mag > 9999u) { mag = 9999u; }
    whole = mag / 10u;
    p += tlcd_fmt_u32(&out[p], whole);
    out[p++] = '.';
    out[p++] = (char)('0' + (mag - whole * 10u));
    out[p] = '\0';
    return p;
}

PRO_TLCD_NOINLINE static void tlcd_fmt_temp(char *out, int16_t temp_c)
{
    uint32_t p = 0u;
    if (temp_c > -100 && temp_c < 150) {
        int32_t tc = temp_c;
        if (tc < 0) { out[p++] = '-'; tc = -tc; }
        p += tlcd_fmt_u32(&out[p], (uint32_t)tc);
    } else { out[p++] = '-'; out[p++] = '-'; }
    out[p++] = '^'; out[p++] = 'C'; out[p] = '\0';
}

PRO_TLCD_NOINLINE static void tlcd_fmt_dist(char *out, uint16_t cm)
{
    uint32_t p;
    if (cm == 65535u) { tlcd_memcpy(out, "*INF", 5u); }
    else if (cm == 0u) { tlcd_memcpy(out, "-.-M", 5u); }
    else {
        p = tlcd_fmt_x10(out, (int32_t)(((uint32_t)cm + 5u) / 10u), 0u);
        out[p++] = 'M'; out[p] = '\0';
    }
}

PRO_TLCD_NOINLINE static void tlcd_fmt_mmss(char *out, uint16_t sec)
{
    uint32_t m = (uint32_t)sec / 60u;
    tlcd_fmt_u2(&out[0], m);
    out[2] = ':';
    tlcd_fmt_u2(&out[3], (uint32_t)sec - m * 60u);
    out[5] = '\0';
}

PRO_TLCD_NOINLINE static void tlcd_copy_str(
    char *dst, const char *src, uint32_t max_chars, const char *fallback)
{
    uint32_t i = 0u;
    if (src != NULL) { while (i < max_chars && src[i] != '\0') { dst[i] = src[i]; ++i; } }
    if (i == 0u && fallback != NULL) {
        while (i < max_chars && fallback[i] != '\0') { dst[i] = fallback[i]; ++i; }
    }
    dst[i] = '\0';
}

PRO_TLCD_NOINLINE static void tlcd_bar(
    int32_t x, int32_t y, uint32_t wh16, uint32_t val_max, uint32_t peak)
{
    int32_t w = WH16_W(wh16), h = WH16_H(wh16);
    uint32_t val = val_max >> 16u, max_v = val_max & 0xFFFFu;
    int32_t iw = w - 4, ih = h - 4, fw;
    tlcd_rect(x, y, w, h);
    if (iw <= 0 || ih <= 0 || max_v == 0u) { return; }
    if (val > max_v) { val = max_v; }
    fw = (int32_t)((val * (uint32_t)iw) / max_v);
    if (val > 0u && fw == 0) { fw = 1; }
    if (fw > 0) { tlcd_fill(x + 2, y + 2, fw, ih); }
    if (peak > 0u) {
        int32_t px;
        if (peak > max_v) { peak = max_v; }
        px = (int32_t)((peak * (uint32_t)iw) / max_v);
        if (px > 1 && px < iw) { tlcd_fill(x + 2 + px, y + 1, 2, h - 2); }
    }
}

PRO_TLCD_NOINLINE static void tlcd_batt_icon(int32_t x, int32_t y, uint8_t pct, uint8_t pwr)
{
    uint32_t clamped = (pct > 100u) ? 100u : (uint32_t)pct;
    tlcd_bar(x, y, WH16(24, 12), (clamped << 16u) | 100u, 0u);
    tlcd_fill(x + 24, y + 3, 2, 6);
    if (pwr == PRO_TOPLCD_PWR_CHARGING) { tlcd_s1(x + 28, y + 2, "!"); }
    else if (pwr == PRO_TOPLCD_PWR_AC_EXT) { tlcd_s1(x + 28, y + 2, "AC"); }
}

PRO_TLCD_NOINLINE static void tlcd_batt_inline(int32_t x, int32_t y, const GfxProTopLcdTelemetry *t)
{
    char buf[8];
    uint32_t pct = (t->batt_pct > 100u) ? 100u : (uint32_t)t->batt_pct;
    uint32_t p = tlcd_fmt_u32(buf, pct);
    buf[p++] = '%'; buf[p] = '\0';
    tlcd_batt_icon(x, y, (uint8_t)pct, t->power_state);
    tlcd_s1(x + ((t->power_state != PRO_TOPLCD_PWR_BATTERY) ? 44 : 30), y + 2, buf);
}

PRO_TLCD_NOINLINE static void tlcd_draw_temp_pair(int32_t x, int32_t y, const char *lbl, int16_t tc)
{
    char buf[10];
    tlcd_s1(x, y, lbl);
    tlcd_fmt_temp(buf, tc);
    tlcd_s1(x + 22, y, buf);
}

PRO_TLCD_NOINLINE static void tlcd_draw_prefix_x10(int32_t x, int32_t y, char ch, int32_t v10)
{
    char buf[12];
    buf[0] = ch;
    tlcd_fmt_x10(&buf[1], v10, 1u);
    tlcd_s1(x, y, buf);
}

static const int16_t k_sin_q8_3deg[17] = {
    0, 13, 27, 40, 53, 66, 79, 92, 104, 116, 128, 139, 150, 161, 171, 181, 181
};
static const int16_t k_cos_q8_3deg[17] = {
    256, 256, 255, 253, 250, 247, 243, 239, 234, 228, 222, 215, 207, 199, 190, 181, 181
};

PRO_TLCD_NOINLINE static int32_t tlcd_draw_horizon(
    int32_t x, int32_t y, uint32_t wh16, const GfxProTopLcdTelemetry *t)
{
    int32_t w = WH16_W(wh16), h = WH16_H(wh16);
    int32_t cx = x + (w >> 1), cy = y + (h >> 1);
    int32_t half_len = (w * 3) >> 3, max_p = (h * 5) >> 4, wing = w >> 3;
    int32_t deg = t->roll_deg10, neg = 0, sv, cv, dx, dy, p_off;
    uint32_t idx, rem;
    if (deg < 0) { neg = 1; deg = -deg; }
    if (deg > 450) { deg = 450; }
    idx = (uint32_t)deg / 30u; rem = (uint32_t)deg - idx * 30u;
    sv = k_sin_q8_3deg[idx] + (((k_sin_q8_3deg[idx + 1u] - k_sin_q8_3deg[idx]) * (int32_t)rem) / 30);
    cv = k_cos_q8_3deg[idx] + (((k_cos_q8_3deg[idx + 1u] - k_cos_q8_3deg[idx]) * (int32_t)rem) / 30);
    if (neg) { sv = -sv; }
    dx = (half_len * cv) >> 8; dy = (half_len * sv) >> 8;
    p_off = (t->pitch_deg10 * max_p) / 150;
    if (p_off > max_p) { p_off = max_p; }
    if (p_off < -max_p) { p_off = -max_p; }
    tlcd_hl(x + 2, cy, wing);
    tlcd_hl(x + w - 2 - wing, cy, wing);
    tlcd_line_clipped(cx - dx, cy + p_off - dy, cx + dx, cy + p_off + dy,
                      x + 2, y + 2, x + w - 2, y + h - 2);
    return p_off;
}

/* True optical reciprocal lens distance scale: 2.5m sits dead-center, inf at right */
PRO_TLCD_NOINLINE static int32_t tlcd_dist_to_px(uint16_t cm, int32_t bar_w)
{
    if (bar_w <= 4) { return 0; }
    if (cm == 65535u) { return bar_w; }
    return (int32_t)(((uint32_t)cm * (uint32_t)bar_w) / ((uint32_t)cm + 250u));
}

/* =========================================================================
 * ZONE A: Top-Right Telemetry Column (244, 4, 58x130 px)
 * ========================================================================= */
PRO_TLCD_NOINLINE static void tlcd_draw_zone_a(int32_t ox, int32_t oy, const GfxProTopLcdTelemetry *t)
{
    char buf[16];
    uint32_t pct = (t->batt_pct > 100u) ? 100u : (uint32_t)t->batt_pct;
    int32_t i;

    if (t->batt_pct > 100u) return;
    tlcd_clr(ox, oy, 58, 130);
    tlcd_fill(ox, oy + 2, 1, 126);

    {
        uint32_t dn = tlcd_fmt_u32(buf, pct);
        buf[dn] = '%'; buf[dn + 1u] = '\0';
        if (tlcd_rom_str(0, 0, buf, ST_2X) > 0) {
            tlcd_str_c(ox + 3, oy + 3, WH16(54, ST_2X), buf);
        } else {
            tlcd_str_c(ox + 3, oy + 6, WH16(54, ST_1X | ST_BOLD), buf);
        }
    }
    tlcd_batt_icon(ox + 9, oy + 23, (uint8_t)pct, t->power_state);
    tlcd_hl(ox + 4, oy + 40, 52);

    for (i = 0; i < 2; ++i) {
        int16_t tc = (i == 0) ? t->pwb_temp_c : t->batt_temp_c;
        int16_t lim = (i == 0) ? PRO_TOPLCD_TEMP_WARN_PWB_C : PRO_TOPLCD_TEMP_WARN_BAT_C;
        int32_t ry = oy + 44 + i * 23;
        uint8_t warn = (tc >= lim && tc < 150) ? 1u : 0u;
        uint32_t st = warn ? (ST_1X | ST_INV) : ST_1X;
        if (warn) { tlcd_pill_fill(ox + 3, ry, 54, 20); }
        (void)tlcd_str(ox + 5, ry + 2, (i == 0) ? "PWB" : "BAT", st);
        tlcd_fmt_temp(buf, tc);
        (void)tlcd_str(ox + 24, ry + 11, buf, st);
    }
    tlcd_hl(ox + 4, oy + 91, 52);
    tlcd_s1(ox + 15, oy + 95, "COLOR");
#if defined(__arm__)
    /* Stock films by the number stock keeps for the film in use, 0x01C97F31, in photo and movie mode alike.
     * The name is read from stock's own lists of names, which are always in memory. The letters after it are a filter.
     * Four films have no name there that fits into 6 characters. They get a short form. */
    static const struct { uint32_t name; char more[7]; } films[] = {
        {0x014867D4u, ""}, {0x01468795u, ""}, {0u, ""}, {0x01468769u, ""}, {0u, ""}, {0x01486824u, ""}, {0u, ""},
        {0x0143DA7Eu, ""}, {0x0143DA7Eu, "+R"}, {0x0143DA7Eu, "+Y"}, {0x0143DA7Eu, "+G"}, {0u, "PRO ST"}, {0u, "PRO HI"},
        {0x01486900u, ""}, {0x01486978u, ""}, {0x01486978u, "+R"}, {0x01486978u, "+Y"}, {0x01486978u, "+G"},
        {0x01486948u, ""}, {0u, "C NEG"}, {0x0148695Cu, ""}, {0u, "N NEG"}};
    static const char tags[][7] = {"", "RA", "FC", "W+", "3D", "NAT", "NA", "NR"};
    static const char logs[][7] = {"", "ACES", "LOG14", "LOG15", "HLG", "LOG12", "PARAM", "USER"};
    uint32_t mode = gfx_pro_native_menus_get_film_sim_pro();
    uint32_t log = gfx_pro_native_menus_get_val(PRO_MENU_FLOG2_GAMUT);
    uint32_t custom = gfx_pro_native_menus_get_val(PRO_MENU_CUSTOM_3D_LUT);
    uint32_t film = *(const volatile uint8_t *)(uintptr_t)0x01C97F31u;
    const char *tag = (log && log < 8u) ? logs[log] : custom == 1u ? "MON" : custom == 2u ? "CUBE" : tags[mode < 8u ? mode : 0u];
    if (!tag[0] && film < sizeof films / sizeof *films) {
        const volatile char *name = (const volatile char *)(uintptr_t)films[film].name;
        uint32_t n = 0u, most = films[film].more[0] ? 4u : 6u;
        while (name && n < most && name[n] >= 'A' && name[n] <= 'Z') { buf[n] = name[n]; ++n; }
        tlcd_copy_str(buf + n, films[film].more, 6u - n, n ? "" : "--");
    } else tlcd_copy_str(buf, tag, 6u, "--");
#else
    tlcd_copy_str(buf, t->recipe_tag, 6u, "PRO");
#endif
    tlcd_pill(ox + 4, oy + 106, WH16(52, 19), buf);
}

/* =========================================================================
 * VIEW 1 ZONE B: DoF/Hyperfocal Bar (or Shutter Angle+Focus / Mini-Level)
 * ========================================================================= */
PRO_TLCD_NOINLINE static void tlcd_draw_zone_b_focus(
    int32_t ox, int32_t oy, int32_t bw, uint8_t angle_mode, const GfxProTopLcdTelemetry *t)
{
    char buf[16];
    int32_t bar_x = ox + 5, bar_w = bw - 10;
    int32_t f_px, n_px, r_px;

    tlcd_clr(ox, oy, bw, 46);
    tlcd_rect(ox, oy, bw, 46);

    tlcd_pill(ox + 3, oy + 3, WH16(17, 11), t->focus_is_mf ? "MF" : "AF");
    tlcd_fmt_dist(buf, t->focus_dist_cm);
    (void)tlcd_str(ox + 23, oy + 5, buf, (bw >= 90) ? (ST_1X | ST_BOLD) : ST_1X);
    if (bw >= 90) {
        if (angle_mode) {
            uint32_t p = tlcd_fmt_x10(buf, (int32_t)t->shutter_angle_deg10, 0u);
            buf[p++] = '^'; buf[p] = '\0';
            tlcd_s1(ox + bw - 40, oy + 5, buf);
        } else if (t->snap_focus_on) {
            tlcd_pill(ox + bw - 33, oy + 3, WH16(30, 11), "SNAP");
        } else if (t->dof_far_cm == 65535u) {
            tlcd_pill(ox + bw - 29, oy + 3, WH16(26, 11), "HYP");
        }
    }

    f_px = tlcd_dist_to_px(t->focus_dist_cm, bar_w - 4);
    n_px = (t->dof_near_cm > 0u) ? tlcd_dist_to_px(t->dof_near_cm, bar_w - 4) : f_px;
    r_px = (t->dof_far_cm > 0u)  ? tlcd_dist_to_px(t->dof_far_cm,  bar_w - 4) : f_px;
    if (n_px > f_px) { n_px = f_px; }
    if (r_px < f_px) { r_px = f_px; }

    tlcd_hl(bar_x, oy + 23, bar_w);
    tlcd_fill(bar_x, oy + 20, 1, 7);
    tlcd_fill(bar_x + bar_w - 1, oy + 20, 1, 7);
    if (r_px > n_px) { tlcd_fill(bar_x + 2 + n_px, oy + 21, (r_px - n_px) + 1, 5); }
    tlcd_fill(bar_x + 1 + f_px, oy + 17, 3, 13);
    tlcd_clr(bar_x + 2 + f_px, oy + 21, 1, 5);

    buf[0] = 'N'; buf[1] = ' '; tlcd_fmt_dist(&buf[2], t->dof_near_cm);
    tlcd_s1(ox + 4, oy + 35, (bw >= 90) ? buf : &buf[2]);
    if (bw >= 90) {
        buf[0] = 'F'; buf[1] = ' '; tlcd_fmt_dist(&buf[2], t->dof_far_cm);
        tlcd_s1(ox + bw - 4 - (int32_t)(tlcd_strlen(buf) * 6u), oy + 35, buf);
    }
}

PRO_TLCD_NOINLINE static void tlcd_draw_yaw_bar(int32_t x, int32_t y, int32_t w, int16_t yaw10)
{
    int32_t half = (w / 2) - 4;
    int32_t y_px = ((int32_t)yaw10 * half) / 900;
    if (y_px > half)  { y_px = half; }
    if (y_px < -half) { y_px = -half; }
    tlcd_hl(x, y + 3, w);
    tlcd_fill(x + w / 2, y, 1, 7);
    tlcd_fill(x + w / 2 + y_px - 2, y, 5, 6);
}

PRO_TLCD_NOINLINE static void tlcd_draw_zone_b_level3(
    int32_t ox, int32_t oy, int32_t bw, const GfxProTopLcdTelemetry *t)
{
    char buf[12];
    int32_t p_off;
    uint8_t is_lvl = (t->roll_deg10 >= -5 && t->roll_deg10 <= 5 &&
                      t->pitch_deg10 >= -5 && t->pitch_deg10 <= 5) ? 1u : 0u;

    tlcd_clr(ox, oy, bw, 46);
    tlcd_rect(ox, oy, bw, 46);
    p_off = tlcd_draw_horizon(ox + 2, oy + 2, WH16((bw < 90) ? (bw - 4) : 68, 30), t);

    if (bw < 90) {
        tlcd_draw_prefix_x10(ox + 5, oy + 35, 'P', t->pitch_deg10);
        return;
    }

    tlcd_fill(ox + 75, oy + 5, 1, 27);
    tlcd_fill(ox + 73, oy + 17 + p_off, 5, 3);
    if (is_lvl) { tlcd_pill(ox + 82, oy + 4, WH16(36, 11), "LVL"); }
    else { tlcd_draw_prefix_x10(ox + 81, oy + 5, 'R', t->roll_deg10); }
    tlcd_draw_prefix_x10(ox + 81, oy + 17, 'P', t->pitch_deg10);

    tlcd_hl(ox + 4, oy + 32, bw - 8);
    if (t == &g_toplcd_telem) return; /* No live yaw source. */
    tlcd_draw_yaw_bar(ox + 6, oy + 36, 64, t->yaw_rel_deg10);
    {
        int32_t yd = t->yaw_rel_deg10 / 10;
        uint32_t p = 0u;
        buf[p++] = 'Y';
        if (yd < 0) { buf[p++] = '-'; yd = -yd; } else { buf[p++] = '+'; }
        p += tlcd_fmt_u32(&buf[p], (uint32_t)yd);
        buf[p++] = '^'; buf[p] = '\0';
        tlcd_s1(ox + 76, oy + 35, buf);
    }
}

/* =========================================================================
 * VIEW 2: Cinema Slate (Movie Standard: 64, 4, 178x84)
 * ========================================================================= */
PRO_TLCD_NOINLINE static void tlcd_draw_movie_cinema_slate(const GfxProTopLcdTelemetry *t)
{
    char buf[20];
    uint32_t p;
    int32_t ox = 64, oy = 4, bw, sx, i;

    if (t == &g_toplcd_telem) {
        if (t->tc_hh >= 24u) return;
        tlcd_clr(ox, oy + 57, 178, 22);
        goto timecode;
    }
    tlcd_clr(ox, oy, 178, 84);
    p = tlcd_fmt_x10(buf, (int32_t)t->shutter_angle_deg10, 0u);
    buf[p++] = '^'; buf[p] = '\0';
    tlcd_s2(ox + 2, oy + 4, buf);

    tlcd_copy_str(buf, t->codec_tag, 15u, "H265 720M OG");
    tlcd_pill(ox + 80, oy + 2, WH16(96, 11), buf);
    tlcd_s1(ox + 82, oy + 15, "SHUTTER ANGLE");
    tlcd_hl(ox + 2, oy + 25, 174);

    bw = t->audio_safety_track ? 114 : 158;
    sx = ox + 12 + (bw * 72) / 100;
    for (i = 0; i < 2; ++i) {
        int32_t ry = oy + 29 + i * 12;
        uint32_t lvl = (i == 0) ? t->audio_l_pct : t->audio_r_pct;
        uint32_t pk  = (i == 0) ? t->audio_peak_l_pct : t->audio_peak_r_pct;
        tlcd_s1(ox + 3, ry + 1, (i == 0) ? "L" : "R");
        tlcd_bar(ox + 12, ry, WH16(bw, 9), (lvl << 16u) | 100u, pk);
        tlcd_fill(sx, ry - 1, 1, 11);
    }

    if (t->audio_safety_track) {
        tlcd_pill_fill(ox + 130, oy + 29, 46, 21);
        tlcd_str_c(ox + 130, oy + 31, WH16(46, ST_1X | ST_INV), "SAFE");
        tlcd_str_c(ox + 130, oy + 41, WH16(46, ST_1X | ST_INV), "-12DB");
    }

    tlcd_hl(ox + 2, oy + 54, 174);
timecode:
    if (t->tc_hh >= 24u || t->tc_mm >= 60u || t->tc_ss >= 60u || t->tc_ff >= 60u) return;
    tlcd_pill(ox + 2, oy + 61, WH16(18, 14), "TC");
    {
        const uint8_t tc[4] = {t->tc_hh, t->tc_mm, t->tc_ss, t->tc_ff};
        for (i = 0; i < 4; ++i) {
            tlcd_fmt_u2(&buf[i * 3], tc[i]);
            buf[i * 3 + 2] = (i < 3) ? ':' : '\0';
        }
    }
    tlcd_s2(ox + 24, oy + 61, buf);
}

/* =========================================================================
 * VIEW 3: Unified Bracketing, Long-Exposure & Sequence Progress Slate
 * ========================================================================= */
static const char k_seq_names_packed[] =
    "SEQUENCE\0AE BKT\0ISO BKT\0FSIM BKT\0DR BKT\0WB BKT\0FOCUS BKT\0"
    "PIXEL SHIFT 16\0PS+BKT\0LIVE ND\0STAR TRAILS\0INTERVAL\0BULB TIMER\0";

PRO_TLCD_NO_NEON const char *gfx_pro_toplcd_seq_mode_name(GfxProTopLcdSeqKind kind)
{
    uint32_t idx = ((uint32_t)kind > 12u) ? 0u : (uint32_t)kind;
    const char *p = k_seq_names_packed;
    while (idx-- > 0u) { while (*p++ != '\0') {} }
    return p;
}

PRO_TLCD_NOINLINE static void tlcd_draw_sequence_slate(const GfxProTopLcdTelemetry *t)
{
    char buf[32], t1[8];
    uint32_t cur = t->seq_cur_frame;
    uint32_t tot = (t->seq_total_frames > 0u) ? (uint32_t)t->seq_total_frames : 1u;
    uint32_t p_cur, p_tot, p, segs, done, k;
    int32_t sw;

    tlcd_clr(0, 0, 304, 230);
    tlcd_pill(6, 5, WH16(118, 20), gfx_pro_toplcd_seq_mode_name((GfxProTopLcdSeqKind)t->seq_kind));
    tlcd_batt_inline(134, 9, t);
    tlcd_fmt_temp(buf, t->pwb_temp_c);
    tlcd_s1(256, 11, buf);
    tlcd_hl(6, 30, 292);
    if (t->seq_show_timer && t->seq_total_sec > 0u) {
        tlcd_fmt_mmss(buf, t->seq_elapsed_sec);
        buf[5] = '/';
        tlcd_fmt_mmss(&buf[6], t->seq_total_sec);
        tlcd_str_c(6, 36, WH16(292, ST_3X), buf);
        tlcd_memcpy(buf, "FRAME ", 6u);
        p = 6u + tlcd_fmt_u32(&buf[6], cur);
        buf[p++] = '/';
        tlcd_fmt_u32(&buf[p], tot);
        p_cur = t->seq_elapsed_sec; p_tot = t->seq_total_sec;
    } else {
        p = tlcd_fmt_u32(buf, cur);
        buf[p++] = '/';
        tlcd_fmt_u32(&buf[p], tot);
        tlcd_str_c(6, 36, WH16(292, ST_3X), buf);
        tlcd_copy_str(buf, t->seq_step_tag, 15u, "STEP");
        p_cur = cur; p_tot = tot;
    }
    tlcd_str_c(6, 78, WH16(292, ST_2X), buf);
    if (p_cur > p_tot) { p_cur = p_tot; }

    tlcd_bar(14, 106, WH16(276, 22), (p_cur << 16u) | p_tot, 0u);
    tlcd_rect(8, 138, 288, 86);
    p = tlcd_fmt_u32(buf, (p_tot > 0u) ? ((p_cur * 100u) / p_tot) : 0u);
    buf[p++] = '%'; buf[p] = '\0';
    tlcd_s2(16, 146, buf);

    if (t->seq_show_timer && t->seq_total_sec >= t->seq_elapsed_sec) {
        tlcd_fmt_mmss(t1, (uint16_t)(t->seq_total_sec - t->seq_elapsed_sec));
        tlcd_s1(82, 145, "REM");
        tlcd_s1(106, 145, t1);
    } else {
        tlcd_s1(82, 145, "STEP");
        tlcd_copy_str(buf, t->seq_step_tag, 10u, "-");
        tlcd_s1(112, 145, buf);
    }
    tlcd_draw_temp_pair(82, 158, "BAT", t->batt_temp_c);
    tlcd_copy_str(buf, t->recipe_tag, 6u, "PRO");
    tlcd_pill(232, 145, WH16(56, 18), buf);

    segs = (tot <= 16u) ? tot : 16u;
    done = (tot > 0u) ? ((cur * segs) / tot) : 0u;
    sw = 272 / (int32_t)segs;
    for (k = 0u; k < segs; ++k) {
        int32_t sx = 16 + (int32_t)k * sw;
        tlcd_rect(sx, 179, sw - 3, 18);
        if (k <= done) { tlcd_fill(sx + 2, 181, sw - 7, (k < done) ? 14 : 7); }
    }
    tlcd_str_c(8, 208, WH16(288, ST_1X), "PRO SEQUENCE * GFX100S");
}

/* =========================================================================
 * VIEW 4: Shifted / Full-Space Histogram Pro
 * ========================================================================= */
PRO_TLCD_NOINLINE static void tlcd_clip_gauge(int32_t x, const char *lbl, uint16_t val_x10)
{
    char buf[12];
    uint32_t p;
    if (val_x10 >= 50u) { tlcd_pill(x, 146, WH16(32, 13), lbl); }
    else { tlcd_s1(x + 2, 149, lbl); }
    tlcd_bar(x + 34, 148, WH16(60, 9), ((uint32_t)val_x10 << 16u) | 100u, 0u);
    p = tlcd_fmt_x10(buf, (int32_t)val_x10, 0u);
    buf[p++] = '%'; buf[p] = '\0';
    tlcd_s1(x + 98, 149, buf);
}

static const TlcdLbl k_hist_exp_lbls[4] = {
    {10u, 169u, ST_1X, "S.S."}, {102u, 169u, ST_1X, "F"},
    {166u, 169u, ST_1X, "ISO"}, {240u, 169u, ST_1X, "EV"}
};

PRO_TLCD_NOINLINE static void tlcd_draw_histogram_pro(
    const GfxProTopLcdConfig *cfg, const GfxProTopLcdTelemetry *t)
{
    char buf[20];
    uint32_t p;

    if (cfg->hist_compact_shift) {
        /* Idempotency guard: skip re-shifting if our footer divider (y=164), bottom border
         * (y=141), and clean gap (y=143) are still intact — prevents progressive smearing! */
        uint8_t shifted = 1u;
        int32_t row;
        for (row = 8; row < 296 && shifted; ++row) {
            if (!tlcd_px(row, 164, 2u)) { shifted = 0u; }
            else if (row >= 24 && row < 280 && (!tlcd_px(row, 141, 2u) || tlcd_px(row, 143, 2u))) {
                shifted = 0u;
            }
        }
        if (!shifted) {
            int32_t x, sy, sy0 = 44, rem = 0;
            uint32_t sw = (uint32_t)g_s.width, sh = (uint32_t)g_s.height, st = (uint32_t)g_s.stride;
            for (row = 0; row < 110; ++row) {
                int32_t sy1 = sy0 + 1;
                uint8_t *drow = g_s.buf + (sh - 1u - (uint32_t)(31 + row)) * st;
                rem += 32;
                if (rem >= 110) { rem -= 110; ++sy1; }
                for (x = 25; x < 279; ++x) {
                    uint32_t rx = sw - 1u - (uint32_t)x, bi = rx >> 3u;
                    uint8_t m = (uint8_t)(0x80u >> (rx & 7u)), acc = 0u;
                    for (sy = sy0; sy < sy1; ++sy) {
                        acc |= g_s.buf[(sh - 1u - (uint32_t)sy) * st + bi];
                    }
                    if (acc & m) { drow[bi] |= m; } else { drow[bi] &= (uint8_t)(~m); }
                }
                sy0 = sy1;
            }
        }
        tlcd_rect(24, 30, 256, 112);
        tlcd_clr(0, 142, 304, 88);
        tlcd_clr(0, 0, 304, 30);
    } else {
        tlcd_clr(0, 0, 304, 36);
        tlcd_clr(0, 190, 304, 40);
    }

    tlcd_batt_inline(8, 8, t);
    {
        int32_t i;
        for (i = 0; i < 2; ++i) {
            tlcd_draw_temp_pair(88 + i * 64, 10, (i == 0) ? "PWB" : "BAT",
                                (i == 0) ? t->pwb_temp_c : t->batt_temp_c);
        }
    }
    tlcd_copy_str(buf, t->recipe_tag, 6u, "C08");
    tlcd_pill(236, 5, WH16(60, 18), buf);

    if (cfg->hist_compact_shift) {
        int32_t i;
        for (i = 0; i < 2; ++i) {
            tlcd_clip_gauge(8 + i * 148, (i == 0) ? "SHAD" : "HIGH",
                            (i == 0) ? t->hist_shad_clip_x10 : t->hist_high_clip_x10);
        }
        tlcd_hl(8, 164, 288);
        tlcd_draw_lbls(k_hist_exp_lbls, 4u);

        buf[0] = '1'; buf[1] = '/';
        tlcd_fmt_u32(&buf[2], (t->exp_ss_den > 0u) ? (uint32_t)t->exp_ss_den : 250u);
        tlcd_s2(10, 180, buf);
        tlcd_fmt_x10(buf, (t->exp_fnum_x10 > 0u) ? (int32_t)t->exp_fnum_x10 : 28, 0u);
        tlcd_s2(102, 180, buf);
        tlcd_fmt_u32(buf, (t->exp_iso > 0u) ? (uint32_t)t->exp_iso : 100u);
        tlcd_s2(166, 180, buf);
        tlcd_fmt_x10(buf, t->exp_ev_x10, 1u);
        tlcd_s2(236, 180, buf);
    }

    tlcd_hl(8, 204, 288);
    tlcd_s1(10, 212, t->focus_is_mf ? "MF" : "AF");
    tlcd_fmt_dist(buf, t->focus_dist_cm);
    tlcd_s1(28, 212, buf);
    tlcd_draw_prefix_x10(86, 212, 'R', t->roll_deg10);
    tlcd_draw_prefix_x10(144, 212, 'P', t->pitch_deg10);
    p = tlcd_fmt_x10(buf, (int32_t)t->shutter_angle_deg10, 0u);
    buf[p++] = '^'; buf[p] = '\0';
    tlcd_s1(250, 212, buf);
}

/* =========================================================================
 * VIEW 5: Zero-Power Persistent Power-Off Owner Screen (`initcont` hook!)
 * ========================================================================= */
PRO_TLCD_NOINLINE static uint8_t tlcd_qr_bit(const GfxProTopLcdConfig *cfg, int32_t r, int32_t c)
{
    if (cfg->qr_custom_valid) {
        uint32_t idx = (uint32_t)(r * 21 + c);
        return (uint8_t)((cfg->qr_bits[idx >> 3u] >> (7u - (idx & 7u))) & 1u);
    }
    {
        int32_t dr = (r >= 13) ? (r - 14) : r;
        int32_t dc = (c >= 13) ? (c - 14) : c;
        if ((r < 8 || c < 8) && (r < 8 || r >= 13) && (c < 8 || c >= 13)) {
            if ((uint32_t)dr > 6u || (uint32_t)dc > 6u) { return 0u; }
            return (uint8_t)(dr == 0 || dr == 6 || dc == 0 || dc == 6 ||
                             ((uint32_t)(dr - 2) <= 2u && (uint32_t)(dc - 2) <= 2u));
        }
    }
    if (r == 6 || c == 6) { return (uint8_t)(((r + c) & 1) == 0); }
    return (uint8_t)((((r * 7 + c * 11 + (r ^ c) * 3) >> 1) & 1) != 0);
}

static const TlcdLbl k_pwroff_lbls[4] = {
    {14u, 11u, ST_2X | ST_INV, "GFX100S"},
    {214u, 14u, ST_1X | ST_INV, "PRO 2.13  OFF"},
    {10u, 108u, ST_1X, "LAST RECIPE"},
    {184u, 133u, ST_1X, "ZERO-POWER LCD"}
};

static const uint16_t k_pwroff_boxes[5][4] = {
    {6u, 38u, 210u, 30u}, {6u, 72u, 210u, 26u}, {111u, 72u, 0x8001u, 26u},
    {224u, 38u, 73u, 73u}, {6u, 144u, 292u, 80u}
};

PRO_TLCD_NOINLINE static void tlcd_draw_poweroff_screen(
    const GfxProTopLcdConfig *cfg, const GfxProTopLcdTelemetry *t)
{
    char buf[32];
    uint32_t pct = (t->batt_pct > 100u) ? 100u : (uint32_t)t->batt_pct, p;
    int32_t r, c, i;

    tlcd_clr(0, 0, 304, 230);
    tlcd_pill_fill(4, 4, 296, 28);
    tlcd_draw_lbls(k_pwroff_lbls, 4u);
    tlcd_draw_boxes(k_pwroff_boxes, 5u);

    tlcd_batt_icon(14, 47, (uint8_t)pct, t->power_state);
    p = tlcd_fmt_u32(buf, pct); buf[p++] = '%'; buf[p] = '\0';
    tlcd_s2(62, 46, buf);
    tlcd_s1(148, 49, (pct <= 15u) ? "LOW BATT" : "READY");

    for (i = 0; i < 2; ++i) {
        int32_t bx = 12 + i * 106;
        tlcd_pill(bx, 78, WH16(24, 13), (i == 0) ? "SD1" : "SD2");
        tlcd_fmt_u32(buf, (i == 0) ? t->sd1_rem_shots : t->sd2_rem_shots);
        (void)tlcd_str(bx + 30, 81, buf, ST_1X | ST_BOLD);
    }

    tlcd_copy_str(buf, t->recipe_tag, 6u, "REALA");
    tlcd_pill(100, 102, WH16(116, 19), buf);

    for (r = 0; r < 21; ++r) {
        for (c = 0; c < 21; ++c) {
            if (tlcd_qr_bit(cfg, r, c)) { tlcd_fill(229 + c * 3, 43 + r * 3, 3, 3); }
        }
    }
    tlcd_str_c(224, 114, WH16(73, ST_1X), "SCAN INFO");
    tlcd_pill(6, 130, WH16(134, 14), "OWNER / RETURN INFO");
    {
        const char *const lines[3] = {cfg->owner_line1, cfg->owner_line2, cfg->owner_line3};
        const char *const fb[3]    = {"OWNER: GFX100S PRO", "IF FOUND PLEASE CONTACT", ""};
        for (i = 0; i < 3; ++i) {
            tlcd_copy_str(buf, lines[i], 27u, fb[i]);
            (void)tlcd_str(16, 155 + i * 22, buf, (i == 0) ? (ST_1X | ST_BOLD) : ST_1X);
        }
    }
}

/* =========================================================================
 * VIEW 6 (Bonus): Full-Canvas 3-Axis Tripod Spirit Level
 * ========================================================================= */
static const TlcdLbl k_lvl_yaw_lbls[3] = {
    {18u, 211u, ST_1X, "-90^"}, {146u, 211u, ST_1X, "0^"}, {266u, 211u, ST_1X, "+90^"}
};
static const uint16_t k_lvl_boxes[7][4] = {
    {8u, 30u, 194u, 142u}, {92u, 74u, 0x801Au, 1u}, {92u, 128u, 0x801Au, 1u},
    {103u, 99u, 0x8005u, 5u}, {208u, 30u, 20u, 142u}, {208u, 101u, 0x8014u, 1u},
    {8u, 178u, 288u, 46u}
};

PRO_TLCD_NOINLINE static void tlcd_draw_level3_full(const GfxProTopLcdTelemetry *t)
{
    char buf[16];
    int32_t p_off, i;
    uint8_t is_lvl = (t->roll_deg10 >= -5 && t->roll_deg10 <= 5 &&
                      t->pitch_deg10 >= -5 && t->pitch_deg10 <= 5) ? 1u : 0u;
    const char *const ax_lbl[3] = {"ROLL", "PITCH", "GYRO YAW"};
    const int16_t ax_val[3] = {t->roll_deg10, t->pitch_deg10, t->yaw_rel_deg10};

    tlcd_clr(0, 0, 304, 230);
    tlcd_pill(6, 4, WH16(92, 19), "3-AXIS LEVEL");
    tlcd_batt_inline(106, 8, t);
    tlcd_fmt_temp(buf, t->pwb_temp_c);
    tlcd_s1(184, 10, buf);
    if (is_lvl) { tlcd_pill(232, 4, WH16(66, 19), "LOCKED"); }
    else { tlcd_s1(238, 10, "TILTED"); }

    tlcd_draw_boxes(k_lvl_boxes, 7u);
    p_off = tlcd_draw_horizon(8, 30, WH16(194, 142), t);
    tlcd_pill_fill(211, 95 + p_off, 14, 12);

    for (i = 0; i < 3; ++i) {
        tlcd_s1(236, 36 + i * 46, ax_lbl[i]);
        tlcd_fmt_x10(buf, ax_val[i], 1u);
        (void)tlcd_str(236, 48 + i * 46, buf, ST_1X | ST_BOLD);
    }

    tlcd_draw_yaw_bar(24, 195, 256, t->yaw_rel_deg10);
    tlcd_draw_lbls(k_lvl_yaw_lbls, 3u);
}

/* =========================================================================
 * Public API Implementation
 * ========================================================================= */
PRO_TLCD_NO_NEON void gfx_pro_toplcd_config_defaults(GfxProTopLcdConfig *cfg)
{
    if (cfg != NULL) { tlcd_memcpy(cfg, &k_default_cfg, sizeof(*cfg)); }
}

PRO_TLCD_NO_NEON void gfx_pro_toplcd_telemetry_defaults(GfxProTopLcdTelemetry *t)
{
    if (t != NULL) { tlcd_memcpy(t, &k_default_telem, sizeof(*t)); }
}

PRO_TLCD_NO_NEON GfxProTopLcdConfig *gfx_pro_toplcd_get_config(void)
{
    return tlcd_ensure_init() ? &g_toplcd_cfg : NULL;
}

PRO_TLCD_NO_NEON GfxProTopLcdTelemetry *gfx_pro_toplcd_get_telemetry(void)
{
    return tlcd_ensure_init() ? &g_toplcd_telem : NULL;
}

PRO_TLCD_NO_NEON void gfx_pro_toplcd_set_rom_font_base(const uint8_t *rom_base, uint32_t rom_bytes)
{
#if !defined(__arm__)
    g_rom_base = rom_base;
    g_rom_bytes = rom_bytes;
#else
    (void)rom_base;
    (void)rom_bytes;
#endif
}

PRO_TLCD_NO_NEON static inline uint16_t rd_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

PRO_TLCD_NO_NEON GfxProTopLcdMode gfx_pro_toplcd_detect_mode(
    const uint8_t *ui_widget_tbl, uint32_t ui_widget_tbl_bytes, uint16_t scene_id)
{
    uint32_t max_slots, idx, active_slots = 0u;
    uint8_t has_movie_icon = 0u;
    if (ui_widget_tbl == NULL || ui_widget_tbl_bytes < PRO_TOPLCD_UI_WIDGET_STRIDE) {
        return PRO_TOPLCD_MODE_UNKNOWN;
    }
    max_slots = ui_widget_tbl_bytes / PRO_TOPLCD_UI_WIDGET_STRIDE;
    if (max_slots > PRO_TOPLCD_UI_WIDGET_SLOTS) { max_slots = PRO_TOPLCD_UI_WIDGET_SLOTS; }

    for (idx = 0u; idx < max_slots; ++idx) {
        const uint8_t *slot = ui_widget_tbl + idx * PRO_TOPLCD_UI_WIDGET_STRIDE;
        uint32_t wtype = rd_u32_le(slot + 0x5Cu);
        uint16_t gid0  = rd_u16_le(slot + 8u);
        /* Stock memset(0x03A35F20, 0xFF, 26112) marks unused slots with 0xFF (see 0x03c01708). */
        if (wtype == 0xFFFFFFFFu || (wtype == 0u && gid0 == 0u)) { continue; }
        ++active_slots;
        if (wtype == 28u) { return PRO_TOPLCD_MODE_VIRTUAL_DIALS; }
        if (wtype == 37u) {
            /* Stock 0x03c2faa0 draws the 256x144 histogram bitmap only when slot[0] == 0. */
            if (rd_u32_le(slot) == 0u) { return PRO_TOPLCD_MODE_HISTOGRAM; }
            continue;
        }
        if (gid0 == 0x0006u) { return PRO_TOPLCD_MODE_HISTOGRAM; }
        if (gid0 == 0x0001u) { return PRO_TOPLCD_MODE_VIRTUAL_DIALS; }
        if (gid0 == 0x135Bu || gid0 == 0x1326u) { has_movie_icon = 1u; }
    }
    if (active_slots == 0u) {
        /* Empty/boot/sleep widget table: never paint bogus defaults onto a blank Top Sub-LCD. */
        return PRO_TOPLCD_MODE_UNKNOWN;
    }
    return (has_movie_icon || scene_id == 50u)
         ? PRO_TOPLCD_MODE_MOVIE_STANDARD
         : PRO_TOPLCD_MODE_STILL_STANDARD;
}

PRO_TLCD_NO_NEON uint16_t gfx_pro_toplcd_calc_shutter_angle_deg10(
    uint32_t ss_num, uint32_t ss_den, uint32_t fps_x100)
{
    /* a <= 1000, b <= 24000 => a * b * 36 <= 864,000,000 < 2^32 (strictly overflow-free!) */
    uint32_t a, b, num, q, r, res;
    if (ss_num == 0u || ss_den == 0u || fps_x100 == 0u) { return 1800u; }
    a = (ss_num > 1000u) ? 1000u : ss_num;
    b = (fps_x100 > 24000u) ? 24000u : fps_x100;
    num = a * b * 36u;
    q = num / ss_den;
    r = num - q * ss_den;
    res = q + ((r >= ((ss_den >> 1u) + (ss_den & 1u))) ? 1u : 0u);
    if (res < 1u) { res = 1u; }
    if (res > 3600u) { res = 3600u; }
    return (uint16_t)res;
}

PRO_TLCD_NO_NEON uint32_t gfx_pro_toplcd_render_fb(
    uint8_t *fb_304x230, uint32_t fb_bytes, GfxProTopLcdMode mode,
    const GfxProTopLcdConfig *cfg, const GfxProTopLcdTelemetry *telem)
{
    uint32_t mask = 0u;
    if (fb_304x230 == NULL || fb_bytes < PRO_TOPLCD_FB_BYTES ||
        cfg == NULL || telem == NULL || cfg->enabled == 0u) {
        return 0u;
    }
    if (cfg->force_view != 0u && mode != PRO_TOPLCD_MODE_POWEROFF) {
        mode = (GfxProTopLcdMode)cfg->force_view;
    } else if (telem->seq_kind != PRO_TOPLCD_SEQ_NONE &&
               mode != PRO_TOPLCD_MODE_POWEROFF &&
               mode != PRO_TOPLCD_MODE_VIRTUAL_DIALS) {
        mode = PRO_TOPLCD_MODE_SEQUENCE_SLATE;
    }
    if (mode == PRO_TOPLCD_MODE_VIRTUAL_DIALS || mode == PRO_TOPLCD_MODE_UNKNOWN) {
        return 0u;
    }

    g_s.buf = fb_304x230; g_s.width = PRO_TOPLCD_WIDTH; g_s.height = PRO_TOPLCD_HEIGHT;
    g_s.stride = PRO_TOPLCD_STRIDE; g_s.rotated_180 = 1u; g_s.pad = 0u;

    switch (mode) {
        case PRO_TOPLCD_MODE_SEQUENCE_SLATE:
            tlcd_draw_sequence_slate(telem);
            return (1u << 4u);
        case PRO_TOPLCD_MODE_POWEROFF:
            if (!cfg->enable_poweroff_screen) { return 0u; }
            tlcd_draw_poweroff_screen(cfg, telem);
            return (1u << 5u);
        case PRO_TOPLCD_MODE_LEVEL3_FULL:
            tlcd_draw_level3_full(telem);
            return (1u << 6u);
        case PRO_TOPLCD_MODE_HISTOGRAM:
            if (cfg->show_hist_bars) { tlcd_draw_histogram_pro(cfg, telem); mask = (1u << 2u); }
            return mask;
        case PRO_TOPLCD_MODE_STILL_STANDARD:
        case PRO_TOPLCD_MODE_MOVIE_STANDARD:
            if (cfg->show_zone_a) { tlcd_draw_zone_a(244, 4, telem); mask |= 1u; }
            if (mode == PRO_TOPLCD_MODE_STILL_STANDARD) {
                int32_t zb_w = cfg->stock_batt_visible ? 64 : 122;
                if (cfg->zone_b_mode == PRO_TOPLCD_ZB_LEVEL3) {
                    tlcd_draw_zone_b_level3(180, 182, zb_w, telem); mask |= 2u;
                } else if (cfg->zone_b_mode == PRO_TOPLCD_ZB_DOF_FOCUS ||
                           cfg->zone_b_mode == PRO_TOPLCD_ZB_FOCUS_ANGLE) {
                    tlcd_draw_zone_b_focus(180, 182, zb_w, (cfg->zone_b_mode == PRO_TOPLCD_ZB_FOCUS_ANGLE) ? 1u : 0u, telem);
                    mask |= 2u;
                }
            } else if (cfg->show_movie_cinema) {
                tlcd_draw_movie_cinema_slate(telem);
                mask |= 8u;
            }
            return mask;
        default:
            return 0u;
    }
}

PRO_TLCD_NO_NEON uint32_t gfx_pro_toplcd_render_zone_a_bitmap(
    uint8_t *out_bmp_58x130, uint32_t out_bytes, const GfxProTopLcdTelemetry *telem)
{
    TopLcdSurface saved;
    if (out_bmp_58x130 == NULL || out_bytes < (8u * 130u) || telem == NULL) { return 0u; }
    saved = g_s;
    g_s.buf = out_bmp_58x130; g_s.width = 58u; g_s.height = 130u;
    g_s.stride = 8u; g_s.rotated_180 = 0u; g_s.pad = 0u;
    tlcd_draw_zone_a(0, 0, telem);
    g_s = saved;
    return 1u;
}

/* =========================================================================
 * Live Hardware Hooks (`TSK_DOTLCD` flush + `initcont` power-off flush)
 * ========================================================================= */
PRO_TLCD_NO_NEON int32_t gfx_pro_toplcd_flush_hook(uint32_t arg)
{
#if defined(__arm__)
    uintptr_t ret_addr = (uintptr_t)__builtin_return_address(0);
    /* Case 6 boot init (0x0124cd80), Case 8 invert (0x0124d340), Case 9 polarity (0x0124d394)
     * must NOT consume g_poweroff_latched before initcont's subcmd 6 clear + subcmd 7 flush! */
    uint8_t is_non_frame_flush = (ret_addr == 0x0124cd80u ||
                                  ret_addr == 0x0124d340u ||
                                  ret_addr == 0x0124d394u) ? 1u : 0u;
    GfxProTopLcdMode mode = PRO_TOPLCD_MODE_UNKNOWN;
    uint8_t skip_render = 0u;
    if (!g_dotlcd_marked) {
        g_dotlcd_marked = 1u;
        gfx_pro_diag_mark(PRO_DIAG_ST_DOTLCD_FIRST, arg, 0u);
    }
    if (tlcd_ensure_init() && __atomic_load_n(&g_toplcd_cfg.enabled, __ATOMIC_ACQUIRE) != 0u) {
        const volatile uint8_t *batt_ctx = (const volatile uint8_t *)(uintptr_t)PRO_TOPLCD_BATT_CTX_ADDR;
        uint32_t raw_pct = *(const volatile uint32_t *)(batt_ctx + PRO_TOPLCD_BATT_PCT_OFF);
        /* Stock 0x0121555c reads active slot (0=body, 1=grip, stride 16); strictly 1-byte read (+0x5D=THERM_STS). */
        uint8_t batt_slot = *(const volatile uint8_t *)(batt_ctx + PRO_TOPLCD_BATT_SLOT_OFF);
        uint8_t raw_sts = *(const volatile uint8_t *)(batt_ctx + PRO_TOPLCD_BATT_STS_OFF + ((batt_slot <= 1u) ? ((uint32_t)batt_slot << 4u) : 0u));
        uint8_t usbc_valid   = *(const volatile uint8_t *)(uintptr_t)PRO_TOPLCD_USBC_VALID_ADDR;
        uint8_t batt_present = usbc_valid ? *(const volatile uint8_t *)(uintptr_t)PRO_TOPLCD_BATT_PRESENT_ADDR : 0u;
        uint8_t usbc_chg     = *(const volatile uint8_t *)(uintptr_t)PRO_TOPLCD_USBC_CHG_ADDR;
        uint8_t usbc_pd      = usbc_valid ? *(const volatile uint8_t *)(uintptr_t)PRO_TOPLCD_USBC_PD_PWR_ADDR : 0u;
        uint8_t *fb = (uint8_t *)(uintptr_t)PRO_TOPLCD_FB_ADDR;

        if ((!usbc_valid || batt_present != 0u) && raw_pct <= 100u) {
            __atomic_store_n(&g_toplcd_telem.batt_pct, (uint8_t)raw_pct, __ATOMIC_RELAXED);
        }
        /* Guard boot-init sentinel: batt_init (0x01214690) writes 10 before first sample; true AC/PD has usbc_valid && usbc_pd. */
        if (raw_sts == PRO_TOPLCD_BATT_STS_AC && usbc_valid && usbc_pd != 0u) {
            /* Stock hides battery icon when BATT_STS==10 (AC/USB-C PD/DC coupler) */
            uint8_t pwr = (usbc_chg != 0u) ? PRO_TOPLCD_PWR_CHARGING : PRO_TOPLCD_PWR_AC_EXT;
            __atomic_store_n(&g_toplcd_telem.power_state, pwr, __ATOMIC_RELAXED);
            __atomic_store_n(&g_toplcd_cfg.stock_batt_visible, 0u, __ATOMIC_RELAXED);
        } else {
            uint8_t pwr = (usbc_chg != 0u) ? PRO_TOPLCD_PWR_CHARGING : PRO_TOPLCD_PWR_BATTERY;
            __atomic_store_n(&g_toplcd_telem.power_state, pwr, __ATOMIC_RELAXED);
            __atomic_store_n(&g_toplcd_cfg.stock_batt_visible, 1u, __ATOMIC_RELAXED);
        }
        if (is_non_frame_flush) {
            if (__atomic_load_n(&g_poweroff_latched, __ATOMIC_ACQUIRE) != 0u ||
                __atomic_load_n(&g_poweroff_drawn, __ATOMIC_ACQUIRE) != 0u) {
                skip_render = 1u;
            }
        } else if (__atomic_load_n(&g_poweroff_drawn, __ATOMIC_ACQUIRE) != 0u) {
            skip_render = 1u;
        } else if (__atomic_exchange_n(&g_poweroff_latched, 0u, __ATOMIC_ACQ_REL) != 0u) {
            mode = PRO_TOPLCD_MODE_POWEROFF;
        }
        if (!skip_render && mode == PRO_TOPLCD_MODE_UNKNOWN) {
            const uint8_t *ui_tbl = (const uint8_t *)(uintptr_t)PRO_TOPLCD_UI_WIDGET_TBL_ADDR;
            uint16_t scene_id = *(const volatile uint16_t *)(uintptr_t)PRO_TOPLCD_UI_SCENE_ID_ADDR;
            mode = gfx_pro_toplcd_detect_mode(
                ui_tbl, PRO_TOPLCD_UI_WIDGET_SLOTS * PRO_TOPLCD_UI_WIDGET_STRIDE, scene_id);
        }
        if (!skip_render) {
            /* One atomic read prevents mixed digits at a minute rollover. */
            uint32_t word = gfx_pro_tc_display_word ? gfx_pro_tc_display_word() : 0u;
            g_toplcd_telem.tc_hh = (word >> 31) ? (uint8_t)((word >> 24) & 0x7Fu) : 0xFFu;
            g_toplcd_telem.tc_mm = (uint8_t)(word >> 16);
            g_toplcd_telem.tc_ss = (uint8_t)(word >> 8);
            g_toplcd_telem.tc_ff = (uint8_t)word;
            if (mode == PRO_TOPLCD_MODE_LEVEL3_FULL) mode = PRO_TOPLCD_MODE_UNKNOWN;
            uint32_t drawn = gfx_pro_toplcd_render_fb(
                fb, PRO_TOPLCD_FB_BYTES, mode, &g_toplcd_cfg, &g_toplcd_telem);
            if (mode == PRO_TOPLCD_MODE_POWEROFF && drawn != 0u) {
                __atomic_store_n(&g_poweroff_drawn, 1u, __ATOMIC_RELEASE);
            }
        }
    }
    if (!is_non_frame_flush && !skip_render && mode != PRO_TOPLCD_MODE_POWEROFF &&
        gfx_pro_soft_sleep_should_draw_toplcd_badge() != 0) {
        gfx_pro_soft_sleep_stamp_toplcd_badge((uint8_t *)(uintptr_t)PRO_TOPLCD_FB_ADDR);
    }
    {
        typedef int32_t (*dotlcd_flush_fn_t)(uint32_t);
        return ((dotlcd_flush_fn_t)(uintptr_t)PRO_TOPLCD_FLUSH_FN_ADDR)(arg);
    }
#else
    (void)arg;
    return 0;
#endif
}

PRO_TLCD_NO_NEON int32_t gfx_pro_toplcd_poweroff_hook(
    uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t flag, uint32_t cb)
{
#if defined(__arm__)
    uint8_t did_latch = 0u;
    /* Only touch 0xFFFA9000 LCDC1 MMIO in debug-gate builds AND while Rear LCD panel is ON
     * (0x018A4186 == 1), avoiding gated-MMIO hangs during low-battery/soft-sleep cutoffs. */
    uint8_t allow_strip = (uint8_t)(
        ((*(const volatile uint32_t *)(uintptr_t)0x0129D25Cu) & 0xFF000000u) == 0xEA000000u &&
        *(const volatile uint8_t *)(uintptr_t)0x018A4186u == 1u);
    gfx_pro_diag_mark(PRO_DIAG_ST_PWROFF_ENTER, w, h);
    if (allow_strip != 0u) {
        gfx_pro_diag_draw_shutdown_strip(PRO_DIAG_ST_PWROFF_ENTER);
    }
    if (tlcd_ensure_init() &&
        __atomic_load_n(&g_toplcd_cfg.enabled, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_toplcd_cfg.enable_poweroff_screen, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&g_poweroff_latched, 1u, __ATOMIC_RELEASE);
        did_latch = 1u;
    }
    {
        typedef int32_t (*dotlcd_upd_fn_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
        int32_t ret = ((dotlcd_upd_fn_t)(uintptr_t)PRO_TOPLCD_UPDATE_RECT_FN_ADDR)(x, y, w, h, flag, cb);
        if (did_latch && ret != 0) {
            __atomic_store_n(&g_poweroff_latched, 0u, __ATOMIC_RELEASE);
        }
        gfx_pro_diag_mark(PRO_DIAG_ST_PWROFF_EXIT, (uint32_t)ret, 0u);
        /* The rear panel can turn off during the stock top LCD update. */
        if (allow_strip != 0u && *(const volatile uint8_t *)(uintptr_t)0x018A4186u == 1u) {
            gfx_pro_diag_draw_shutdown_strip(PRO_DIAG_ST_PWROFF_EXIT);
        }
        return ret;
    }
#else
    (void)x; (void)y; (void)w; (void)h; (void)flag; (void)cb;
    return 0;
#endif
}

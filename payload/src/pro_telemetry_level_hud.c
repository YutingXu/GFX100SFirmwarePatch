/*
 * GFX100S 2.13 Pro Live-View Telemetry (Battery %, USB-C PD, PWB/BAT Thermal °C)
 * & 3-Axis Electronic Level (Roll + Pitch + Relative Gyro ΔYaw°) OSD Module
 * (`pro_telemetry_level_hud.c`)
 *
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-Os -mfpu=vfpv3-d16 -Wall -Wextra -Werror`):
 *   - 100% pure 32-bit integer / fixed-point math (ZERO VFP/NEON/D16..D31)
 *   - ZERO undefined external symbols (*UND*)
 *   - ZERO 64-bit division (__aeabi_ldivmod)
 *   - ZERO BKUP / flash writes; STRICTLY READ-ONLY on hardware thermal limits
 */

#include "pro_telemetry_level_hud.h"

/* =========================================================================
 * XP4 LCDC1 ABGR8888 Straight-Alpha Pixel Helpers
 *   byte0 = Alpha, byte1 = Blue, byte2 = Green, byte3 = Red
 * ========================================================================= */
static inline uint32_t hud_abgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)a |
           ((uint32_t)b << 8) |
           ((uint32_t)g << 16) |
           ((uint32_t)r << 24);
}

#define COL_WHITE         hud_abgr(248u, 250u, 252u, 255u)
#define COL_DIM_WHITE     hud_abgr(196u, 206u, 218u, 235u)
#define COL_CYAN          hud_abgr( 82u, 228u, 255u, 255u)
#define COL_GREEN_LOCK    hud_abgr( 46u, 236u, 114u, 255u)
#define COL_AMBER_WARN    hud_abgr(255u, 194u,  36u, 255u)
#define COL_RED_LIMIT     hud_abgr(255u,  72u,  64u, 255u)
#define COL_USBC_BOLT     hud_abgr( 64u, 240u, 176u, 255u)
#define COL_PILL_BG       hud_abgr( 10u,  14u,  20u, 172u)
#define COL_PILL_BORDER   hud_abgr(120u, 136u, 156u, 160u)
#define COL_OUTLINE_DARK  hud_abgr(  6u,   8u,  12u, 210u)
#define COL_TICK_MINOR    hud_abgr(168u, 182u, 198u, 205u)

/* =========================================================================
 * Q14 Quarter-Wave Sine Table (0..90 deg inclusive, sin(deg) * 16384)
 * ========================================================================= */
static const uint16_t kSinQ14[91] = {
        0u,   286u,   572u,   857u,  1143u,  1428u,  1713u,  1997u,  2280u,  2563u,
     2845u,  3126u,  3406u,  3686u,  3964u,  4240u,  4516u,  4790u,  5063u,  5334u,
     5604u,  5872u,  6138u,  6402u,  6664u,  6924u,  7182u,  7438u,  7692u,  7943u,
     8192u,  8438u,  8682u,  8923u,  9162u,  9397u,  9630u,  9860u, 10087u, 10311u,
    10531u, 10749u, 10963u, 11174u, 11381u, 11585u, 11786u, 11982u, 12176u, 12365u,
    12551u, 12733u, 12911u, 13085u, 13255u, 13421u, 13583u, 13741u, 13894u, 14044u,
    14189u, 14330u, 14466u, 14598u, 14726u, 14849u, 14968u, 15082u, 15191u, 15296u,
    15396u, 15491u, 15582u, 15668u, 15749u, 15826u, 15897u, 15964u, 16026u, 16083u,
    16135u, 16182u, 16225u, 16262u, 16294u, 16322u, 16344u, 16362u, 16374u, 16382u,
    16384u
};

static int32_t hud_abs32(int32_t v) {
    if (v == (-2147483647 - 1)) return 2147483647;
    return (v < 0) ? -v : v;
}

static int32_t hud_clamp32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Linearly interpolated sin(angle_cdeg) in Q14 (-16384..+16384), 0.01 deg steps */
static int32_t hud_sin_cdeg_q14(int32_t angle_cdeg) {
    /* Reduce to [0, 36000) without UB on INT32_MIN */
    int32_t a = angle_cdeg % 36000;
    if (a < 0) a += 36000;

    int32_t sign = 1;
    if (a >= 18000) {
        a -= 18000;
        sign = -1;
    }
    if (a > 9000) {
        a = 18000 - a;
    }
    uint32_t deg = (uint32_t)a / 100u;
    uint32_t frac = (uint32_t)a - deg * 100u;
    int32_t s0 = (int32_t)kSinQ14[deg];
    int32_t s1 = (deg < 90u) ? (int32_t)kSinQ14[deg + 1u] : s0;
    int32_t val = s0 + (((s1 - s0) * (int32_t)frac + 50) / 100);
    return (sign < 0) ? -val : val;
}

void pro_telem_sincos_cdeg_q14(int32_t angle_cdeg, int32_t *out_sin_q14, int32_t *out_cos_q14) {
    int32_t a = angle_cdeg % 36000;
    if (a < 0) a += 36000;
    if (out_sin_q14) *out_sin_q14 = hud_sin_cdeg_q14(a);
    if (out_cos_q14) *out_cos_q14 = hud_sin_cdeg_q14(a + 9000);
}

/* =========================================================================
 * Compact Row-Major 5x7 Bitmap Font (MSB = leftmost column, bit 4..0)
 * ========================================================================= */
static void hud_glyph_rows(char ch, uint8_t rows[7]) {
    static const uint8_t kDigits[10][7] = {
        {0x0Eu, 0x11u, 0x13u, 0x15u, 0x19u, 0x11u, 0x0Eu}, /* 0 */
        {0x04u, 0x0Cu, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu}, /* 1 */
        {0x0Eu, 0x11u, 0x01u, 0x06u, 0x08u, 0x10u, 0x1Fu}, /* 2 */
        {0x1Eu, 0x01u, 0x01u, 0x0Eu, 0x01u, 0x01u, 0x1Eu}, /* 3 */
        {0x02u, 0x06u, 0x0Au, 0x12u, 0x1Fu, 0x02u, 0x02u}, /* 4 */
        {0x1Fu, 0x10u, 0x1Eu, 0x01u, 0x01u, 0x11u, 0x0Eu}, /* 5 */
        {0x0Eu, 0x10u, 0x1Eu, 0x11u, 0x11u, 0x11u, 0x0Eu}, /* 6 */
        {0x1Fu, 0x01u, 0x02u, 0x04u, 0x08u, 0x08u, 0x08u}, /* 7 */
        {0x0Eu, 0x11u, 0x11u, 0x0Eu, 0x11u, 0x11u, 0x0Eu}, /* 8 */
        {0x0Eu, 0x11u, 0x11u, 0x0Fu, 0x01u, 0x01u, 0x0Eu}  /* 9 */
    };
    static const uint8_t kUpper[26][7] = {
        {0x0Eu, 0x11u, 0x11u, 0x1Fu, 0x11u, 0x11u, 0x11u}, /* A */
        {0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x11u, 0x11u, 0x1Eu}, /* B */
        {0x0Eu, 0x11u, 0x10u, 0x10u, 0x10u, 0x11u, 0x0Eu}, /* C */
        {0x1Cu, 0x12u, 0x11u, 0x11u, 0x11u, 0x12u, 0x1Cu}, /* D */
        {0x1Fu, 0x10u, 0x10u, 0x1Eu, 0x10u, 0x10u, 0x1Fu}, /* E */
        {0x1Fu, 0x10u, 0x10u, 0x1Eu, 0x10u, 0x10u, 0x10u}, /* F */
        {0x0Eu, 0x11u, 0x10u, 0x17u, 0x11u, 0x11u, 0x0Fu}, /* G */
        {0x11u, 0x11u, 0x11u, 0x1Fu, 0x11u, 0x11u, 0x11u}, /* H */
        {0x0Eu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu}, /* I */
        {0x07u, 0x02u, 0x02u, 0x02u, 0x12u, 0x12u, 0x0Cu}, /* J */
        {0x11u, 0x12u, 0x14u, 0x18u, 0x14u, 0x12u, 0x11u}, /* K */
        {0x10u, 0x10u, 0x10u, 0x10u, 0x10u, 0x10u, 0x1Fu}, /* L */
        {0x11u, 0x1Bu, 0x15u, 0x15u, 0x11u, 0x11u, 0x11u}, /* M */
        {0x11u, 0x19u, 0x15u, 0x13u, 0x11u, 0x11u, 0x11u}, /* N */
        {0x0Eu, 0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Eu}, /* O */
        {0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x10u, 0x10u, 0x10u}, /* P */
        {0x0Eu, 0x11u, 0x11u, 0x11u, 0x15u, 0x12u, 0x0Du}, /* Q */
        {0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x14u, 0x12u, 0x11u}, /* R */
        {0x0Fu, 0x10u, 0x10u, 0x0Eu, 0x01u, 0x01u, 0x1Eu}, /* S */
        {0x1Fu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u}, /* T */
        {0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Eu}, /* U */
        {0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Au, 0x04u}, /* V */
        {0x11u, 0x11u, 0x11u, 0x15u, 0x15u, 0x1Bu, 0x11u}, /* W */
        {0x11u, 0x11u, 0x0Au, 0x04u, 0x0Au, 0x11u, 0x11u}, /* X */
        {0x11u, 0x11u, 0x0Au, 0x04u, 0x04u, 0x04u, 0x04u}, /* Y */
        {0x1Fu, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x1Fu}  /* Z */
    };
    const uint8_t *src = (const uint8_t *)0;
    uint8_t custom[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};

    if (ch >= '0' && ch <= '9') {
        src = kDigits[(unsigned)(ch - '0')];
    } else if (ch >= 'A' && ch <= 'Z') {
        src = kUpper[(unsigned)(ch - 'A')];
    } else if (ch >= 'a' && ch <= 'z') {
        src = kUpper[(unsigned)(ch - 'a')];
    } else {
        static const char kSymCh[9] = { '%', '+', '-', '.', '!', '^', '~', '*', ':' };
        static const uint8_t kSymRows[9][7] = {
            {0x19u, 0x19u, 0x02u, 0x04u, 0x08u, 0x13u, 0x13u}, /* % */
            {0x00u, 0x04u, 0x04u, 0x1Fu, 0x04u, 0x04u, 0x00u}, /* + */
            {0x00u, 0x00u, 0x00u, 0x1Fu, 0x00u, 0x00u, 0x00u}, /* - */
            {0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x0Cu, 0x0Cu}, /* . */
            {0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x00u, 0x04u}, /* ! */
            {0x06u, 0x09u, 0x09u, 0x06u, 0x00u, 0x00u, 0x00u}, /* ^ deg */
            {0x04u, 0x04u, 0x0Au, 0x0Au, 0x11u, 0x11u, 0x1Fu}, /* ~ delta */
            {0x06u, 0x0Cu, 0x1Eu, 0x0Fu, 0x06u, 0x0Cu, 0x18u}, /* * bolt */
            {0x00u, 0x04u, 0x04u, 0x00u, 0x04u, 0x04u, 0x00u}, /* : */
        };
        src = custom;
        for (uint32_t k = 0u; k < 9u; k++) {
            if (ch == kSymCh[k]) { src = kSymRows[k]; break; }
        }
    }

    for (uint32_t i = 0u; i < 7u; i++) {
        rows[i] = src[i];
    }
}

/* =========================================================================
 * Bounded ABGR8888 Drawing Primitives
 * ========================================================================= */
typedef struct {
    const ProOsdCanvas *cv;
    uint32_t            px_written;
} HudDrawCtx;

static __attribute__((noinline)) void hud_put_px(HudDrawCtx *ctx, int32_t x, int32_t y, uint32_t abgr_px) {
    if (x < 0 || y < 0) return;
    if ((uint32_t)x >= ctx->cv->width || (uint32_t)y >= ctx->cv->height) return;
    ctx->cv->fb[(uint32_t)y * ctx->cv->stride_px + (uint32_t)x] = abgr_px;
    ctx->px_written++;
}

static __attribute__((noinline)) void hud_fill_rect(HudDrawCtx *ctx, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t col) {
    if (w <= 0 || h <= 0) return;
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t x1 = x + w;
    int32_t y1 = y + h;
    if (x1 > (int32_t)ctx->cv->width)  x1 = (int32_t)ctx->cv->width;
    if (y1 > (int32_t)ctx->cv->height) y1 = (int32_t)ctx->cv->height;
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t stride = ctx->cv->stride_px;
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = &ctx->cv->fb[(uint32_t)py * stride + (uint32_t)x0];
        int32_t n = x1 - x0;
        for (int32_t i = 0; i < n; i++) {
            row[i] = col;
        }
        ctx->px_written += (uint32_t)n;
    }
}

/* Rounded-corner pill (1px clipped corners for clean Fuji-native aesthetic) */
static __attribute__((noinline)) void hud_draw_pill(HudDrawCtx *ctx, int32_t x, int32_t y, int32_t w, int32_t h,
                          uint32_t bg, uint32_t border) {
    if (w < 6 || h < 6) return;
    hud_fill_rect(ctx, x + 2, y + 1, w - 4, h - 2, bg);
    hud_fill_rect(ctx, x + 1, y + 2, w - 2, h - 4, bg);
    /* Crisp 1px border (skipping 4 corner pixels) */
    hud_fill_rect(ctx, x + 2, y, w - 4, 1, border);
    hud_fill_rect(ctx, x + 2, y + h - 1, w - 4, 1, border);
    hud_fill_rect(ctx, x, y + 2, 1, h - 4, border);
    hud_fill_rect(ctx, x + w - 1, y + 2, 1, h - 4, border);
    hud_put_px(ctx, x + 1, y + 1, border);
    hud_put_px(ctx, x + w - 2, y + 1, border);
    hud_put_px(ctx, x + 1, y + h - 2, border);
    hud_put_px(ctx, x + w - 2, y + h - 2, border);
}

/* Draw string with 1px dark drop shadow at integer scale (1 or 2) */
static __attribute__((noinline)) int32_t hud_draw_text(HudDrawCtx *ctx, int32_t x, int32_t y,
                             const char *s, uint32_t col, int32_t scale, uint8_t shadow) {
    if (!s || scale < 1) return 0;
    int32_t cx = x;
    while (*s) {
        uint8_t rows[7];
        hud_glyph_rows(*s, rows);
        if (shadow) {
            for (int32_t r = 0; r < 7; r++) {
                uint8_t bits = rows[r];
                for (int32_t c = 0; c < 5; c++) {
                    if (bits & (uint8_t)(1u << (4 - c))) {
                        hud_fill_rect(ctx, cx + c * scale + 1, y + r * scale + 1,
                                      scale, scale, COL_OUTLINE_DARK);
                    }
                }
            }
        }
        for (int32_t r = 0; r < 7; r++) {
            uint8_t bits = rows[r];
            for (int32_t c = 0; c < 5; c++) {
                if (bits & (uint8_t)(1u << (4 - c))) {
                    hud_fill_rect(ctx, cx + c * scale, y + r * scale, scale, scale, col);
                }
            }
        }
        cx += 6 * scale;
        s++;
    }
    return cx - x;
}

/* Bresenham 2px-thick line with dark outline halo (clipped strictly to *clip rect) */
static __attribute__((noinline)) void hud_draw_line_clipped(HudDrawCtx *ctx,
                                  int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                                  uint32_t col, int32_t thick, uint8_t halo,
                                  const ProHudDirtyRect *clip) {
    int32_t cx0 = (int32_t)clip->x;
    int32_t cy0 = (int32_t)clip->y;
    int32_t cx1 = cx0 + (int32_t)clip->w;
    int32_t cy1 = cy0 + (int32_t)clip->h;
    int32_t dx = hud_abs32(x1 - x0);
    int32_t dy = hud_abs32(y1 - y0);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx - dy;

    /* Pass 0: dark halo; Pass 1: foreground stroke */
    int32_t start_pass = halo ? 0 : 1;
    for (int32_t pass = start_pass; pass <= 1; pass++) {
        int32_t px = x0;
        int32_t py = y0;
        int32_t e = err;
        uint32_t draw_col = (pass == 0) ? COL_OUTLINE_DARK : col;
        int32_t pad = (pass == 0) ? 1 : 0;
        for (int32_t steps = 0; steps < 512; steps++) {
            for (int32_t oy = -pad; oy < thick + pad; oy++) {
                int32_t yy = py + oy;
                if (yy < cy0 || yy >= cy1) continue;
                for (int32_t ox = -pad; ox < thick + pad; ox++) {
                    int32_t xx = px + ox;
                    if (xx >= cx0 && xx < cx1) {
                        hud_put_px(ctx, xx, yy, draw_col);
                    }
                }
            }
            if (px == x1 && py == y1) break;
            int32_t e2 = e * 2;
            if (e2 > -dy) { e -= dy; px += sx; }
            if (e2 <  dx) { e += dx; py += sy; }
        }
    }
}

/* Integer formatting helpers (zero snprintf / libc dependency!) */
static __attribute__((noinline)) char *fmt_u32(char *p, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    if (v == 0u) {
        *p++ = '0';
        return p;
    }
    while (v > 0u && n < 11u) {
        uint32_t q = v / 10u;
        tmp[n++] = (char)('0' + (v - q * 10u));
        v = q;
    }
    while (n > 0u) {
        *p++ = tmp[--n];
    }
    return p;
}

/* Format signed tenths-of-degree (e.g. "+12.4^" or "-0.5^"); INT32_MIN-safe */
static __attribute__((noinline)) char *fmt_signed_deg10(char *p, int32_t deg10, uint8_t force_plus) {
    uint32_t u = (uint32_t)hud_abs32(deg10);
    if (deg10 < 0) {
        *p++ = '-';
    } else if (force_plus) {
        *p++ = '+';
    }
    uint32_t whole = u / 10u;
    uint32_t frac = u - whole * 10u;
    p = fmt_u32(p, whole);
    *p++ = '.';
    *p++ = (char)('0' + frac);
    *p++ = '^';
    *p = '\0';
    return p;
}

/* =========================================================================
 * State, Classification & 3-Axis IMU / Relative Gyro Yaw Integrator
 * ========================================================================= */

void pro_telem_level_init(ProLevel3AxisState *st) {
    if (!st) return;
    st->roll_cdeg          = 0;
    st->pitch_cdeg         = 0;
    st->yaw_rel_mdeg       = 0;
    st->yaw_bias_mdps      = 0;
    st->prev_yaw_rate_mdps = 0;
    st->stationary_ms      = 0u;
    st->update_count       = 0u;
    st->roll_locked        = 1u;
    st->pitch_locked       = 1u;
    st->yaw_zeroed_lock    = 1u;
    st->valid_mask         = 0u;
}

void pro_telem_level_zero_yaw(ProLevel3AxisState *st) {
    if (!st) return;
    st->yaw_rel_mdeg    = 0;
    st->yaw_zeroed_lock = 1u;
}

uint32_t pro_telem_level_update(ProLevel3AxisState *st, const ProImuSample *sample) {
    if (!st || !sample) return 0u;

    /* 1. Roll & Pitch from TSK_LEVELSENS (clamped safely to [-180.00, +180.00] / [-90.00, +90.00]) */
    if (sample->accel_valid) {
        int32_t r = hud_clamp32(sample->roll_cdeg, -18000, 18000);
        int32_t p = hud_clamp32(sample->pitch_cdeg, -9000, 9000);
        if ((st->valid_mask & 1u) == 0u) {
            st->roll_cdeg  = r;
            st->pitch_cdeg = p;
        } else {
            /* Gentle 1/2 IIR smoothing (zero float, fast 60 Hz settle, suppresses 1-LSB jitter) */
            st->roll_cdeg  = (st->roll_cdeg  + r) / 2;
            st->pitch_cdeg = (st->pitch_cdeg + p) / 2;
        }
        st->roll_locked  = (hud_abs32(st->roll_cdeg)  <= PRO_LEVEL_LOCK_CDEG) ? 1u : 0u;
        st->pitch_locked = (hud_abs32(st->pitch_cdeg) <= PRO_LEVEL_LOCK_CDEG) ? 1u : 0u;
        st->valid_mask  |= 1u;
    }

    /* 2. Relative Z-Axis Gyro Panning ΔYaw° (physically truthful; no magnetometer IC on GFX100S) */
    if (sample->gyro_valid) {
        uint32_t dt = sample->dt_ms;
        if (dt > 250u) dt = 250u;
        if (dt > 0u) {
            /* Clamp rate to +/-500 deg/s (+/-500000 mdps) to prevent overflow in rate*dt */
            int32_t raw_rate = hud_clamp32(sample->yaw_rate_mdps, -500000, 500000);
            int32_t corr = raw_rate - st->yaw_bias_mdps;

            /* Stationary deadband (+/-0.35 deg/s = 350 mdps): suppress drift & slowly track bias */
            if (hud_abs32(corr) < 350) {
                st->stationary_ms += dt;
                if (st->stationary_ms >= 300u) {
                    /* Leaky integer bias update: bias += (raw_rate - bias) / 16 */
                    int32_t delta_b = (raw_rate - st->yaw_bias_mdps) / 16;
                    if (delta_b == 0 && raw_rate != st->yaw_bias_mdps) {
                        delta_b = (raw_rate > st->yaw_bias_mdps) ? 1 : -1;
                    }
                    st->yaw_bias_mdps = hud_clamp32(st->yaw_bias_mdps + delta_b, -5000, 5000);
                }
                corr = 0;
            } else {
                st->stationary_ms = 0u;
            }

            /* Trapezoidal integration: d_mdeg = ((prev + corr) / 2) * dt_ms / 1000
             * Max |avg_rate| <= 500000, dt <= 250 -> |avg_rate * dt| <= 125,000,000 (fits int32_t!) */
            int32_t avg_rate = (st->prev_yaw_rate_mdps + corr) / 2;
            int32_t prod = avg_rate * (int32_t)dt;
            int32_t d_mdeg = (prod >= 0) ? ((prod + 500) / 1000) : ((prod - 500) / 1000);

            st->yaw_rel_mdeg += d_mdeg;
            /* Wrap cleanly into (-180000, +180000] millidegrees */
            while (st->yaw_rel_mdeg >  180000) st->yaw_rel_mdeg -= 360000;
            while (st->yaw_rel_mdeg <= -180000) st->yaw_rel_mdeg += 360000;

            st->prev_yaw_rate_mdps = corr;
            st->yaw_zeroed_lock = (hud_abs32(st->yaw_rel_mdeg) <= (PRO_LEVEL_LOCK_CDEG * 10)) ? 1u : 0u;
            st->valid_mask |= 2u;
        }
    }

    st->update_count++;
    return 1u;
}

uint8_t pro_telem_classify_pwb_temp(int16_t temp_c, uint8_t hw_warn_flag) {
    if (hw_warn_flag >= 2u || temp_c >= PRO_PWB_LIMIT_C) return PRO_THERM_LIMIT;
    if (hw_warn_flag >= 1u || temp_c >= PRO_PWB_WARN_C)  return PRO_THERM_WARM;
    return PRO_THERM_NORMAL;
}

uint8_t pro_telem_classify_bat_temp(int16_t temp_c, uint8_t hw_warn_flag) {
    if (hw_warn_flag >= 2u || temp_c >= PRO_BAT_LIMIT_C) return PRO_THERM_LIMIT;
    if (hw_warn_flag >= 1u || temp_c >= PRO_BAT_WARN_C)  return PRO_THERM_WARM;
    return PRO_THERM_NORMAL;
}

uint8_t pro_telem_classify_power_source(const ProPowerThermalSample *pwr) {
    if (!pwr) return 0u;
    if (pwr->usbc_pd_power) return 2u; /* USB-C PD external power */
    if (pwr->dc_coupler || pwr->batt_sts == PRO_BATT_STS_AC) return 3u; /* DC coupler / AC */
    if (pwr->usbc_charging) return 1u; /* USB-C charging battery */
    return 0u; /* Internal NP-W235 battery */
}

/* =========================================================================
 * Live GFX100S 2.13 RAM Readers (ARM Target ONLY — Strict Read-Only!)
 * ========================================================================= */
void pro_telem_read_fw_power_thermal(ProPowerThermalSample *out,
                                     int16_t pwb_temp_c_override,
                                     uint8_t pwb_temp_valid) {
    if (!out) return;
#if defined(__arm__) && !defined(PRO_HOST_TEST)
    uint8_t batt_present = *(const volatile uint8_t *)PRO_FW_BATT_PRESENT_ADDR;
    uint8_t gv           = *(const volatile uint8_t *)PRO_FW_BATT_GAUGE_VALID_ADDR;
    uint32_t raw_soc     = *(const volatile uint32_t *)PRO_FW_BATT_SOC_PCT_ADDR;
    out->gauge_valid     = (gv == 1u && batt_present != 0u && raw_soc <= 100u) ? 1u : 0u;
    out->usbc_charging   = *(const volatile uint8_t *)PRO_FW_USBC_CHG_ACTIVE_ADDR;
    out->usbc_pd_power   = *(const volatile uint8_t *)PRO_FW_USBC_PD_PWR_ADDR;
    out->soc_pct         = (raw_soc <= 100u) ? (uint8_t)raw_soc : 255u;
    /* Vertical-grip active battery slot (0=body, 1=grip, stride 16 @ 0x0121555c) + early-boot AC=10 guard */
    uint8_t slot         = *(const volatile uint8_t *)(PRO_FW_BATT_CTRL_BASE + 0x51u);
    uint32_t slot_off    = (slot <= 1u) ? ((uint32_t)slot << 4) : 0u;
    uint8_t raw_sts      = *(const volatile uint8_t *)(PRO_FW_BATT_STS_ADDR + slot_off);
    out->batt_sts        = (raw_sts == PRO_BATT_STS_AC && !(gv == 1u && out->usbc_pd_power != 0u))
                               ? PRO_BATT_STS_UNKNOWN : raw_sts;
    out->bat_hw_warn     = *(const volatile uint8_t *)(PRO_FW_BATT_THERM_STS_ADDR + slot_off);
    out->bat_temp_valid  = (batt_present != 0u &&
                            *(const volatile uint8_t *)PRO_FW_BATT_THERM_VALID_ADDR != 0u) ? 1u : 0u;
    out->bat_temp_c      = *(const volatile int16_t *)PRO_FW_BATT_THERM_C_S16_ADDR;
    out->vbat_adc        = *(const volatile uint16_t *)PRO_FW_BATT_VBAT_ADC_ADDR;

    uint16_t ac_thr = PRO_FW_CFG_AC_THRESHOLD_DEFAULT;
    uint32_t cfg_base = *(const volatile uint32_t *)PRO_FW_CFGDATA_PTR_ADDR;
    if (cfg_base >= 0x01000000u && cfg_base < 0x10000000u) {
        uint16_t v = (uint16_t)(*(const volatile uint8_t *)(cfg_base + PRO_FW_CFG_AC_THRESHOLD_OFF)) |
                     ((uint16_t)(*(const volatile uint8_t *)(cfg_base + PRO_FW_CFG_AC_THRESHOLD_OFF + 1u)) << 8);
        if (v > 0u) ac_thr = v;
    }
    out->dc_coupler = (out->vbat_adc >= ac_thr) ? 1u : 0u;

    uint32_t warn_ptr = *(const volatile uint32_t *)PRO_FW_THERM_WARN_PTR_ADDR;
    if (warn_ptr >= 0x01000000u && warn_ptr < 0x05000000u) {
        out->pwb_hw_warn = *(const volatile uint8_t *)(warn_ptr + 0x6A7u);
        uint8_t bw = *(const volatile uint8_t *)(warn_ptr + 0x6B1u);
        if (bw > out->bat_hw_warn) out->bat_hw_warn = bw;
    } else {
        out->pwb_hw_warn = 0u;
    }
    out->pwb_temp_c     = pwb_temp_c_override;
    out->pwb_temp_valid = pwb_temp_valid;
#else
    out->soc_pct        = 0u;
    out->batt_sts       = PRO_BATT_STS_UNKNOWN;
    out->gauge_valid    = 0u;
    out->usbc_pd_power  = 0u;
    out->usbc_charging  = 0u;
    out->dc_coupler     = 0u;
    out->pwb_hw_warn    = 0u;
    out->bat_hw_warn    = 0u;
    out->pwb_temp_c     = pwb_temp_c_override;
    out->bat_temp_c     = 0;
    out->pwb_temp_valid = pwb_temp_valid;
    out->bat_temp_valid = 0u;
    out->vbat_adc       = 0u;
#endif
}

void pro_telem_read_fw_level_sample(ProImuSample *out,
                                    int32_t biscom_yaw_rate_mdps,
                                    uint32_t dt_ms,
                                    uint8_t gyro_valid) {
    if (!out) return;
#if defined(__arm__) && !defined(PRO_HOST_TEST)
    /* Stock TSK_LEVELSENS stores 0.1 deg decidegrees (0..3599; 0x01217EF8 / 0x012180B0), -1 = invalid */
    int32_t raw_r = *(const volatile int32_t *)PRO_FW_LEVEL_ROLL_CDEG_ADDR;
    int32_t raw_p = *(const volatile int32_t *)PRO_FW_LEVEL_PITCH_CDEG_ADDR;
    out->orientation = *(const volatile uint8_t *)PRO_FW_LEVEL_ORIENT_ADDR;
    if (raw_r == -1 || raw_p == -1 || raw_r < -1800 || raw_r > 3600 || raw_p < -1800 || raw_p > 3600) {
        out->roll_cdeg   = 0;
        out->pitch_cdeg  = 0;
        out->accel_valid = 0u;
    } else {
        /* Wrap [0..3599] decidegrees into [-1800..+1800], then convert to centidegrees (* 10) */
        if (raw_r > 1800) raw_r -= 3600;
        if (raw_p > 1800) raw_p -= 3600;
        out->roll_cdeg   = hud_clamp32(raw_r * 10, -18000, 18000);
        out->pitch_cdeg  = hud_clamp32(raw_p * 10, -9000, 9000);
        out->accel_valid = 1u;
    }
#else
    out->roll_cdeg   = 0;
    out->pitch_cdeg  = 0;
    out->accel_valid = 0u;
    out->orientation = 0u;
#endif
    out->yaw_rate_mdps = biscom_yaw_rate_mdps;
    out->dt_ms         = dt_ms;
    out->gyro_valid    = gyro_valid;
    out->reserved      = 0u;
}

/* Resolve HUD zone rects: exact stock-verified positions on 1024x768/864 Rear LCD,
 * centered/right-bottom-anchored on larger EVF (1280x960+) & HDMI canvases. */
__attribute__((noinline))
uint32_t pro_telem_get_zone_rect(uint32_t zone_idx, uint32_t canvas_w, uint32_t canvas_h,
                                 ProHudDirtyRect *out_rect) {
    static const uint16_t kBase[4][4] = {
        { PRO_HUD_ZONE_BATT_X,  PRO_HUD_ZONE_BATT_Y,  PRO_HUD_ZONE_BATT_W,  PRO_HUD_ZONE_BATT_H  },
        { PRO_HUD_ZONE_THERM_X, PRO_HUD_ZONE_THERM_Y, PRO_HUD_ZONE_THERM_W, PRO_HUD_ZONE_THERM_H },
        { PRO_HUD_ZONE_LEVEL_X, PRO_HUD_ZONE_LEVEL_Y, PRO_HUD_ZONE_LEVEL_W, PRO_HUD_ZONE_LEVEL_H },
        { PRO_HUD_ZONE_YAW_X,   PRO_HUD_ZONE_YAW_Y,   PRO_HUD_ZONE_YAW_W,   PRO_HUD_ZONE_YAW_H   },
    };
    if (!out_rect || zone_idx >= 4u) return 0u;
    uint32_t w = kBase[zone_idx][2];
    uint32_t h = kBase[zone_idx][3];
    uint32_t x = kBase[zone_idx][0];
    uint32_t y = kBase[zone_idx][1];
    if (canvas_w > 1024u || canvas_h > 864u) {
        if (zone_idx < 2u) {
            x = canvas_w - (1024u - x);
            y = canvas_h - (768u - y);
        } else {
            uint32_t cy = canvas_h >> 1;
            x = (canvas_w >> 1) - (w >> 1);
            y = (zone_idx == 2u) ? (cy - (h >> 1)) : ((cy > 236u) ? (cy - 236u) : 48u);
        }
    }
    out_rect->x = (uint16_t)x;
    out_rect->y = (uint16_t)y;
    out_rect->w = (uint16_t)w;
    out_rect->h = (uint16_t)h;
    return 1u;
}

/* =========================================================================
 * Widget 1: Battery % + USB-C PD/Charging Badge (Zone A)
 * ========================================================================= */
static void hud_render_battery_zone(HudDrawCtx *ctx, const ProPowerThermalSample *pwr,
                                    uint8_t pwr_src, const ProHudDirtyRect *zr) {
    const int32_t zx = (int32_t)zr->x;
    const int32_t zy = (int32_t)zr->y;
    const int32_t zw = (int32_t)zr->w;
    const int32_t zh = (int32_t)zr->h;

    uint32_t border_col = COL_PILL_BORDER;
    uint32_t text_col   = COL_WHITE;
    uint8_t  soc        = (pwr && pwr->soc_pct <= 100u) ? pwr->soc_pct : 0u;

    if (pwr_src == 2u) {
        /* USB-C PD external power */
        text_col   = COL_USBC_BOLT;
        border_col = COL_USBC_BOLT;
    } else if (pwr_src == 1u) {
        /* USB-C actively charging */
        text_col   = COL_USBC_BOLT;
        border_col = COL_USBC_BOLT;
    } else if (pwr && pwr->gauge_valid) {
        if (soc <= 10u) {
            text_col   = COL_RED_LIMIT;
            border_col = COL_RED_LIMIT;
        } else if (soc <= 20u) {
            text_col   = COL_AMBER_WARN;
            border_col = COL_AMBER_WARN;
        }
    }

    hud_draw_pill(ctx, zx, zy, zw, zh, COL_PILL_BG, border_col);

    char buf[10];
    char *p = buf;
    uint8_t soc_ok = (pwr && pwr->gauge_valid && pwr->soc_pct <= 100u) ? 1u : 0u;
    if (pwr_src == 2u || pwr_src == 1u) {
        /* Crisp lightning bolt + percentage (e.g. "*78%" or "*PD") */
        *p++ = '*';
        if (soc_ok) {
            p = fmt_u32(p, soc);
            *p++ = '%';
        } else {
            *p++ = 'P';
            *p++ = 'D';
        }
        *p = '\0';
    } else if (soc_ok) {
        p = fmt_u32(p, soc);
        *p++ = '%';
        *p = '\0';
    } else if (pwr_src == 3u) {
        buf[0] = 'A'; buf[1] = 'C'; buf[2] = '\0';
    } else {
        buf[0] = '-'; buf[1] = '-'; buf[2] = '%'; buf[3] = '\0';
    }

    /* Count chars to center horizontally inside 88x38 pill */
    int32_t len = 0;
    while (buf[len]) len++;
    int32_t scale = (len <= 4) ? 2 : 1;
    int32_t tw = len * (6 * scale) - scale;
    int32_t th = 7 * scale;
    int32_t tx = zx + (zw - tw) / 2;
    int32_t ty = zy + (zh - th) / 2;

    hud_draw_text(ctx, tx, ty, buf, text_col, scale, 1u);
}

/* =========================================================================
 * Widget 2: Live PWB & Battery Thermal °C (Zone B: 842,634 174x32)
 *   Strictly above Movie 16:9 line (y=670), below Histogram (y2=623),
 *   strictly right of AF/MF Distance Scale (x2=831).
 * ========================================================================= */
static uint32_t hud_therm_color(uint8_t sev) {
    if (sev >= PRO_THERM_LIMIT) return COL_RED_LIMIT;
    if (sev == PRO_THERM_WARM)  return COL_AMBER_WARN;
    return COL_WHITE;
}

static __attribute__((noinline)) void fmt_temp_label(char *buf, char c0, char c1, char c2,
                                                     uint8_t valid, int16_t temp_c, uint8_t sev) {
    char *p = buf;
    *p++ = c0; *p++ = c1; *p++ = c2; *p++ = ' ';
    if (valid) {
        int32_t t = hud_clamp32((int32_t)temp_c, -40, 125);
        if (t < 0) { *p++ = '-'; t = -t; }
        p = fmt_u32(p, (uint32_t)t);
        *p++ = '^'; *p++ = 'C';
        if (sev >= PRO_THERM_LIMIT) *p++ = '!';
    } else {
        *p++ = '-'; *p++ = '-'; *p++ = '^'; *p++ = 'C';
    }
    *p = '\0';
}

static void hud_render_thermal_zone(HudDrawCtx *ctx, const ProPowerThermalSample *pwr,
                                    uint8_t pwb_sev, uint8_t bat_sev,
                                    const ProHudDirtyRect *zr) {
    const int32_t zx = (int32_t)zr->x;
    const int32_t zy = (int32_t)zr->y;
    const int32_t zw = (int32_t)zr->w;
    const int32_t zh = (int32_t)zr->h;

    uint8_t max_sev = (pwb_sev > bat_sev) ? pwb_sev : bat_sev;
    uint32_t border_col = (max_sev == PRO_THERM_NORMAL) ? COL_PILL_BORDER : hud_therm_color(max_sev);

    hud_draw_pill(ctx, zx, zy, zw, zh, COL_PILL_BG, border_col);
    /* Clean center divider separating PWB (left 87px) & BAT (right 87px) */
    hud_fill_rect(ctx, zx + 87, zy + 5, 1, zh - 10, COL_PILL_BORDER);

    char pwb_buf[14], bat_buf[14];
    fmt_temp_label(pwb_buf, 'P', 'W', 'B', pwr ? pwr->pwb_temp_valid : 0u, pwr ? pwr->pwb_temp_c : 0, pwb_sev);
    fmt_temp_label(bat_buf, 'B', 'A', 'T', pwr ? pwr->bat_temp_valid : 0u, pwr ? pwr->bat_temp_c : 0, bat_sev);

    /* Compact 1x crisp Fuji labels vertically centered inside 32px pill */
    hud_draw_text(ctx, zx + 7,  zy + 12, pwb_buf, hud_therm_color(pwb_sev), 1, 1u);
    hud_draw_text(ctx, zx + 94, zy + 12, bat_buf, hud_therm_color(bat_sev), 1, 1u);
}

/* =========================================================================
 * Widget 3: Pro 2-Axis Roll + Pitch Electronic Level (Zone L)
 *   - Leaves center AF box unobstructed!
 *   - Green lock on |roll| <= 0.50 deg and/or |pitch| <= 0.50 deg.
 * ========================================================================= */
static __attribute__((noinline)) void hud_render_roll_pitch_level(HudDrawCtx *ctx, const ProLevel3AxisState *lvl,
                                        const ProHudDirtyRect *zr) {
    const int32_t cx  = (int32_t)zr->x + (int32_t)(zr->w / 2u);
    const int32_t cy  = (int32_t)zr->y + (int32_t)(zr->h / 2u);

    int32_t roll_cdeg  = (lvl && (lvl->valid_mask & 1u)) ? hud_clamp32(lvl->roll_cdeg, -18000, 18000) : 0;
    int32_t pitch_cdeg = (lvl && (lvl->valid_mask & 1u)) ? hud_clamp32(lvl->pitch_cdeg, -9000, 9000) : 0;
    uint8_t r_lock     = (lvl && (lvl->valid_mask & 1u)) ? lvl->roll_locked  : 0u;
    uint8_t p_lock     = (lvl && (lvl->valid_mask & 1u)) ? lvl->pitch_locked : 0u;

    uint32_t roll_col  = r_lock ? COL_GREEN_LOCK : COL_WHITE;
    uint32_t pitch_col = p_lock ? COL_GREEN_LOCK : COL_CYAN;

    /* 1. Static left & right horizon reference brackets & vertical end-ticks at cy */
    for (int32_t s = -1; s <= 1; s += 2) {
        int32_t ox = cx + s * 190;
        hud_draw_line_clipped(ctx, ox, cy, cx + s * 154, cy, COL_DIM_WHITE, 2, 1u, zr);
        hud_draw_line_clipped(ctx, ox, cy - 6, ox, cy + 6, COL_DIM_WHITE, 2, 1u, zr);
    }

    /* 2. Rotating Roll Horizon Wings (radius 78..148 px — clears AF box center!) */
    int32_t sin_q14 = 0, cos_q14 = 16384;
    /* Tilt horizon line opposite to camera roll */
    pro_telem_sincos_cdeg_q14(-roll_cdeg, &sin_q14, &cos_q14);

    const int32_t r_in  = 78;
    const int32_t r_out = 148;
    int32_t lx0 = cx - ((r_out * cos_q14) >> 14);
    int32_t ly0 = cy - ((r_out * sin_q14) >> 14);
    int32_t lx1 = cx - ((r_in  * cos_q14) >> 14);
    int32_t ly1 = cy - ((r_in  * sin_q14) >> 14);

    int32_t rx0 = cx + ((r_in  * cos_q14) >> 14);
    int32_t ry0 = cy + ((r_in  * sin_q14) >> 14);
    int32_t rx1 = cx + ((r_out * cos_q14) >> 14);
    int32_t ry1 = cy + ((r_out * sin_q14) >> 14);

    hud_draw_line_clipped(ctx, lx0, ly0, lx1, ly1, roll_col, 2, 1u, zr);
    hud_draw_line_clipped(ctx, rx0, ry0, rx1, ry1, roll_col, 2, 1u, zr);

    /* 3. Vertical Pitch Scale & Moving Pitch Pip (flanking AF box at cx-76 and cx+76) */
    const int32_t p_left_x  = cx - 76;
    const int32_t p_right_x = cx + 76;
    /* Scale ticks at 0 deg (cy), +/-10 deg (+/-20 px), +/-20 deg (+/-40 px) */
    for (int32_t dy = -40; dy <= 40; dy += 20) {
        int32_t tw = (dy == 0) ? 10 : 6;
        uint32_t tc = (dy == 0) ? (p_lock ? COL_GREEN_LOCK : COL_WHITE) : COL_TICK_MINOR;
        hud_draw_line_clipped(ctx, p_left_x - tw,  cy + dy, p_left_x,  cy + dy, tc, 1, 1u, zr);
        hud_draw_line_clipped(ctx, p_right_x,      cy + dy, p_right_x + tw, cy + dy, tc, 1, 1u, zr);
    }

    /* Pitch pip displaced vertically: 2 px per degree, clamped to +/-54 px (+/-27 deg) */
    int32_t pitch_px = hud_clamp32((pitch_cdeg * 2) / 100, -54, 54);
    int32_t py_pip = cy - pitch_px;
    hud_draw_line_clipped(ctx, p_left_x - 14, py_pip, p_left_x - 2, py_pip, pitch_col, 2, 1u, zr);
    hud_draw_line_clipped(ctx, p_right_x + 2, py_pip, p_right_x + 14, py_pip, pitch_col, 2, 1u, zr);

    /* 4. Compact Numeric Roll & Pitch Pill below AF Box (cx-90..cx+90, cy+72..cy+96) */
    hud_draw_pill(ctx, cx - 90, cy + 72, 180, 24, COL_PILL_BG,
                  (r_lock && p_lock) ? COL_GREEN_LOCK : COL_PILL_BORDER);

    char rbuf[16];
    rbuf[0] = 'R'; rbuf[1] = ' ';
    fmt_signed_deg10(&rbuf[2], roll_cdeg / 10, 1u);

    char pbuf[16];
    pbuf[0] = 'P'; pbuf[1] = ' ';
    fmt_signed_deg10(&pbuf[2], pitch_cdeg / 10, 1u);

    hud_draw_text(ctx, cx - 78, cy + 80, rbuf, roll_col,  1, 1u);
    hud_draw_text(ctx, cx + 6,  cy + 80, pbuf, pitch_col, 1, 1u);
}

/* =========================================================================
 * Widget 4: Relative Gyro ΔYaw° Panning Arc (Zone Y)
 *   - Sliding degree tape (3 px/deg, +/-45 deg visible window around current ΔYaw)
 *   - 1-press Zero lock indicator (Green within +/-0.5 deg of zeroed reference)
 * ========================================================================= */
static __attribute__((noinline)) void hud_render_yaw_pan_arc(HudDrawCtx *ctx, const ProLevel3AxisState *lvl,
                                   const ProHudDirtyRect *zr) {
    const int32_t zx = (int32_t)zr->x;
    const int32_t zy = (int32_t)zr->y;
    const int32_t zw = (int32_t)zr->w;
    const int32_t zh = (int32_t)zr->h;
    const int32_t cx = zx + zw / 2;

    int32_t yaw_mdeg = 0;
    if (lvl && (lvl->valid_mask & 2u)) {
        yaw_mdeg = lvl->yaw_rel_mdeg % 360000;
        if (yaw_mdeg >  180000) yaw_mdeg -= 360000;
        if (yaw_mdeg <= -180000) yaw_mdeg += 360000;
    }
    uint8_t yaw_lock  = (lvl && (lvl->valid_mask & 2u)) ? lvl->yaw_zeroed_lock : 0u;
    uint32_t yaw_col  = yaw_lock ? COL_GREEN_LOCK : COL_CYAN;

    hud_draw_pill(ctx, zx, zy, zw, zh, COL_PILL_BG,
                  yaw_lock ? COL_GREEN_LOCK : COL_PILL_BORDER);

    /* Horizontal tape baseline at y = zy + 24 */
    const int32_t tape_y  = zy + 24;
    const int32_t tape_x0 = zx + 12;
    const int32_t tape_x1 = zx + zw - 12;
    hud_fill_rect(ctx, tape_x0, tape_y, tape_x1 - tape_x0, 1, COL_PILL_BORDER);

    /* Sliding tick marks every 5 deg (3 px per degree -> +/-45 deg visible window) */
    int32_t yaw_deg_int = yaw_mdeg / 1000;
    int32_t base_tick = ((yaw_deg_int / 5) * 5) - 50;
    for (int32_t tdeg = base_tick; tdeg <= base_tick + 100; tdeg += 5) {
        /* delta_mdeg = tdeg*1000 - yaw_mdeg -> dx_px = delta_mdeg * 3 / 1000 */
        int32_t diff_mdeg = tdeg * 1000 - yaw_mdeg;
        int32_t dx = (diff_mdeg >= 0) ? ((diff_mdeg * 3 + 500) / 1000)
                                      : ((diff_mdeg * 3 - 500) / 1000);
        int32_t tx = cx + dx;
        if (tx < tape_x0 || tx >= tape_x1) continue;

        /* Wrap display degree into (-180, +180] */
        int32_t wdeg = tdeg;
        while (wdeg >  180) wdeg -= 360;
        while (wdeg <= -180) wdeg += 360;

        int32_t is_zero  = (wdeg == 0);
        int32_t is_major = ((wdeg % 15) == 0);
        int32_t th = is_zero ? 12 : (is_major ? 9 : 5);
        uint32_t tcol = is_zero ? COL_GREEN_LOCK : (is_major ? COL_WHITE : COL_TICK_MINOR);
        hud_fill_rect(ctx, tx, tape_y - th, is_zero ? 2 : 1, th, tcol);

        /* Degree labels above major 30-deg ticks (0, +/-30, +/-60, +/-90, +/-120, +/-150, 180) */
        if ((wdeg % 30) == 0 && tx >= tape_x0 + 16 && tx <= tape_x1 - 18) {
            char lbuf[8];
            char *p = lbuf;
            if (wdeg < 0) { *p++ = '-'; p = fmt_u32(p, (uint32_t)(-wdeg)); }
            else if (wdeg > 0) { *p++ = '+'; p = fmt_u32(p, (uint32_t)wdeg); }
            else { *p++ = '0'; }
            *p = '\0';
            int32_t llen = 0;
            while (lbuf[llen]) llen++;
            hud_draw_text(ctx, tx - (llen * 6) / 2, zy + 4, lbuf,
                          is_zero ? COL_GREEN_LOCK : COL_DIM_WHITE, 1, 0u);
        }
    }

    /* Fixed center triangular index pointer pointing UP to tape_y */
    hud_fill_rect(ctx, cx,     tape_y + 1, 1, 2, yaw_col);
    hud_fill_rect(ctx, cx - 1, tape_y + 3, 3, 2, yaw_col);
    hud_fill_rect(ctx, cx - 3, tape_y + 5, 7, 2, yaw_col);

    /* Bottom live numeric readout inside pill: "~YAW +14.2^" (left) & "LOCKED"/"PANNING"/"NO GYRO" (right) */
    uint8_t gyro_ok = (lvl && (lvl->valid_mask & 2u) != 0u) ? 1u : 0u;
    char ybuf[18];
    char *p = ybuf;
    *p++ = '~'; *p++ = 'Y'; *p++ = 'A'; *p++ = 'W'; *p++ = ' ';
    if (gyro_ok) {
        int32_t yaw_deg10 = (yaw_mdeg >= 0) ? ((yaw_mdeg + 50) / 100) : ((yaw_mdeg - 50) / 100);
        fmt_signed_deg10(p, yaw_deg10, 1u);
    } else {
        *p++ = '-'; *p++ = '-'; *p++ = '^'; *p = '\0';
    }

    hud_draw_text(ctx, zx + 18, zy + 36, ybuf, gyro_ok ? yaw_col : COL_DIM_WHITE, 1, 1u);
    hud_draw_text(ctx, zx + zw - 66, zy + 36,
                  gyro_ok ? (yaw_lock ? "LOCKED" : "PANNING") : "NO GYRO",
                  (gyro_ok && yaw_lock) ? COL_GREEN_LOCK : COL_DIM_WHITE, 1, 1u);
}

/* =========================================================================
 * Master Entry Point
 * ========================================================================= */
uint32_t pro_telem_level_render(const ProOsdCanvas *canvas,
                                const ProPowerThermalSample *pwr,
                                const ProLevel3AxisState *lvl,
                                uint32_t flags,
                                ProHudRenderResult *out_res) {
    if (!canvas || !canvas->fb || canvas->width < 640u || canvas->height < 480u ||
        canvas->stride_px < canvas->width) {
        return 0u;
    }

    HudDrawCtx ctx;
    ctx.cv         = canvas;
    ctx.px_written = 0u;

    ProHudRenderResult local;
    local.rect_count     = 0u;
    local.pixels_written = 0u;
    local.pwb_severity   = pwr ? pro_telem_classify_pwb_temp(
                                     pwr->pwb_temp_valid ? pwr->pwb_temp_c : 0,
                                     pwr->pwb_hw_warn)
                               : PRO_THERM_NORMAL;
    local.bat_severity   = pwr ? pro_telem_classify_bat_temp(
                                     pwr->bat_temp_valid ? pwr->bat_temp_c : 0,
                                     pwr->bat_hw_warn)
                               : PRO_THERM_NORMAL;
    local.power_source   = pro_telem_classify_power_source(pwr);
    local.level_locked   = 0u;
    if (lvl) {
        if (lvl->roll_locked)     local.level_locked |= 1u;
        if (lvl->pitch_locked)    local.level_locked |= 2u;
        if (lvl->yaw_zeroed_lock) local.level_locked |= 4u;
    }

    uint32_t drawn = 0u;
    ProHudDirtyRect zr;
    for (uint32_t zi = 0u; zi < 4u; zi++) {
        if ((flags & (1u << zi)) == 0u) continue;
        if (!pro_telem_get_zone_rect(zi, canvas->width, canvas->height, &zr)) continue;
        if (canvas->width < (uint32_t)zr.x + zr.w || canvas->height < (uint32_t)zr.y + zr.h) continue;
        if (zi == 0u)      hud_render_battery_zone(&ctx, pwr, local.power_source, &zr);
        else if (zi == 1u) hud_render_thermal_zone(&ctx, pwr, local.pwb_severity, local.bat_severity, &zr);
        else if (zi == 2u) hud_render_roll_pitch_level(&ctx, lvl, &zr);
        else               hud_render_yaw_pan_arc(&ctx, lvl, &zr);
        local.rects[local.rect_count++] = zr;
        drawn++;
    }

    local.pixels_written = ctx.px_written;
    if (out_res) {
        *out_res = local;
    }
    return drawn;
}

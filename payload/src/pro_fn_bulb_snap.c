/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro Firmware Suite — Physical Fn Custom Bindings, Minimalist Programmable
 * Bulb Timer (1s - 999m), Hyperfocal Snap Focus (Hyperfocal Fastshot), 3-Arrow
 * Converging MF Guide, and 4 px Red REC Tally Border.
 *
 * Strictly freestanding ARMv7 (`-O2 -mfpu=vfpv3-d16 -Wall -Wextra -Werror`):
 *   - ZERO VFP/NEON instructions (0 D16..D31 / Q8..Q15 leaks)
 *   - Max stack frame < 256 B (100% ThreadX task/ISR safe)
 *   - ZERO libc / malloc / __aeabi_uldivmod / float / BKUP flash writes
 */

#include "pro_fn_bulb_snap.h"
#ifdef PRO_MESSAGES
#include "pro_message.h"
#define FN_SAY(menu, value) gfx_pro_msg_fn(menu, value)
#define FN_BOX_SHOWN() gfx_pro_msg_box_shown()
#else
#define FN_SAY(menu, value) ((void)0)
#define FN_BOX_SHOWN() 0u
#endif
#include "pro_native_menus.h"
#include "pro_font5x7.h"
#include "pro_sd_ready.h"

/* ============================================================================
 * Shared Internal Pure-Integer Helpers & XP4 ABGR8888 Straight-Alpha Drawing
 * Format: byte0 = A, byte1 = B, byte2 = G, byte3 = R
 * ============================================================================ */

static inline int fbs_clamp_i32(int v, int lo, int hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static void fbs_memclr(void *dst, u32 n) {
    u8 *p = (u8 *)dst;
    for (u32 i = 0u; i < n; i++) p[i] = 0u;
}

/* Compact 64/32 unsigned division (saturates on hi >= den; zero __aeabi_uldivmod!) */
__attribute__((noinline))
static u32 fbs_udiv64_32(u64 num, u32 den) {
    if (den == 0u) return 0u;
    u32 hi = (u32)(num >> 32);
    u32 lo = (u32)num;
    if (hi >= den) return 0xFFFFFFFFu;
    u32 q = 0u;
    for (int i = 0; i < 32; i++) {
        u32 carry = hi >> 31;
        hi = (hi << 1) | (lo >> 31);
        lo <<= 1;
        q <<= 1;
        if (carry || hi >= den) {
            hi -= den;
            q |= 1u;
        }
    }
    return q;
}

/* Countdown digits 0 to 9 and a colon, 10x16, drawn by tools/gen_artwork.py. Bit 0 is the left column. */
static const u16 kFbsDigits[11][16] = {
    {0x00FC, 0x01FE, 0x0387, 0x0303, 0x0303, 0x0303, 0x0303, 0x0303, 0x0303, 0x0303, 0x0303, 0x0303, 0x0303, 0x0387, 0x01FE, 0x00FC},
    {0x0060, 0x0070, 0x0078, 0x0068, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060, 0x0060},
    {0x00FC, 0x01FE, 0x0387, 0x0303, 0x0303, 0x0300, 0x0300, 0x0180, 0x00C0, 0x0060, 0x0030, 0x0018, 0x000C, 0x0006, 0x03FF, 0x03FF},
    {0x00FC, 0x01FE, 0x0387, 0x0303, 0x0303, 0x0300, 0x0380, 0x01F8, 0x01F8, 0x0380, 0x0300, 0x0303, 0x0303, 0x0387, 0x01FE, 0x00FC},
    {0x0030, 0x0030, 0x0018, 0x0018, 0x000C, 0x000C, 0x018C, 0x0186, 0x0186, 0x0183, 0x03FF, 0x03FF, 0x0180, 0x0180, 0x0180, 0x0180},
    {0x01FF, 0x01FF, 0x0003, 0x0003, 0x0003, 0x0003, 0x00FF, 0x01FF, 0x0380, 0x0300, 0x0300, 0x0303, 0x0303, 0x0387, 0x01FE, 0x00FC},
    {0x00FC, 0x01FE, 0x0387, 0x0303, 0x0303, 0x0003, 0x007B, 0x01FF, 0x0187, 0x0303, 0x0303, 0x0303, 0x0303, 0x0387, 0x01FE, 0x00FC},
    {0x03FF, 0x03FF, 0x0300, 0x0180, 0x0180, 0x0180, 0x00C0, 0x00C0, 0x00E0, 0x0060, 0x0060, 0x0070, 0x0030, 0x0030, 0x0038, 0x0018},
    {0x00FC, 0x01FE, 0x0387, 0x0303, 0x0303, 0x0303, 0x0387, 0x01FE, 0x01FE, 0x0387, 0x0303, 0x0303, 0x0303, 0x0387, 0x01FE, 0x00FC},
    {0x00FC, 0x01FE, 0x0387, 0x0303, 0x0303, 0x0303, 0x0303, 0x0386, 0x03FE, 0x0378, 0x0300, 0x0303, 0x0303, 0x0387, 0x01FE, 0x00FC},
    {0x0000, 0x0000, 0x0000, 0x0000, 0x0030, 0x0030, 0x0000, 0x0000, 0x0000, 0x0000, 0x0030, 0x0030, 0x0000, 0x0000, 0x0000, 0x0000},
};

typedef struct {
    u32 *fb;
    int  stride;
    int  W;
    int  H;
} FbsCanvas;

static const i8 kHaloDxy[5][2] = {
    { -1,  0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { 0, 0 }
};

__attribute__((noinline))
static void fbs_fill_rect(const FbsCanvas *c, int x0, int y0, int w, int h, u32 col) {
    if (!c->fb || c->stride < c->W || c->W <= 0 || c->H <= 0) return;
    if (x0 < 0) { w += x0; x0 = 0; }
    if (y0 < 0) { h += y0; y0 = 0; }
    if (x0 >= c->W || y0 >= c->H) return;
    if (w > c->W - x0) w = c->W - x0;
    if (h > c->H - y0) h = c->H - y0;
    if (w <= 0 || h <= 0) return;
    for (int y = y0; y < y0 + h; y++) {
        u32 *row = c->fb + y * c->stride + x0;
        for (int x = 0; x < w; x++) row[x] = col;
    }
}

__attribute__((noinline))
static void fbs_draw_box(const FbsCanvas *c, int x0, int y0, int x1, int y1, int thick, u32 col) {
    if (x1 <= x0 || y1 <= y0 || thick <= 0) return;
    int bw = x1 - x0 + 1;
    int bh = y1 - y0 + 1;
    fbs_fill_rect(c, x0, y0, bw, thick, col);
    fbs_fill_rect(c, x0, y1 - thick + 1, bw, thick, col);
    fbs_fill_rect(c, x0, y0, thick, bh, col);
    fbs_fill_rect(c, x1 - thick + 1, y0, thick, bh, col);
}

/* Unified non-unrolled 1-bpp monochrome bitmap renderer (used for both 5x7 font & 10x16 digits) */
__attribute__((noinline))
static void fbs_draw_mono_glyph(const FbsCanvas *c, int x, int y,
                                const void *rows, int h, int is_u16, int scale, u32 col) {
    if (!c->fb || scale <= 0) return;
#if defined(__clang__)
    #pragma clang loop unroll(disable)
#endif
    for (int cy = 0; cy < h; cy++) {
        u32 bits = is_u16 ? (u32)((const u16 *)rows)[cy] : (u32)((const u8 *)rows)[cy];
        if (!bits) continue;
#if defined(__clang__)
        #pragma clang loop unroll(disable)
#endif
        for (int sy = 0; sy < scale; sy++) {
            int py = y + cy * scale + sy;
            if ((u32)py >= (u32)c->H) continue;
            u32 *dst = c->fb + py * c->stride;
            u32 b = bits;
            int px0 = x;
#if defined(__clang__)
            #pragma clang loop unroll(disable)
#endif
            while (b) {
                if (b & 1u) {
                    for (int sx = 0; sx < scale; sx++) {
                        int px = px0 + sx;
                        if ((u32)px < (u32)c->W) dst[px] = col;
                    }
                }
                b >>= 1;
                px0 += scale;
            }
        }
    }
}

__attribute__((noinline))
static void fbs_draw_str_raw(const FbsCanvas *c, int x, int y, const char *s,
                             int scale, int tracking, u32 col) {
    if (!c->fb || !s || scale <= 0) return;
    int step = 5 * scale + tracking;
    while (*s) {
        char ch = *s++;
        fbs_draw_mono_glyph(c, x, y, pro_glyph5x7(ch), 7, 0, scale, col);
        x += step;
    }
}

__attribute__((noinline))
static void fbs_draw_str_outlined(const FbsCanvas *c, int x, int y, const char *s,
                                  int scale, int tracking, u32 col, u32 halo) {
    for (int k = 0; k < 5; k++) {
        fbs_draw_str_raw(c, x + kHaloDxy[k][0], y + kHaloDxy[k][1], s,
                         scale, tracking, (k < 4) ? halo : col);
    }
}

__attribute__((noinline))
static void fbs_draw_digit_outlined(const FbsCanvas *c, int x, int y,
                                          int glyph_idx, int scale, u32 col, u32 halo) {
    if (glyph_idx < 0 || glyph_idx > 10) return;
    for (int k = 0; k < 5; k++) {
        fbs_draw_mono_glyph(c, x + kHaloDxy[k][0], y + kHaloDxy[k][1],
                            kFbsDigits[glyph_idx], 16, 1, scale, (k < 4) ? halo : col);
    }
}

/* Native GFX100S Live-View vs Starlight Crimson Red palette (matches live_menu_00_clean_liveview.png) */
typedef struct {
    u32 bg_smoked;  /* rgba(12,12,12,0.72) translucent smoked charcoal */
    u32 bg_strip;   /* Slim left-edge EV meter translucent strip */
    u32 hairline;   /* 1 px crisp Fuji hairline border */
    u32 white;      /* Pure Fuji white / Starlight #E04030 */
    u32 muted;      /* Soft Fuji silver / Starlight muted crimson */
    u32 sky_blue;   /* Fuji #6AB4FF active accent / Starlight bright crimson */
    u32 fuji_red;   /* Fuji #D92323 REC / STOP accent */
    u32 lock_grn;   /* Fuji emerald AF-lock / Starlight safe peak */
    u32 track;      /* Progress track */
    u32 halo;       /* 1 px crisp black outline */
    u32 badge_fg;   /* Dark text inside solid boxed Fuji badges ([P], [T-BULB], [SF]) */
} FbsFujiPalette;

#define FBS_ABGR_C(r, g, b, a) \
    ((u32)(a) | ((u32)(b) << 8) | ((u32)(g) << 16) | ((u32)(r) << 24))

static const FbsFujiPalette kFbsPalettes[2] = {
    { /* 0: Native Stock */
        FBS_ABGR_C( 12,  12,  12, 184), /* bg_smoked: exact rgba(12,12,12,0.72) */
        FBS_ABGR_C( 12,  12,  12, 142), /* bg_strip */
        FBS_ABGR_C(218, 224, 232, 195), /* hairline */
        FBS_ABGR_C(255, 255, 255, 255), /* white */
        FBS_ABGR_C(198, 206, 216, 235), /* muted */
        FBS_ABGR_C(106, 180, 255, 255), /* sky_blue: exact Stock #6AB4FF */
        FBS_ABGR_C(217,  35,  35, 255), /* fuji_red: exact Stock #D92323 */
        FBS_ABGR_C( 52, 235, 118, 255), /* lock_grn: Stock AF-lock emerald */
        FBS_ABGR_C( 54,  60,  68, 210), /* track */
        FBS_ABGR_C(  0,   0,   0, 215), /* halo */
        FBS_ABGR_C( 14,  16,  20, 255), /* badge_fg */
    },
    { /* 1: Starlight Crimson Red */
        FBS_ABGR_C( 14,   4,   4, 194), /* bg_smoked */
        FBS_ABGR_C( 14,   4,   4, 152), /* bg_strip */
        FBS_ABGR_C(198,  54,  42, 200), /* hairline */
        FBS_ABGR_C(224,  64,  48, 255), /* white (#E04030) */
        FBS_ABGR_C(176,  48,  38, 235), /* muted */
        FBS_ABGR_C(244,  86,  66, 255), /* sky_blue */
        FBS_ABGR_C(224,  48,  38, 255), /* fuji_red */
        FBS_ABGR_C(255, 118,  92, 255), /* lock_grn */
        FBS_ABGR_C( 58,  18,  16, 215), /* track */
        FBS_ABGR_C(  0,   0,   0, 230), /* halo */
        FBS_ABGR_C( 14,   4,   4, 255), /* badge_fg */
    },
};

__attribute__((noinline))
static void fbs_load_palette(FbsFujiPalette *p, u8 starlight_mode, u8 dimmed) {
    u32 idx = starlight_mode ? 1u : 0u;
    const u32 *src = (const u32 *)&kFbsPalettes[idx];
    u32 *dst = (u32 *)p;
    for (u32 i = 0u; i < (u32)(sizeof(*p) / sizeof(u32)); i++) dst[i] = src[i];
    if (dimmed) {
        if (idx) {
            p->bg_smoked = FBS_ABGR_C( 14,   4,   4, 228);
            p->hairline  = FBS_ABGR_C(198,  54,  42, 150);
            p->white     = FBS_ABGR_C(176,  48,  36, 255);
        } else {
            p->bg_smoked = FBS_ABGR_C( 12,  12,  12, 226);
            p->hairline  = FBS_ABGR_C(218, 224, 232, 140);
            p->white     = FBS_ABGR_C(185, 190, 196, 255);
        }
    }
}

/* Filled triangle using pure integer edge function (zero float, zero div!) */
__attribute__((noinline))
static void fbs_fill_tri(const FbsCanvas *c,
                         int x0, int y0, int x1, int y1, int x2, int y2, u32 col) {
    if (!c->fb || c->stride < c->W || c->W <= 0 || c->H <= 0) return;
    int min_x = x0, max_x = x0, min_y = y0, max_y = y0;
    if (x1 < min_x) min_x = x1;
    if (x2 < min_x) min_x = x2;
    if (x1 > max_x) max_x = x1;
    if (x2 > max_x) max_x = x2;
    if (y1 < min_y) min_y = y1;
    if (y2 < min_y) min_y = y2;
    if (y1 > max_y) max_y = y1;
    if (y2 > max_y) max_y = y2;

    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= c->W) max_x = c->W - 1;
    if (max_y >= c->H) max_y = c->H - 1;
    if (min_x > max_x || min_y > max_y) return;

    int dx0 = x1 - x0, dy0 = y1 - y0;
    int dx1 = x2 - x1, dy1 = y2 - y1;
    int dx2 = x0 - x2, dy2 = y0 - y2;
    int area = dx0 * (y2 - y0) - dy0 * (x2 - x0);
    if (area == 0) return;
    if (area < 0) {
        dx0 = -dx0; dy0 = -dy0;
        dx1 = -dx1; dy1 = -dy1;
        dx2 = -dx2; dy2 = -dy2;
    }

    for (int y = min_y; y <= max_y; y++) {
        u32 *row = c->fb + y * c->stride;
        int c0 = dx0 * (y - y0) + dy0 * x0;
        int c1 = dx1 * (y - y1) + dy1 * x1;
        int c2 = dx2 * (y - y2) + dy2 * x2;
        for (int x = min_x; x <= max_x; x++) {
            if ((c0 - dy0 * x) >= 0 && (c1 - dy1 * x) >= 0 && (c2 - dy2 * x) >= 0) {
                row[x] = col;
            }
        }
    }
}

__attribute__((noinline))
static int fbs_u32_to_str(u32 v, char *buf, int min_digits) {
    char tmp[12];
    int n = 0;
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v > 0u && n < 11) {
            u32 q = v / 10u;
            tmp[n++] = (char)('0' + (v - q * 10u));
            v = q;
        }
    }
    while (n < min_digits && n < 11) tmp[n++] = '0';
    for (int i = 0; i < n; i++) buf[i] = tmp[n - 1 - i];
    buf[n] = 0;
    return n;
}

static int fbs_fmt_mmss(u32 total_sec, char *buf) {
    u32 mins = total_sec / 60u;
    u32 secs = total_sec % 60u;
    if (mins > 999u) mins = 999u;
    int pos = fbs_u32_to_str(mins, buf, 2);
    buf[pos++] = ':';
    pos += fbs_u32_to_str(secs, buf + pos, 2);
    buf[pos] = 0;
    return pos;
}

static int fbs_fmt_dist_m(u32 mm, char *buf) {
    if (mm == PRO_SNAP_DIST_INF_MM || mm >= 100000u) {
        buf[0] = 'I'; buf[1] = 'N'; buf[2] = 'F'; buf[3] = 0;
        return 3;
    }
    /* Round to 0.1 m (100 mm) */
    u32 dm = (mm + 50u) / 100u;
    u32 m_int = dm / 10u;
    u32 m_dec = dm % 10u;
    int pos = fbs_u32_to_str(m_int, buf, 1);
    if (m_int < 20u) {
        buf[pos++] = '.';
        buf[pos++] = (char)('0' + m_dec);
    }
    buf[pos++] = 'M';
    buf[pos] = 0;
    return pos;
}

/* ============================================================================
 * 1. PHYSICAL Fn BUTTON CUSTOM BINDINGS (0x01573210 / 0x01159020 / 0x020DEBC8)
 * ============================================================================ */

static const char *const kProFnNames[PRO_FN_ID_COUNT] = {
    "LIVE ND",
    "SNAP FOCUS",
    "BULB TIMER",
    "GLASS EFFECT",
    "STARLIGHT MODE",
    "CINEMA SCOPES",
    "FOCUS POINT DISP",
    "IBIS AUTO-LEVEL",
    "SURROUND VIEW"
};

static const char *const kLiveNdToasts[8] = {
    "LIVE ND: OFF", "LIVE ND: ND2", "LIVE ND: ND4", "LIVE ND: ND8",
    "LIVE ND: ND16", "LIVE ND: ND32", "LIVE ND: ND64", "LIVE ND: ND64"
};

static const char *const kScopesToasts[8] = {            /* same order as the CINEMA SCOPES row */
    "SCOPES: OFF", "SCOPES: WAVEFORM", "SCOPES: VECTOR", "SCOPES: HISTOGRAM",
    "SCOPES: CLIP", "SCOPES: ALL", "SCOPES: FALSE COLOR", "SCOPES: EV ZONES"
};

static const char *const kSurroundToasts[] = {
    "SURROUND: OFF", "SURROUND: 65:24", "SURROUND: 17:6",
    "SURROUND: 3:4", "SURROUND: 7:6", "SURROUND: 5:4",
    "SURROUND: 1:1", "SURROUND: 2.39", "SURROUND: BRIGHTLINE"
};
#define FN_SURROUND_COUNT (sizeof(kSurroundToasts) / sizeof(kSurroundToasts[0]))

void gfx_pro_fn_init(ProFnState *st) {
    if (!st) return;
    fbs_memclr(st, (u32)sizeof(*st));
}

const char *gfx_pro_fn_action_name(u32 func_id) {
    if (func_id == PRO_FN_ID_SCREENSHOT) {
        return "SCREENSHOT TO SD";
    }
    if (func_id >= PRO_FN_ID_BASE && func_id <= PRO_FN_ID_MAX) {
        return kProFnNames[func_id - PRO_FN_ID_BASE];
    }
    if (func_id >= PRO_FN_SAFE_HIGH_BASE && func_id < PRO_FN_SAFE_HIGH_BASE + PRO_FN_ID_COUNT) {
        return kProFnNames[func_id - PRO_FN_SAFE_HIGH_BASE];
    }
    return (const char *)0;
}

static int fbs_fn_id_to_idx(u32 func_id) {
    if (func_id == PRO_FN_ID_SCREENSHOT) {
        return (int)PRO_FN_ID_COUNT;
    }
    if (func_id >= PRO_FN_ID_BASE && func_id <= PRO_FN_ID_MAX) {
        return (int)(func_id - PRO_FN_ID_BASE);
    }
    if (func_id >= PRO_FN_SAFE_HIGH_BASE && func_id < PRO_FN_SAFE_HIGH_BASE + PRO_FN_ID_COUNT) {
        return (int)(func_id - PRO_FN_SAFE_HIGH_BASE);
    }
    return -1;
}

u32 gfx_pro_fn_bind(ProFnState *st, u32 btn_id, u32 func_id) {
    if (!st || btn_id < 1u || btn_id > GFX_FN_MAX_BUTTONS) return 0u;
    if (fbs_fn_id_to_idx(func_id) < 0) return 0u;
    st->btn_binding[btn_id] = (u16)func_id;
    return 1u;
}

u32 gfx_pro_fn_unbind(ProFnState *st, u32 btn_id) {
    if (!st || btn_id < 1u || btn_id > GFX_FN_MAX_BUTTONS) return 0u;
    st->btn_binding[btn_id] = 0u;
    return 1u;
}

u32 gfx_pro_fn_get_binding(const ProFnState *st, u32 btn_id, u32 stock_func_id) {
    if (st && btn_id >= 1u && btn_id <= GFX_FN_MAX_BUTTONS) {
        u32 custom = (u32)st->btn_binding[btn_id];
        if (custom != 0u) return custom;
    }
    return stock_func_id;
}

u32 gfx_pro_fn_dispatch(ProFnState *st, u32 func_id, ProFnDispatchResult *out) {
    if (out) fbs_memclr(out, (u32)sizeof(*out));
    if (!st) return 0u;
    int idx = fbs_fn_id_to_idx(func_id);
    if (idx < 0) return 0u; /* Pass through to stock 0x020DEBC8 jump table */

    u8 new_val = 0u;
    const char *toast = (idx == (int)PRO_FN_ID_COUNT) ? "SCREENSHOT TO SD" : kProFnNames[idx];

    switch ((u32)idx) {
        case 0u: /* LIVE ND */
            st->live_nd_level = (u8)((st->live_nd_level + 1u) & 7u);
            new_val = st->live_nd_level;
            toast   = kLiveNdToasts[new_val];
            break;
        case 1u: /* SNAP FOCUS */
            st->snap_focus_enabled ^= 1u;
            new_val = st->snap_focus_enabled;
            toast   = new_val ? "SNAP FOCUS: ON" : "SNAP FOCUS: OFF";
            break;
        case 2u: /* BULB TIMER */
            st->bulb_timer_active ^= 1u;
            new_val = st->bulb_timer_active;
            toast   = new_val ? "BULB TIMER: START" : "BULB TIMER: STOP";
            break;
        case 3u: /* GLASS EFFECT */
            st->glass_effect_on ^= 1u;
            new_val = st->glass_effect_on;
            toast   = new_val ? "GLASS MENU: ON" : "GLASS MENU: OFF";
            break;
        case 4u: /* STARLIGHT MODE */
            st->starlight_mode_on ^= 1u;
            new_val = st->starlight_mode_on;
            toast   = new_val ? "STARLIGHT: ON" : "STARLIGHT: OFF";
            break;
        case 5u: /* CINEMA SCOPES */
            st->scopes_mode = (u8)((st->scopes_mode + 1u) & 7u);
            new_val = st->scopes_mode;
            toast   = kScopesToasts[new_val];
            break;
        case 6u: /* FOCUS POINT DISP / 3-ARROW MF GUIDE */
            st->focus_guide_on ^= 1u;
            new_val = st->focus_guide_on;
            toast   = new_val ? "MF 3-ARROW: ON" : "MF 3-ARROW: OFF";
            break;
        case 7u: /* IBIS AUTO-LEVEL */
            st->ibis_auto_level_on ^= 1u;
            new_val = st->ibis_auto_level_on;
            toast   = new_val ? "IBIS LEVEL: ON" : "IBIS LEVEL: OFF";
            break;
        case 8u: /* SURROUND VIEW */
            st->surround_view_mode = (u8)((st->surround_view_mode + 1u) % FN_SURROUND_COUNT);
            new_val = st->surround_view_mode;
            toast   = kSurroundToasts[new_val];
            break;
        case 9u: /* SCREENSHOT TO SD (PRO_FN_ID_SCREENSHOT = 119) */
            new_val = 1u;
            toast   = "SCR TO SD";
            break;
        default:
            return 0u;
    }

    st->dispatch_count++;
    if (out) {
        out->handled     = 1u;
        out->action_idx  = (u8)idx;
        out->new_value   = new_val;
        out->toast_label = toast;
    }
    return 1u;
}

u32 gfx_pro_fn_dispatch_high_only(ProFnState *st, u32 func_id, ProFnDispatchResult *out) {
    /* Strictly pass stock 2.13 Fn IDs 0..109 (esp. active 102 @ 0x020dff50 & 100/101) through */
    if (func_id == PRO_FN_ID_SCREENSHOT) {
        return gfx_pro_fn_dispatch(st, func_id, out);
    }
    if (func_id < PRO_FN_SAFE_HIGH_BASE || func_id >= PRO_FN_SAFE_HIGH_BASE + PRO_FN_ID_COUNT) {
        if (out) fbs_memclr(out, (u32)sizeof(*out));
        return 0u;
    }
    return gfx_pro_fn_dispatch(st, func_id, out);
}

u32 gfx_pro_fn_extend_menu_list(
    const ProFujiMenuEntry *stock_entries,
    const ProFujiMenuProps48 *stock_props,
    u32 stock_count,
    ProFujiMenuEntry *out_entries,
    ProFujiMenuProps48 *out_props,
    u32 out_capacity,
    u32 fn_id_base
) {
    if (!stock_entries || !stock_props || !out_entries || !out_props) return 0u;
    if (stock_count > 128u) return 0u;
    u32 total = stock_count + PRO_FN_ID_COUNT;
    if (out_capacity < total + 1u) return 0u;

    /* Copy all stock entries & props verbatim */
    for (u32 i = 0u; i < stock_count; i++) {
        out_entries[i] = stock_entries[i];
        out_props[i]   = stock_props[i];
    }

    /* Append all 9 Pro Fn items using verified 2.13 kind=10 (0x01572670) word layout:
     * w[0]=0, w[1]=stock icon ID (0xFF00xxxx, never a string ptr!), w[2]=ASCII label ptr, w[3..11]=0 */
    u32 icon_id = (stock_count > 0u && (stock_props[0].w[1] >> 16) == 0xFF00u)
        ? stock_props[0].w[1]
        : GFX_FN_DEFAULT_ICON_ID;
    for (u32 k = 0u; k < PRO_FN_ID_COUNT; k++) {
        u32 idx = stock_count + k;
        out_entries[idx].item_val    = fn_id_base + k;
        out_entries[idx].sub_tbl_ptr = 0u;
        fbs_memclr(&out_props[idx], (u32)sizeof(ProFujiMenuProps48));
        /* On 32-bit ARMv7, (uintptr_t) pointer fits in u32; host 64-bit masks safely for test */
        out_props[idx].w[1] = icon_id;
        out_props[idx].w[2] = (u32)(uintptr_t)kProFnNames[k];
    }

    /* Preserve exact Stock stock sentinels */
    out_entries[total].item_val    = GFX_FN_MENU_SENTINEL_VAL;
    out_entries[total].sub_tbl_ptr = 0u;
    for (u32 j = 0u; j < 12u; j++) {
        out_props[total].w[j] = GFX_FN_PROPS_SENTINEL_WORD;
    }
    return total;
}

/* ============================================================================
 * 2. Minimalist PROGRAMMABLE BULB TIMER (1 s .. 999 m = 59,940 s)
 * ============================================================================ */

static const u32 kBulbPresetsSec[18] = {
    1u, 2u, 4u, 8u, 15u, 30u, 45u, 60u, 120u, 240u,
    480u, 900u, 1800u, 3600u, 7200u, 14400u, 28800u, 59940u
};

static void bulb_sync_display(ProBulbTimer *bt) {
    u32 rem_sec = (bt->remaining_ms + 999u) / 1000u; /* Ceiling sec so 00:01 shows until 0 ms */
    if (bt->state == BULB_ST_DONE) rem_sec = 0u;
    u32 m = rem_sec / 60u;
    if (m > 999u) m = 999u;
    bt->disp_min = (u16)m;
    bt->disp_sec = (u8)(rem_sec % 60u);

    u32 total_ms = (bt->state == BULB_ST_LEAD_IN)
        ? (bt->lead_in_sec * 1000u)
        : (bt->target_sec * 1000u);
    if (total_ms == 0u) {
        bt->progress_q12 = (bt->state == BULB_ST_DONE) ? 4096u : 0u;
    } else {
        u32 prog = fbs_udiv64_32((u64)bt->elapsed_ms * 4096ULL, total_ms);
        if (prog > 4096u) prog = 4096u;
        bt->progress_q12 = (u16)prog;
    }
}

static void bulb_fill_cmd(const ProBulbTimer *bt, u8 cmd_type, ProBulbCmd *cmd) {
    if (!cmd) return;
    cmd->cmd_type       = cmd_type;
    cmd->shutter_open   = (bt->state == BULB_ST_EXPOSING) ? 1u : 0u;
    cmd->screen_dimmed  = bt->screen_dimmed;
    cmd->reserved       = 0u;
    cmd->disp_min       = bt->disp_min;
    cmd->disp_sec       = bt->disp_sec;
    cmd->lead_in_active = (bt->state == BULB_ST_LEAD_IN) ? 1u : 0u;
}

void gfx_pro_bulb_init(ProBulbTimer *bt, u32 target_sec, u32 lead_in_sec, u8 auto_dim) {
    if (!bt) return;
    fbs_memclr(bt, (u32)sizeof(*bt));
    if (target_sec < PRO_BULB_MIN_SEC) target_sec = PRO_BULB_MIN_SEC;
    if (target_sec > PRO_BULB_MAX_SEC) target_sec = PRO_BULB_MAX_SEC;
    if (lead_in_sec > 30u) lead_in_sec = 30u;
    bt->target_sec      = target_sec;
    bt->lead_in_sec     = lead_in_sec;
    bt->remaining_ms    = target_sec * 1000u;
    bt->auto_dim_enable = auto_dim ? 1u : 0u;
    bt->state           = BULB_ST_IDLE;
    bulb_sync_display(bt);
}

u32 gfx_pro_bulb_set_duration(ProBulbTimer *bt, u32 target_sec) {
    if (!bt) return 0u;
    if (bt->state == BULB_ST_EXPOSING || bt->state == BULB_ST_LEAD_IN) return 0u;
    if (target_sec < PRO_BULB_MIN_SEC) target_sec = PRO_BULB_MIN_SEC;
    if (target_sec > PRO_BULB_MAX_SEC) target_sec = PRO_BULB_MAX_SEC;
    bt->target_sec    = target_sec;
    bt->elapsed_ms    = 0u;
    bt->remaining_ms  = target_sec * 1000u;
    bt->screen_dimmed = 0u;
    bt->state         = BULB_ST_IDLE;
    bulb_sync_display(bt);
    return target_sec;
}

u32 gfx_pro_bulb_adjust_sec(ProBulbTimer *bt, i32 delta_sec) {
    if (!bt) return 0u;
    i32 cur = (i32)bt->target_sec;
    i32 nxt;
    if (delta_sec > 0 && cur > (i32)PRO_BULB_MAX_SEC - delta_sec) {
        nxt = (i32)PRO_BULB_MAX_SEC;
    } else if (delta_sec < 0 && cur < (i32)PRO_BULB_MIN_SEC - delta_sec) {
        nxt = (i32)PRO_BULB_MIN_SEC;
    } else {
        nxt = cur + delta_sec;
    }
    return gfx_pro_bulb_set_duration(bt, (u32)nxt);
}

u32 gfx_pro_bulb_step_preset(ProBulbTimer *bt, i32 dir) {
    if (!bt) return 0u;
    if (dir >= 0) {
        for (u32 i = 0u; i < 18u; i++) {
            if (kBulbPresetsSec[i] > bt->target_sec) {
                return gfx_pro_bulb_set_duration(bt, kBulbPresetsSec[i]);
            }
        }
        return gfx_pro_bulb_set_duration(bt, kBulbPresetsSec[17]);
    }
    for (int i = 17; i >= 0; i--) {
        if (kBulbPresetsSec[i] < bt->target_sec) {
            return gfx_pro_bulb_set_duration(bt, kBulbPresetsSec[i]);
        }
    }
    return gfx_pro_bulb_set_duration(bt, kBulbPresetsSec[0]);
}

u32 gfx_pro_bulb_start(ProBulbTimer *bt, ProBulbCmd *cmd) {
    if (!bt) return 0u;
    if (bt->state == BULB_ST_EXPOSING || bt->state == BULB_ST_LEAD_IN) return 0u;
    bt->elapsed_ms    = 0u;
    bt->screen_dimmed = 0u;
    if (bt->lead_in_sec > 0u) {
        bt->state        = BULB_ST_LEAD_IN;
        bt->remaining_ms = bt->lead_in_sec * 1000u;
        bulb_sync_display(bt);
        bulb_fill_cmd(bt, BULB_CMD_NONE, cmd);
    } else {
        bt->state        = BULB_ST_EXPOSING;
        bt->remaining_ms = bt->target_sec * 1000u;
        bulb_sync_display(bt);
        bulb_fill_cmd(bt, BULB_CMD_OPEN_SHUTTER, cmd);
    }
    return 1u;
}

u32 gfx_pro_bulb_pause_toggle(ProBulbTimer *bt, ProBulbCmd *cmd) {
    if (!bt) return 0u;
    /* Pause/resume is supported during pre-shutter lead-in; during live exposure use cancel */
    if (bt->state == BULB_ST_LEAD_IN) {
        bt->state = BULB_ST_PAUSED;
        bulb_fill_cmd(bt, BULB_CMD_NONE, cmd);
        return 1u;
    }
    if (bt->state == BULB_ST_PAUSED) {
        bt->state = BULB_ST_LEAD_IN;
        bulb_fill_cmd(bt, BULB_CMD_NONE, cmd);
        return 1u;
    }
    bulb_fill_cmd(bt, BULB_CMD_NONE, cmd);
    return 0u;
}

u32 gfx_pro_bulb_cancel(ProBulbTimer *bt, ProBulbCmd *cmd) {
    if (!bt) return 0u;
    u8 was_exposing = (bt->state == BULB_ST_EXPOSING) ? 1u : 0u;
    if (bt->state == BULB_ST_IDLE || bt->state == BULB_ST_DONE || bt->state == BULB_ST_CANCELLED) {
        bulb_fill_cmd(bt, BULB_CMD_NONE, cmd);
        return 0u;
    }
    bt->state         = BULB_ST_CANCELLED;
    bt->screen_dimmed = 0u;
    bulb_sync_display(bt);
    bulb_fill_cmd(bt, was_exposing ? BULB_CMD_CLOSE_SHUTTER : BULB_CMD_CANCELLED, cmd);
    return 1u;
}

u32 gfx_pro_bulb_tick_ms(ProBulbTimer *bt, u32 dt_ms, ProBulbCmd *cmd) {
    if (!bt) return 0u;
    if (dt_ms == 0u || (bt->state != BULB_ST_LEAD_IN && bt->state != BULB_ST_EXPOSING)) {
        bulb_fill_cmd(bt, BULB_CMD_NONE, cmd);
        return 0u;
    }

    if (bt->state == BULB_ST_LEAD_IN) {
        if (dt_ms >= bt->remaining_ms) {
            u32 carry_ms = dt_ms - bt->remaining_ms;
            u32 total_ms = bt->target_sec * 1000u;
            bt->state = BULB_ST_EXPOSING;
            if (carry_ms >= total_ms) {
                bt->elapsed_ms   = total_ms;
                bt->remaining_ms = 0u;
                bt->state        = BULB_ST_DONE;
                bulb_sync_display(bt);
                /* Shutter was never opened on this path (single tick jumped lead-in + exposure) */
                bulb_fill_cmd(bt, BULB_CMD_COMPLETE, cmd);
                return 1u;
            }
            bt->elapsed_ms   = carry_ms;
            bt->remaining_ms = total_ms - carry_ms;
            bulb_sync_display(bt);
            bulb_fill_cmd(bt, BULB_CMD_OPEN_SHUTTER, cmd);
            return 1u;
        }
        bt->elapsed_ms   += dt_ms;
        bt->remaining_ms -= dt_ms;
        bulb_sync_display(bt);
        bulb_fill_cmd(bt, BULB_CMD_NONE, cmd);
        return 1u;
    }

    /* Active BULB_ST_EXPOSING */
    u8 out_cmd = BULB_CMD_NONE;
    if (dt_ms >= bt->remaining_ms) {
        bt->elapsed_ms    = bt->target_sec * 1000u;
        bt->remaining_ms  = 0u;
        bt->screen_dimmed = 0u;
        bt->state         = BULB_ST_DONE;
        bulb_sync_display(bt);
        bulb_fill_cmd(bt, BULB_CMD_CLOSE_SHUTTER, cmd);
        return 1u;
    }

    bt->elapsed_ms   += dt_ms;
    bt->remaining_ms -= dt_ms;
    bulb_sync_display(bt);

    /* Minimalist signature behavior: auto-dim after 5 s, auto-wake at <= 2 s remaining */
    if (bt->auto_dim_enable) {
        if (!bt->screen_dimmed &&
            bt->elapsed_ms >= PRO_BULB_DIM_AFTER_MS &&
            bt->remaining_ms > PRO_BULB_WAKE_BEFORE_MS) {
            bt->screen_dimmed = 1u;
            out_cmd = BULB_CMD_SCREEN_DIM;
        } else if (bt->screen_dimmed && bt->remaining_ms <= PRO_BULB_WAKE_BEFORE_MS) {
            bt->screen_dimmed = 0u;
            out_cmd = BULB_CMD_SCREEN_WAKE;
        }
    }

    bulb_fill_cmd(bt, out_cmd, cmd);
    return 1u;
}

/*
 * Native (High-Clarity) Programmable Bulb Timer Ribbon on ABGR8888 OSD:
 *   - Translucent smoked-charcoal ribbon (`rgba(12,12,12,0.72)`) + 1 px crisp hairline border
 *   - Native Stock boxed `[T-BULB]` badge (`#6AB4FF` / Starlight `#E04030`)
 *   - Crisp outlined geometric `MM:SS` countdown numerals + thin `#6AB4FF` progress hairline
 *   - Native Stock `[BACK] STOP` key-hint pill + automatic Starlight Crimson Red mode
 */
u32 gfx_pro_bulb_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    const ProBulbTimer *bt,
    u8  starlight_mode
) {
    if (!fb || !bt || stride_px < W || W < 320 || H < 220) return 0u;

    FbsCanvas cv = { fb, stride_px, W, H };
    FbsFujiPalette pal;
    fbs_load_palette(&pal, starlight_mode, bt->screen_dimmed);

    int large  = (W >= 960) ? 1 : 0;
    int card_w = large ? 580 : 386;
    int card_h = large ? 136 : 92;
    int cx0 = (W - card_w) >> 1;
    int cy0 = H - card_h - (large ? 64 : 44);
    if (cy0 < 12) cy0 = 12;

    /* Translucent Stock smoked-charcoal ribbon + 1 px crisp hairline border */
    fbs_fill_rect(&cv, cx0, cy0, card_w, card_h, pal.bg_smoked);
    fbs_draw_box(&cv, cx0, cy0, cx0 + card_w - 1, cy0 + card_h - 1, 1, pal.hairline);

    int pad_x = large ? 18 : 12;
    int pad_y = large ? 14 : 10;

    /* Left column: Authentic Stock boxed [T-BULB] badge (like [P] / [+/-]) + status */
    int bx = cx0 + pad_x;
    int by = cy0 + pad_y;
    int bw = large ? 96 : 56;
    int bh = large ? 28 : 17;
    u32 badge_bg = (bt->state == BULB_ST_DONE) ? pal.lock_grn
                 : (bt->state == BULB_ST_CANCELLED) ? pal.fuji_red
                 : pal.sky_blue;
    fbs_fill_rect(&cv, bx, by, bw, bh, badge_bg);
    fbs_draw_str_raw(&cv, bx + (large ? 10 : 6), by + (large ? 7 : 5),
                     "T-BULB", large ? 2 : 1, large ? 2 : 1, pal.badge_fg);

    const char *st_txt = "READY";
    if (bt->state == BULB_ST_EXPOSING)       st_txt = bt->screen_dimmed ? "OLED DIM" : "EXPOSING";
    else if (bt->state == BULB_ST_LEAD_IN)   st_txt = "DELAY";
    else if (bt->state == BULB_ST_PAUSED)    st_txt = "PAUSED";
    else if (bt->state == BULB_ST_DONE)      st_txt = "DONE";
    else if (bt->state == BULB_ST_CANCELLED) st_txt = "STOPPED";
    fbs_draw_str_outlined(&cv, bx, by + bh + (large ? 12 : 8),
                          st_txt, large ? 2 : 1, large ? 2 : 1, pal.white, pal.halo);

    /* Elapsed / Total compact Stock readout bottom-left */
    char el_tot[20];
    int ep = fbs_fmt_mmss(bt->elapsed_ms / 1000u, el_tot);
    el_tot[ep++] = '/';
    fbs_fmt_mmss(bt->target_sec, el_tot + ep);
    fbs_draw_str_outlined(&cv, bx, cy0 + card_h - (large ? 36 : 25),
                          el_tot, 1, 1, pal.muted, pal.halo);

    /* Center hero: Outlined High-Clarity MM:SS (or MMM:SS) countdown numerals */
    char tbuf[12];
    int tpos = fbs_u32_to_str((u32)bt->disp_min, tbuf, 2);
    tbuf[tpos++] = ':';
    tpos += fbs_u32_to_str((u32)bt->disp_sec, tbuf + tpos, 2);
    tbuf[tpos] = 0;

    int dscale = large ? 4 : 3;
    int d_adv  = 11 * dscale;
    int c_adv  = 6 * dscale;
    int total_tw = (tpos - 1) * d_adv + c_adv - dscale;
    int dx = cx0 + ((card_w - total_tw) >> 1) + (large ? 6 : 4);
    int dy = cy0 + (large ? 18 : 11);

    for (int i = 0; i < tpos; i++) {
        int g = (tbuf[i] == ':') ? 10 : (tbuf[i] - '0');
        int draw_x = (g == 10) ? (dx - 2 * dscale) : dx;
        fbs_draw_digit_outlined(&cv, draw_x, dy, g, dscale, pal.white, pal.halo);
        dx += (g == 10) ? c_adv : d_adv;
    }

    /* Right column: Native Stock [BACK] STOP key-hint pill */
    int kb_w = large ? 68 : 40;
    int kb_h = large ? 26 : 16;
    int kb_x = cx0 + card_w - pad_x - kb_w - (large ? 56 : 34);
    int kb_y = cy0 + (large ? 36 : 24);
    fbs_draw_box(&cv, kb_x, kb_y, kb_x + kb_w - 1, kb_y + kb_h - 1, 1, pal.white);
    fbs_draw_str_raw(&cv, kb_x + (large ? 8 : 5), kb_y + (large ? 6 : 5),
                     "BACK", large ? 2 : 1, large ? 2 : 1, pal.white);
    const char *act_lbl = (bt->state == BULB_ST_EXPOSING || bt->state == BULB_ST_LEAD_IN) ? "STOP" : "GO";
    fbs_draw_str_outlined(&cv, kb_x + kb_w + (large ? 8 : 5), kb_y + (large ? 6 : 5),
                          act_lbl, large ? 2 : 1, large ? 2 : 1, pal.fuji_red, pal.halo);

    /* Bottom razor-thin Stock sky-blue (#6AB4FF) progress hairline with end ticks */
    int bar_x = cx0 + pad_x;
    int bar_w = card_w - 2 * pad_x;
    int bar_y = cy0 + card_h - (large ? 16 : 11);
    int bar_h = large ? 3 : 2;
    fbs_fill_rect(&cv, bar_x, bar_y, bar_w, bar_h, pal.track);
    int fill_w = (int)(((u32)bt->progress_q12 * (u32)bar_w + 2048u) >> 12);
    if (fill_w > bar_w) fill_w = bar_w;
    if (fill_w > 0) {
        u32 pcol = (bt->state == BULB_ST_DONE) ? pal.lock_grn : pal.sky_blue;
        fbs_fill_rect(&cv, bar_x, bar_y, fill_w, bar_h, pcol);
        /* Crisp 2px white progress cursor tick */
        fbs_fill_rect(&cv, bar_x + fill_w - 1, bar_y - 2, 2, bar_h + 4, pal.white);
    }
    return 1u;
}

/* ============================================================================
 * 3A. Hyperfocal SNAP FOCUS (HYPERFOCAL FASTSHOT) + SPI0 TARGET & OSD
 * ============================================================================ */

static const u32 kSnapPresetMm[SNAP_PRESET_COUNT] = {
    1000u, 1500u, 2000u, 2500u, 3000u, 5000u, PRO_SNAP_DIST_INF_MM, 0u /* 7 = Hyperfocal */
};

u32 gfx_pro_snap_compute(const ProSnapConfig *cfg, ProSnapResult *out) {
    if (!cfg || !out) return 0u;
    fbs_memclr(out, (u32)sizeof(*out));

    /* Clamp optical inputs to strictly safe positive ranges (ZERO div-by-zero!) */
    u32 f_mm = cfg->focal_mm;
    if (f_mm < 14u) f_mm = 14u;
    if (f_mm > 500u) f_mm = 500u;

    u32 n_x10 = cfg->aperture_x10;
    if (n_x10 < 10u) n_x10 = 10u;   /* f/1.0 */
    if (n_x10 > 640u) n_x10 = 640u; /* f/64.0 */

    u32 coc_um = cfg->coc_um ? (u32)cfg->coc_um : PRO_IMX461_COC_STD_UM;
    if (coc_um < 10u) coc_um = 10u;
    if (coc_um > 100u) coc_um = 100u;

    u32 mfd_mm = cfg->mfd_mm ? (u32)cfg->mfd_mm : 350u;
    if (mfd_mm < f_mm * 2u) mfd_mm = f_mm * 2u;
    if (mfd_mm > 5000u) mfd_mm = 5000u;

    /* Hyperfocal distance in mm: H = f^2 / (N * c) + f
     *   = (f_mm * f_mm * 10000) / (n_x10 * coc_um) + f_mm */
    u64 h_num = (u64)f_mm * (u64)f_mm * 10000ULL;
    u32 h_den = n_x10 * coc_um;
    u32 h_mm  = fbs_udiv64_32(h_num + (u64)(h_den >> 1), h_den) + f_mm;
    if (h_mm < mfd_mm) h_mm = mfd_mm;

    u8 p_idx = (cfg->preset_idx < SNAP_PRESET_COUNT) ? cfg->preset_idx : SNAP_PRESET_2_0M;
    u32 s_mm;
    if (p_idx == SNAP_PRESET_HYPER) {
        s_mm = h_mm;
    } else if (p_idx == SNAP_PRESET_INF) {
        s_mm = PRO_SNAP_DIST_INF_MM;
    } else {
        s_mm = kSnapPresetMm[p_idx];
        if (s_mm < mfd_mm) s_mm = mfd_mm;
    }

    /* Near & Far DoF limits in mm */
    u32 near_mm, far_mm;
    if (s_mm == PRO_SNAP_DIST_INF_MM) {
        near_mm = h_mm;
        far_mm  = PRO_SNAP_DIST_INF_MM;
    } else {
        u64 hs = (u64)h_mm * (u64)s_mm;
        u32 den_near = h_mm + s_mm - f_mm;
        if (den_near == 0u) den_near = 1u;
        near_mm = fbs_udiv64_32(hs + (u64)(den_near >> 1), den_near);
        if (near_mm < f_mm) near_mm = f_mm;

        if (s_mm >= h_mm) {
            far_mm = PRO_SNAP_DIST_INF_MM;
        } else {
            u32 den_far = h_mm - s_mm;
            far_mm = fbs_udiv64_32(hs + (u64)(den_far >> 1), den_far);
        }
    }

    /* Reciprocal lens-group SPI0 motor position: t_q12 = clamp(mfd_mm / s_mm, 0..4096) */
    u32 t_q12 = 0u;
    if (s_mm != PRO_SNAP_DIST_INF_MM && s_mm > 0u) {
        t_q12 = fbs_udiv64_32((u64)mfd_mm * 4096ULL + (u64)(s_mm >> 1), s_mm);
        if (t_q12 > 4096u) t_q12 = 4096u;
    }
    i32 span = (i32)cfg->spi0_mfd_pos - (i32)cfg->spi0_inf_pos;
    i32 target = (i32)cfg->spi0_inf_pos + ((span * (i32)t_q12 + 2048) >> 12);
    target = fbs_clamp_i32(target, -32767, 32767);
    i32 delta = fbs_clamp_i32(target - (i32)cfg->cur_spi0_pos, -32767, 32767);

    out->snap_dist_mm    = s_mm;
    out->hyperfocal_mm   = h_mm;
    out->dof_near_mm     = near_mm;
    out->dof_far_mm      = far_mm;
    out->spi0_target_pos = (i16)target;
    out->spi0_delta      = (i16)delta;
    out->preset_idx      = p_idx;
    out->is_hyperfocal   = (far_mm == PRO_SNAP_DIST_INF_MM) ? 1u : 0u;
    return 1u;
}

u32 gfx_pro_snap_cycle_preset(ProSnapConfig *cfg, i32 dir, ProSnapResult *out) {
    if (!cfg) return 0u;
    int nxt = (int)cfg->preset_idx + ((dir >= 0) ? 1 : -1);
    if (nxt < 0) nxt = SNAP_PRESET_COUNT - 1;
    if (nxt >= SNAP_PRESET_COUNT) nxt = 0;
    cfg->preset_idx = (u8)nxt;
    cfg->enabled    = 1u;
    return out ? gfx_pro_snap_compute(cfg, out) : 1u;
}

/* Map distance (mm) monotonically onto vertical scale Y (top = INF, bottom = 0.5m) */
static int snap_dist_to_y(u32 mm, int y_top, int bar_h) {
    static const u32 kStops[8] = { 500u, 1000u, 1500u, 2000u, 3000u, 5000u, 10000u, 50000u };
    if (mm == PRO_SNAP_DIST_INF_MM || mm >= kStops[7]) return y_top;
    if (mm <= kStops[0]) return y_top + bar_h;
    for (int i = 0; i < 7; i++) {
        if (mm <= kStops[i + 1]) {
            u32 span = kStops[i + 1] - kStops[i];
            u32 frac_q8 = ((mm - kStops[i]) << 8) / span;
            /* Segment i spans [i/7 .. (i+1)/7] from bottom to top */
            u32 norm_q8 = ((u32)i << 8) + frac_q8; /* 0 .. 7*256 */
            int dy = (int)((norm_q8 * (u32)bar_h) / (7u * 256u));
            return y_top + bar_h - dy;
        }
    }
    return y_top;
}

/*
 * Native Left-Edge EV-Meter-Style Snap Focus DoF Scale on ABGR8888 OSD:
 *   Matches the exact slim borderless translucent geometry of GFX100S's native EV scale
 *   (`live_menu_00_clean_liveview.png`): sky-blue [SF]/[HF] cap, white major+sub ticks,
 *   sky-blue (#6AB4FF) DoF highlight bar, sharp white Stock pointer needle, and
 *   floating outlined bottom readout (`SNAP 2.0M` / `F8.0`).
 */
u32 gfx_pro_snap_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    const ProSnapConfig *cfg,
    const ProSnapResult *res,
    u8  starlight_mode
) {
    if (!fb || !cfg || !res || stride_px < W || W < 320 || H < 220) return 0u;

    FbsCanvas cv = { fb, stride_px, W, H };
    FbsFujiPalette pal;
    fbs_load_palette(&pal, starlight_mode, 0u);

    int large   = (W >= 960) ? 1 : 0;
    int strip_w = large ? 58 : 42;
    int strip_h = (H * 56) / 100;
    int px      = large ? 12 : 8;
    int py      = (H - strip_h) >> 1;

    /* Slim borderless translucent vertical strip (matches GFX100S native EV scale!) */
    fbs_fill_rect(&cv, px, py, strip_w, strip_h, pal.bg_strip);

    /* Top square Stock sky-blue badge cap [SF] / [HF] (mirrors native [+/-] cap!) */
    int cap_w = large ? 32 : 24;
    int cap_h = large ? 22 : 15;
    int cap_x = px + 4;
    int cap_y = py + 4;
    fbs_fill_rect(&cv, cap_x, cap_y, cap_w, cap_h, pal.sky_blue);
    fbs_draw_str_raw(&cv, cap_x + (large ? 5 : 4), cap_y + 4,
                     (res->preset_idx == SNAP_PRESET_HYPER) ? "HF" : "SF",
                     large ? 2 : 1, 1, pal.badge_fg);

    int rail_x = px + strip_w - (large ? 14 : 10);
    int bar_w  = large ? 5 : 4;
    int bar_y0 = py + cap_h + (large ? 16 : 12);
    int bar_h  = strip_h - cap_h - (large ? 26 : 20);
    if (bar_h < 60) bar_h = 60;

    /* Subtle dark vertical rail + Stock sky-blue (#6AB4FF) DoF highlight zone [near..far] */
    fbs_fill_rect(&cv, rail_x, bar_y0, bar_w, bar_h, pal.track);
    int y_far  = snap_dist_to_y(res->dof_far_mm,  bar_y0, bar_h);
    int y_near = snap_dist_to_y(res->dof_near_mm, bar_y0, bar_h);
    if (y_near < y_far) { int tmp = y_near; y_near = y_far; y_far = tmp; }
    int dof_h = y_near - y_far;
    if (dof_h < 3) dof_h = 3;
    fbs_fill_rect(&cv, rail_x, y_far, bar_w, dof_h, pal.sky_blue);

    /* Authentic Stock major + intermediate sub-ticks & left-aligned distance numerals */
    static const u32 kTickMm[6] = { 500u, 1000u, 2000u, 3000u, 5000u, PRO_SNAP_DIST_INF_MM };
    static const char *const kTickLbl[6] = { "0.5", "1M", "2M", "3M", "5M", "INF" };
    int prev_ty = -1;
    for (int i = 0; i < 6; i++) {
        int ty = snap_dist_to_y(kTickMm[i], bar_y0, bar_h);
        /* Major horizontal tick right of numeral */
        fbs_fill_rect(&cv, rail_x - 5, ty, 5, 1, pal.white);
        fbs_draw_str_outlined(&cv, px + 3, ty - 3, kTickLbl[i], 1, 1, pal.muted, pal.halo);
        /* Two fine EV-meter-style sub-ticks between stops */
        if (prev_ty >= 0) {
            int sub1 = ty + (prev_ty - ty) / 3;
            int sub2 = ty + ((prev_ty - ty) * 2) / 3;
            fbs_fill_rect(&cv, rail_x - 3, sub1, 3, 1, pal.muted);
            fbs_fill_rect(&cv, rail_x - 3, sub2, 3, 1, pal.muted);
        }
        prev_ty = ty;
    }

    /* Iconic Stock sharp white pointer arrow (exact silhouette of stock EV needle!) */
    int y_snap = snap_dist_to_y(res->snap_dist_mm, bar_y0, bar_h);
    fbs_fill_tri(&cv,
                 rail_x - 2, y_snap,
                 rail_x + bar_w + 5, y_snap - 4,
                 rail_x + bar_w + 5, y_snap + 4, pal.halo);
    fbs_fill_tri(&cv,
                 rail_x, y_snap,
                 rail_x + bar_w + 4, y_snap - 3,
                 rail_x + bar_w + 4, y_snap + 3, pal.white);
    fbs_fill_rect(&cv, rail_x + bar_w + 3, y_snap - 2, 7, 5, pal.white);

    /* Floating outlined Stock badge directly below strip (mirrors stock `EF` below EV scale!) */
    int fy = py + strip_h + (large ? 10 : 7);
    char dbuf[16];
    dbuf[0] = 'S'; dbuf[1] = 'N'; dbuf[2] = 'A'; dbuf[3] = 'P'; dbuf[4] = ' ';
    fbs_fmt_dist_m(res->snap_dist_mm, dbuf + 5);
    fbs_draw_str_outlined(&cv, px, fy, dbuf, 1, 1, pal.white, pal.halo);

    /* Clamp displayed aperture identically to gfx_pro_snap_compute (f/1.0 .. f/64.0, never F0.0) */
    u32 ap_x10 = (u32)cfg->aperture_x10;
    if (ap_x10 < 10u)  ap_x10 = 10u;
    if (ap_x10 > 640u) ap_x10 = 640u;
    char fbuf[12];
    fbuf[0] = 'F';
    int p = 1 + fbs_u32_to_str(ap_x10 / 10u, fbuf + 1, 1);
    fbuf[p++] = '.';
    fbuf[p++] = (char)('0' + (ap_x10 % 10u));
    fbuf[p] = 0;
    fbs_draw_str_outlined(&cv, px, fy + 11, fbuf, 1, 1, pal.sky_blue, pal.halo);

    return 1u;
}

/* ============================================================================
 * 3B. Native 3-Arrow CONVERGING MF GUIDE ON ACTIVE AF BOX
 * ============================================================================ */

u32 gfx_pro_mf_3arrow_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    const ProMfGuideState *mf,
    u8  starlight_mode
) {
    if (!fb || !mf || stride_px < W || W < 160 || H < 120) return MF_GUIDE_HIDDEN;
    if (mf->confidence == 0u) return MF_GUIDE_HIDDEN;

    FbsCanvas cv = { fb, stride_px, W, H };
    FbsFujiPalette pal;
    fbs_load_palette(&pal, starlight_mode, 0u);

    int x0 = fbs_clamp_i32((int)mf->box_x0, 0, W - 2);
    int y0 = fbs_clamp_i32((int)mf->box_y0, 0, H - 2);
    int x1 = fbs_clamp_i32((int)mf->box_x1, x0 + 1, W - 1);
    int y1 = fbs_clamp_i32((int)mf->box_y1, y0 + 1, H - 1);

    u32 thresh = mf->lock_thresh_q8 ? (u32)mf->lock_thresh_q8 : 18u;
    i32 def    = (i32)mf->defocus_q8;
    u32 adef   = (def < 0) ? (u32)(-def) : (u32)def;

    u32 state;
    u32 col;
    if (adef <= thresh) {
        state = MF_GUIDE_LOCKED;
        col   = pal.lock_grn; /* Stock AF-lock emerald (or Starlight safe peak) */
    } else if (adef <= thresh * 2u) {
        state = MF_GUIDE_APPROACHING;
        col   = pal.sky_blue; /* Stock #6AB4FF approaching lock */
    } else {
        state = (def < 0) ? MF_GUIDE_FRONT_FOCUS : MF_GUIDE_BACK_FOCUS;
        col   = pal.white;    /* Crisp Stock white */
    }

    /* Native GFX100S fine-line AF box (2 px white/green square + 1 px dark drop-outline!) */
    if (mf->draw_subject_box) {
        fbs_draw_box(&cv, x0 - 1, y0 - 1, x1 + 1, y1 + 1, 1, pal.halo);
        fbs_draw_box(&cv, x0, y0, x1, y1, 2, col);
    }

    /* Sleek fine-line 3-arrow converging crown anchored directly above AF box */
    int cx = (x0 + x1) >> 1;
    int gy = y0 - 7;
    if (gy < 24) gy = y1 + 20;
    if (gy > H - 10) gy = H - 10;

    int tri_h = (W >= 960) ? 11 : 9;
    int tri_w = (W >= 960) ? 8 : 7;

    /* 1. Stationary center downward apex triangle + crisp 1 px dark drop-outline */
    fbs_fill_tri(&cv,
                 cx, gy + 1,
                 cx - tri_w - 1, gy - tri_h - 1,
                 cx + tri_w + 1, gy - tri_h - 1, pal.halo);
    fbs_fill_tri(&cv,
                 cx, gy,
                 cx - tri_w, gy - tri_h,
                 cx + tri_w, gy - tri_h, col);

    /* 2. Converging wing triangles (snapped tight into green crown when locked) */
    u32 clamped_def = (adef > 256u) ? 256u : adef;
    int max_spread  = (W >= 960) ? 42 : 28;
    int spread      = (state == MF_GUIDE_LOCKED)
        ? 0
        : (int)((clamped_def * (u32)max_spread + 128u) >> 8);
    if (state != MF_GUIDE_LOCKED && spread < 4) spread = 4;

    int base_gap = tri_w + 2 + spread;
    int tilt = (state == MF_GUIDE_LOCKED) ? 0 : ((def > 0) ? -3 : +3);

    int lx = cx - base_gap;
    fbs_fill_tri(&cv,
                 lx + tilt, gy - tri_h - 1,
                 lx - tri_w - 1, gy + 1,
                 lx + tri_w - 1, gy + 1, pal.halo);
    fbs_fill_tri(&cv,
                 lx + tilt, gy - tri_h,
                 lx - tri_w, gy,
                 lx + tri_w - 2, gy, col);

    int rx = cx + base_gap;
    fbs_fill_tri(&cv,
                 rx - tilt, gy - tri_h - 1,
                 rx - tri_w + 1, gy + 1,
                 rx + tri_w + 1, gy + 1, pal.halo);
    fbs_fill_tri(&cv,
                 rx - tilt, gy - tri_h,
                 rx - tri_w + 2, gy,
                 rx + tri_w, gy, col);

    /* Clean outlined floating Stock focus label (no heavy black box!) */
    const char *mlbl = (state == MF_GUIDE_LOCKED) ? "AF-LOCK"
                     : (def < 0) ? "FRONT <" : "> BACK";
    int tx = fbs_clamp_i32(cx - 21, 4, W - 46);
    int ty = gy - tri_h - 11;
    if (ty < 4) ty = gy + 4;
    fbs_draw_str_outlined(&cv, tx, ty, mlbl, 1, 1, col, pal.halo);

    return state;
}

/* ============================================================================
 * 3C. 4 px Stock RED (#D92323) REC TALLY BORDER + NATIVE [REC] TIMECODE PILL
 * ============================================================================ */

u32 gfx_pro_rec_tally_draw_osd_abgr(
    u32 *fb,
    int stride_px,
    int W,
    int H,
    u32 rec_elapsed_sec,
    u8  blink_phase,
    u8  starlight_mode
) {
    if (!fb || stride_px < W || W < 160 || H < 120) return 0u;

    FbsCanvas cv = { fb, stride_px, W, H };
    FbsFujiPalette pal;
    fbs_load_palette(&pal, starlight_mode, 0u);

    /* Unmistakable 4 px Stock red (#D92323) perimeter border + 1 px inner dark contrast line */
    fbs_draw_box(&cv, 0, 0, W - 1, H - 1, 4, pal.fuji_red);
    fbs_draw_box(&cv, 4, 4, W - 5, H - 5, 1, pal.halo);

    /* Top-right native Stock translucent [REC] timecode pill */
    int pw = 104, ph = 20;
    int px = W - pw - 10;
    int py = 10;
    fbs_fill_rect(&cv, px, py, pw, ph, pal.bg_smoked);
    fbs_draw_box(&cv, px, py, px + pw - 1, py + ph - 1, 1, pal.hairline);

    /* Boxed Stock [REC] solid red badge on left of pill */
    u32 rec_box = (blink_phase & 1u) ? pal.fuji_red : FBS_ABGR_C(126, 22, 22, 220);
    fbs_fill_rect(&cv, px + 3, py + 3, 28, 14, rec_box);
    fbs_draw_str_raw(&cv, px + 6, py + 6, "REC", 1, 1,
                     starlight_mode ? pal.badge_fg : pal.white);

    u32 hrs  = (rec_elapsed_sec / 3600u) % 100u;
    u32 mins = (rec_elapsed_sec / 60u) % 60u;
    u32 secs = rec_elapsed_sec % 60u;
    char tc[12];
    int p = fbs_u32_to_str(hrs, tc, 2);
    tc[p++] = ':';
    p += fbs_u32_to_str(mins, tc + p, 2);
    tc[p++] = ':';
    p += fbs_u32_to_str(secs, tc + p, 2);
    tc[p] = 0;
    fbs_draw_str_outlined(&cv, px + 38, py + 6, tc, 1, 1, pal.white, pal.halo);
    return 1u;
}

/* ============================================================================
 * 4. Screenshot to SD Card (`A:\SCR_0001.BMP`, uncompressed 24-bit BGR)
 *    & Live ARMv7-A Trampoline for Master Fn Dispatcher (0x020DEBC8)
 *
 * Verified GFX100S 2.13 disassembly:
 *   0x020DEBC8: e92d4830  push {r4, r5, r11, lr}   (16 B, 8B-aligned)
 *   0x020DEBCC: e28db00c  add  r11, sp, #12
 *   0x020DEBD8: ldr r3, =0x01CBFB70
 *   0x020DEBDC: ldrb r0, [r3, #0x4B8]              (active slot 1..20 @ 0x01CC0028)
 *   0x020DEBE0: bl  0x01159020                     (stock get_fn_assigned)
 *   0x020DEBE8: cmp r0, #109; ldrls pc, [pc, r0, lsl #2]
 *
 * Verified GFX100S 2.13 LCDC1 (0xFFFA9000, NOT 0xFFF20000!) & Async File I/O:
 *   LCDC1 +0x008 layer_en (bit 4=Video, bit 12=OSD Picture)
 *   LCDC1 +0x040/+0x044 pic_hi/pic_lo (ABGR8888: byte0=A,1=B,2=G,3=R)
 *   LCDC1 +0x050/+0x054 pic_pitch (px) / pic_src_size ((h<<16)|w)
 *   LCDC1 +0x164/+0x168 vid_hi/vid_lo (YyCbCr422: [Y0,Y1,Cb,Cr])
 *   LCDC1 +0x16C/+0x170 vid_pitch (4-px/8-B units) / vid_src_size ((h<<16)|w)
 *   fs_open  @ 0x012B30B4(cb, path, mode=3) -> fh (0=fail)
 *   fs_write @ 0x012B3258(cb, fh, len, buf)
 *   fs_close @ 0x012B3320(cb, fh, 0, 0)
 *   sleep_ms @ 0x012B60A4(ms)
 *
 * Only the four explicit Fn1 choices override the stock dispatcher. OFF,
 * unknown values and every other slot replay the original prologue.
 * ============================================================================ */

#define PRO_FN_ACTIVE_SLOT_ADDR       0x01CC0028u /* *(u8 *)(0x01CBFB70 + 0x4B8) */
#define PRO_FN_DISPATCH_REPLAY_ADDR   0x020DEBCCu

#define PRO_SCR_LCDC1_BASE            0xFFFA9000u
#define PRO_SCR_LCDC_LAYER_EN         (0x008u / 4u)
#define PRO_SCR_LCDC_PIC_HI           (0x040u / 4u)
#define PRO_SCR_LCDC_PIC_LO           (0x044u / 4u)
#define PRO_SCR_LCDC_PIC_PITCH        (0x050u / 4u)
#define PRO_SCR_LCDC_PIC_SZ           (0x054u / 4u)
#define PRO_SCR_LCDC_VID_HI           (0x164u / 4u)
#define PRO_SCR_LCDC_VID_LO           (0x168u / 4u)
#define PRO_SCR_LCDC_VID_PITCH        (0x16Cu / 4u)
#define PRO_SCR_LCDC_VID_SZ           (0x170u / 4u)
#define PRO_SCR_SDRAM_MIN             0x00100000u
#define PRO_SCR_SDRAM_MAX             0x80000000u

#define PRO_SCR_FW_FS_MOUNT_STATE     0x012B2664u /* u32(drive_char): 4 = mounted & ready */
#define PRO_SCR_FS_MOUNTED_READY      4u
#define PRO_SCR_FS_SLOT_MAP_ADDR      0x019D6F9Cu /* i32[2]: -1 if unmounted, 0/1 if mapped */
#define PRO_SCR_FS_VTABLE_TBL_ADDR    0x019D7270u /* u32[2]: FileX driver vtable ptrs */
#define PRO_SCR_FS_DRIVER_OPEN        0x64u       /* vtable: open(cb, path, mode) */
#define PRO_SCR_FW_FS_WRITE           0x012B3258u
#define PRO_SCR_FW_FS_CLOSE           0x012B3320u
#define PRO_SCR_FW_SLEEP_MS           0x012B60A4u
#define PRO_SCR_FS_MODE_CREATE_WRITE  3u
#define PRO_SCR_FS_POLL_MAX           200u /* 200 * 10 ms = 2.0 s bounded timeout */
#define PRO_SCR_FS_POLL_MS            10u
/* No new write after this time, in 10 ms ticks: the menus stand still until the file is closed. */
#define PRO_SCR_LIMIT                 500u

#ifdef PRO_FEATURE_TESTS
/* The HIL build also keeps the private movie allocation rehearsal in RAM.
 * Write two 1024-pixel rows per batch. A full-width row must always fit. */
#define PRO_SCR_CHUNK_BYTES           6144u
#else
#define PRO_SCR_CHUNK_BYTES           12288u
#endif
_Static_assert(3u * PRO_SCR_MAX_W + 3u <= PRO_SCR_CHUNK_BYTES, "BMP row exceeds buffer");

static u8  s_scr_chunk_buf[PRO_SCR_CHUNK_BYTES];
static u16 s_scr_next_idx;
static volatile u32 s_scr_busy;

static inline void scr_put_le16(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
}

static inline void scr_put_le32(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
    p[2] = (u8)((v >> 16) & 0xFFu);
    p[3] = (u8)((v >> 24) & 0xFFu);
}

static inline u8 scr_clamp_u8(i32 v) {
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (u8)v;
}

static inline u8 scr_blend_u8(u32 fg, u32 bg, u32 a) {
    if (a == 255u) return (u8)fg;
    if (a == 0u) return (u8)bg;
    return (u8)((fg * a + bg * (255u - a) + 127u) / 255u);
}

static void scr_clean_dcache(const void *ptr, u32 len) {
#if defined(__arm__) && !defined(PRO_FN_HOST_TEST)
    if (!ptr || len == 0u) return;
    u32 sctlr;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    if ((sctlr & 0x4u) == 0u) {
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    u32 start = (u32)(uintptr_t)ptr;
    u32 cur = start & ~63u;
    u32 end = start + len;
    if (end < start) end = 0xFFFFFFFFu;
    __asm__ volatile("dmb sy" ::: "memory");
    while (cur < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(cur) : "memory");
        if (cur >= 0xFFFFFFC0u) break;
        cur += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)ptr;
    (void)len;
#endif
}

void gfx_pro_screenshot_format_path(u32 idx, char out[16]) {
    if (!out) return;
    if (idx < 1u || idx > PRO_SCR_MAX_INDEX) idx = 1u;
    /* "A:\SCR_0001.BMP\0" (15 chars + NUL) */
    out[0]  = 'A';
    out[1]  = ':';
    out[2]  = '\\';
    out[3]  = 'S';
    out[4]  = 'C';
    out[5]  = 'R';
    out[6]  = '_';
    out[7]  = (char)('0' + ((idx / 1000u) % 10u));
    out[8]  = (char)('0' + ((idx / 100u) % 10u));
    out[9]  = (char)('0' + ((idx / 10u) % 10u));
    out[10] = (char)('0' + (idx % 10u));
    out[11] = '.';
    out[12] = 'B';
    out[13] = 'M';
    out[14] = 'P';
    out[15] = '\0';
}

static void scr_build_bmp_header(u8 hdr[54], u32 w, u32 h, u32 row_bytes) {
    fbs_memclr(hdr, 54u);
    u32 img_bytes = row_bytes * h;
    u32 file_bytes = 54u + img_bytes;
    /* BITMAPFILEHEADER (14 B) */
    hdr[0] = 'B';
    hdr[1] = 'M';
    scr_put_le32(hdr + 2, file_bytes);
    scr_put_le32(hdr + 10, 54u);
    /* BITMAPINFOHEADER (40 B, bottom-up 24-bit BI_RGB) */
    scr_put_le32(hdr + 14, 40u);
    scr_put_le32(hdr + 18, w);
    scr_put_le32(hdr + 22, h);
    scr_put_le16(hdr + 26, 1u);
    scr_put_le16(hdr + 28, 24u);
    scr_put_le32(hdr + 30, 0u);
    scr_put_le32(hdr + 34, img_bytes);
}

static void scr_fill_row_bgr(const ProScreenshotPlane *src, u32 y, u8 *dst_bgr, u32 row_bytes) {
    const u32 w = src->osd_w;
    const u32 *osd_row = src->osd_abgr + y * src->osd_stride_px;
    const u8 *vid_row = (const u8 *)0;
    u32 vid_w = 0u;
    if (src->vid_active && src->vid_yycbcr &&
        src->vid_w >= 16u && src->vid_h >= 16u &&
        src->vid_stride_bytes >= src->vid_w * 2u) {
        u32 vy = (y * src->vid_h) / src->osd_h;
        if (vy >= src->vid_h) vy = src->vid_h - 1u;
        vid_row = src->vid_yycbcr + vy * src->vid_stride_bytes;
        vid_w = src->vid_w;
    }

    for (u32 x = 0u; x < w; x++) {
        /* XP4 ABGR8888: byte0=A, byte1=B, byte2=G, byte3=R */
        u32 px = osd_row[x];
        u32 a = px & 0xFFu;
        u32 b = (px >> 8) & 0xFFu;
        u32 g = (px >> 16) & 0xFFu;
        u32 r = (px >> 24) & 0xFFu;

        u32 vr = 0u, vg = 0u, vb = 0u;
        if (vid_row && a < 255u) {
            u32 vx = (x * vid_w) / w;
            if (vx >= vid_w) vx = vid_w - 1u;
            /* Native XP4 YyCbCr422 pair: [Y0, Y1, Cb, Cr] */
            const u8 *pair = vid_row + ((vx & ~1u) * 2u);
            i32 yy = (i32)pair[vx & 1u];
            i32 cb = (i32)pair[2] - 128;
            i32 cr = (i32)pair[3] - 128;
            vr = (u32)scr_clamp_u8(yy + ((179 * cr + 64) >> 7));
            vg = (u32)scr_clamp_u8(yy + ((-44 * cb - 91 * cr + 64) >> 7));
            vb = (u32)scr_clamp_u8(yy + ((227 * cb + 64) >> 7));
        }

        u32 off = x * 3u;
        dst_bgr[off + 0u] = scr_blend_u8(b, vb, a);
        dst_bgr[off + 1u] = scr_blend_u8(g, vg, a);
        dst_bgr[off + 2u] = scr_blend_u8(r, vr, a);
    }

    for (u32 p = w * 3u; p < row_bytes; p++) {
        dst_bgr[p] = 0u;
    }
}

u32 gfx_pro_screenshot_write_bmp(
    const ProScreenshotPlane *src,
    const char *path,
    const ProScreenshotFsOps *fs
) {
    if (!src || !src->osd_abgr || !path || !fs ||
        !fs->open_fn || !fs->write_fn || !fs->close_fn) {
        return 0u;
    }
    if (src->osd_w < 16u || src->osd_w > PRO_SCR_MAX_W ||
        src->osd_h < 16u || src->osd_h > PRO_SCR_MAX_H ||
        src->osd_stride_px < src->osd_w) {
        return 0u;
    }
    u32 row_bytes = (src->osd_w * 3u + 3u) & ~3u;
    if (row_bytes > PRO_SCR_CHUNK_BYTES) {
        return 0u;
    }

    u32 fh = fs->open_fn(path, PRO_SCR_FS_MODE_CREATE_WRITE);
    if (fh == 0u) {
        return 0u;
    }

    u32 ok = 1u;
    u8 *buf = s_scr_chunk_buf;
    u32 buf_bytes = PRO_SCR_CHUNK_BYTES;
    if (fs->buf && fs->buf_bytes > PRO_SCR_CHUNK_BYTES) { buf = fs->buf; buf_bytes = fs->buf_bytes; }
    scr_build_bmp_header(buf, src->osd_w, src->osd_h, row_bytes);
    scr_clean_dcache(buf, 54u);
    if (fs->write_fn(fh, 54u, buf) != 0) {
        ok = 0u;
    }

    /* Stream bottom-up scanlines (y = H-1 .. 0), as many as fit */
    u32 rows_per_chunk = buf_bytes / row_bytes;
    if (rows_per_chunk == 0u) rows_per_chunk = 1u;
    u32 y_rem = src->osd_h;
    while (ok && y_rem > 0u) {
        u32 batch = (y_rem < rows_per_chunk) ? y_rem : rows_per_chunk;
        u32 chunk_len = 0u;
        for (u32 i = 0u; i < batch; i++) {
            u32 src_y = y_rem - 1u - i;
            scr_fill_row_bgr(src, src_y, buf + chunk_len, row_bytes);
            chunk_len += row_bytes;
        }
        scr_clean_dcache(buf, chunk_len);
        if (fs->write_fn(fh, chunk_len, buf) != 0) {
            ok = 0u;
            break;
        }
        y_rem -= batch;
    }

    if (fs->close_fn(fh) != 0) {
        ok = 0u;
    }
    return ok;
}

u32 gfx_pro_scr_drive_ready_eval(u32 mount_state, i32 slot_idx, u32 vtable_ptr) {
    if (mount_state != PRO_SCR_FS_MOUNTED_READY) return 0u;
    if (slot_idx != 0 && slot_idx != 1) return 0u;
    if (vtable_ptr == 0u) return 0u;
    return 1u;
}

#if defined(__arm__) && !defined(PRO_FN_HOST_TEST)
typedef void (*scr_fs_cb_t)(i32 status, u32 aux);
static volatile u8  s_scr_fs_done;
static volatile i32 s_scr_fs_status;
/* As in the LUT reader: a call that timed out can still be answered later, and nothing
 * is known that cancels it. Its answer would then count for the next call. So after a
 * time-out nothing more is opened or written, and path and buffer are not used again.
 * The close is still sent: the card may answer late, and then the file is not left open. */
static u32 s_scr_fs_retired;
static char s_scr_path[16];
static u32 s_scr_start;

/* P0 safety pre-check: stock fs_open (0x012B30B4) infinite-loops at 0x012B318C
 * (`b .`) if the drive slot is unmounted (-1). Always gate with 0x012B2664 == 4
 * AND verify slot_map / vtable pointers before invoking fs_open! */
static u32 scr_fw_drive_ready(u32 drive_char) {
    if (drive_char != (u32)'A' && drive_char != (u32)'B') {
        return 0u;
    }
    u32 mount_state = ((u32 (*)(u32))PRO_SCR_FW_FS_MOUNT_STATE)(drive_char);
    i32 slot_idx = *(volatile const i32 *)(PRO_SCR_FS_SLOT_MAP_ADDR + (drive_char - (u32)'A') * 4u);
    u32 vtable_ptr = (slot_idx == 0 || slot_idx == 1)
        ? *(volatile const u32 *)(PRO_SCR_FS_VTABLE_TBL_ADDR + (u32)slot_idx * 4u)
        : 0u;
    return gfx_pro_scr_drive_ready_eval(mount_state, slot_idx, vtable_ptr);
}

static void scr_fs_cb(i32 status, u32 aux __attribute__((unused))) {
    s_scr_fs_status = status;
    __asm__ volatile("dmb sy" ::: "memory");
    s_scr_fs_done = 1u;
}

static i32 scr_fs_wait(void) {
    void (*sleep_ms)(u32) = (void (*)(u32))PRO_SCR_FW_SLEEP_MS;
    for (u32 t = 0u; t < PRO_SCR_FS_POLL_MAX; t++) {
        if (s_scr_fs_done != 0u) {
            __asm__ volatile("dmb sy" ::: "memory");
            return s_scr_fs_status;
        }
        sleep_ms(PRO_SCR_FS_POLL_MS);
    }
    s_scr_fs_retired = 1u;
    g_pro_card_stuck = 1u;
    return -1;
}

static u32 scr_fw_open(const char *path, u32 mode) {
    if (s_scr_fs_retired || !path || !scr_fw_drive_ready((u32)(u8)path[0])) {
        return 0u; /* Fail-closed before fs_open: avoids 0x012B318C hang! */
    }
    /* Call the card driver itself. Stock's wrapper 0x012B30B4 treats every file opened for
     * writing as a photo: outside DCIM it sets the last file number to 0 (0x012A52DC). It
     * hands on the driver's file handle as it is. */
    i32 slot = *(volatile const i32 *)(PRO_SCR_FS_SLOT_MAP_ADDR + ((u32)(u8)path[0] - (u32)'A') * 4u);
    u32 driver = *(volatile const u32 *)(PRO_SCR_FS_VTABLE_TBL_ADDR + (u32)slot * 4u);
    u32 (*fw_open)(scr_fs_cb_t, const char *, u32) =
        *(u32 (*const *)(scr_fs_cb_t, const char *, u32))(uintptr_t)(driver + PRO_SCR_FS_DRIVER_OPEN);
    if (!pro_card_take()) return 0u;                       /* another file of ours is open */
    s_scr_fs_done = 0u;
    s_scr_fs_status = -1;
    __asm__ volatile("dmb sy" ::: "memory");
    u32 fh = fw_open(scr_fs_cb, path, mode);
    i32 rc = scr_fs_wait();
    if (rc != 0 || fh == 0u) {
        if (rc == 0) g_pro_card_stuck = 1u;                /* open, but nobody can close it */
        else if (!s_scr_fs_retired) pro_card_give();
        return 0u;
    }
    return fh;
}

static u32 scr_ticks(void) { return *(volatile const u32 *)0x0005C104u; }

static i32 scr_fw_write(u32 fh, u32 len, const void *buf) {
    /* Too late: no call is made, so the file can still be closed. */
    if (s_scr_fs_retired || scr_ticks() - s_scr_start > PRO_SCR_LIMIT) return -1;
    i32 (*fw_write)(scr_fs_cb_t, u32, u32, const void *) =
        (i32 (*)(scr_fs_cb_t, u32, u32, const void *))PRO_SCR_FW_FS_WRITE;
    s_scr_fs_done = 0u;
    s_scr_fs_status = -1;
    __asm__ volatile("dmb sy" ::: "memory");
    (void)fw_write(scr_fs_cb, fh, len, buf);
    return scr_fs_wait();
}

static i32 scr_fw_close(u32 fh) {
    i32 (*fw_close)(scr_fs_cb_t, u32, u32, u32) =
        (i32 (*)(scr_fs_cb_t, u32, u32, u32))PRO_SCR_FW_FS_CLOSE;
    s_scr_fs_done = 0u;
    s_scr_fs_status = -1;
    __asm__ volatile("dmb sy" ::: "memory");
    (void)fw_close(scr_fs_cb, fh, 0u, 0u);
    i32 rc = scr_fs_wait();
    if (rc == 0 && !s_scr_fs_retired) pro_card_give();
    else g_pro_card_stuck = 1u;                            /* the file may still be open */
    return rc;
}

static u32 scr_valid_sdram_span(u32 hi, u32 lo, u32 align_mask, u32 bytes) {
    if (hi != 0u || (lo & align_mask) != 0u) return 0u;
    if (lo < PRO_SCR_SDRAM_MIN || bytes == 0u) return 0u;
    u64 end = (u64)lo + (u64)bytes;
    return (end <= (u64)PRO_SCR_SDRAM_MAX) ? 1u : 0u;
}
#endif

u32 gfx_pro_screenshot_to_sd(void) {
#if defined(__arm__) && !defined(PRO_FN_HOST_TEST)
    if (!pro_card_free() || !scr_fw_drive_ready((u32)'A')) {
        return 0u; /* Slot 1 empty/unmounted: fail-closed before fs_open! */
    }
    if (__atomic_exchange_n(&s_scr_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return 0u;
    }

    u32 ok = 0u;
    volatile u32 *lcdc1 = (volatile u32 *)PRO_SCR_LCDC1_BASE;
    u32 layer_en = lcdc1[PRO_SCR_LCDC_LAYER_EN];
    if ((layer_en & 0x1000u) != 0u) {
        u32 pic_hi     = lcdc1[PRO_SCR_LCDC_PIC_HI];
        u32 pic_lo     = lcdc1[PRO_SCR_LCDC_PIC_LO];
        u32 pic_stride = lcdc1[PRO_SCR_LCDC_PIC_PITCH] & 0xFFFu;
        u32 pic_sz     = lcdc1[PRO_SCR_LCDC_PIC_SZ];
        u32 pic_w      = pic_sz & 0xFFFu;
        u32 pic_h      = (pic_sz >> 16) & 0xFFFu;

        if (pic_w >= 16u && pic_w <= PRO_SCR_MAX_W &&
            pic_h >= 16u && pic_h <= PRO_SCR_MAX_H &&
            pic_stride >= pic_w &&
            scr_valid_sdram_span(pic_hi, pic_lo, 3u, pic_stride * pic_h * 4u)) {
            ProScreenshotPlane plane;
            fbs_memclr(&plane, (u32)sizeof(plane));
            plane.osd_abgr      = (const u32 *)(uintptr_t)pic_lo;
            plane.osd_w         = pic_w;
            plane.osd_h         = pic_h;
            plane.osd_stride_px = pic_stride;

            if ((layer_en & 0x10u) != 0u) {
                u32 vid_hi     = lcdc1[PRO_SCR_LCDC_VID_HI];
                u32 vid_lo     = lcdc1[PRO_SCR_LCDC_VID_LO];
                u32 vid_stride = (lcdc1[PRO_SCR_LCDC_VID_PITCH] & 0xFFFu) * 8u;
                u32 vid_sz     = lcdc1[PRO_SCR_LCDC_VID_SZ];
                u32 vid_w      = vid_sz & 0xFFFu;
                u32 vid_h      = (vid_sz >> 16) & 0xFFFu;
                if (vid_w >= 16u && vid_w <= PRO_SCR_MAX_VID_W &&
                    vid_h >= 16u && vid_h <= PRO_SCR_MAX_VID_H &&
                    vid_stride >= vid_w * 2u &&
                    scr_valid_sdram_span(vid_hi, vid_lo, 7u, vid_stride * vid_h)) {
                    plane.vid_yycbcr       = (const u8 *)(uintptr_t)vid_lo;
                    plane.vid_w            = vid_w;
                    plane.vid_h            = vid_h;
                    plane.vid_stride_bytes = vid_stride;
                    plane.vid_active       = 1u;
                }
            }

            u32 idx = (u32)s_scr_next_idx;
            if (idx < 1u || idx > PRO_SCR_MAX_INDEX) idx = 1u;
            gfx_pro_screenshot_format_path(idx, s_scr_path);

            ProScreenshotFsOps fs;
            fs.open_fn     = scr_fw_open;
            fs.write_fn    = scr_fw_write;
            fs.close_fn    = scr_fw_close;
            fs.sleep_ms_fn = (void (*)(u32))PRO_SCR_FW_SLEEP_MS;
            /* Larger pieces need memory from the shared service, which has no call for it yet. */
            fs.buf         = (u8 *)0;
            fs.buf_bytes   = 0u;
            s_scr_start    = scr_ticks();

            __asm__ volatile("dmb sy" ::: "memory");
            ok = gfx_pro_screenshot_write_bmp(&plane, s_scr_path, &fs);
            if (ok != 0u) {
                s_scr_next_idx = (u16)((idx >= PRO_SCR_MAX_INDEX) ? 1u : (idx + 1u));
            }
        }
    }

    __atomic_store_n(&s_scr_busy, 0u, __ATOMIC_RELEASE);
    return ok;
#else
    (void)s_scr_next_idx;
    (void)s_scr_busy;
    return 0u;
#endif
}

/* Native shortcut option -> action ID. The active slot, never the stock
 * function number, identifies the button at this dispatch site. */
static u32 fn1_action(u32 menu_val, u32 slot) {
    if (slot != PRO_FN_SCREENSHOT_DEFAULT_SLOT) return 0u;
    switch (menu_val) {
        case PRO_SCR_MENU_SCREENSHOT_FN: return PRO_FN_ID_SCREENSHOT;
        case PRO_SCR_MENU_THEME: return PRO_FN_ID_GLASS_EFFECT;
        case PRO_SCR_MENU_STARLIGHT: return PRO_FN_ID_STARLIGHT_MODE;
        case PRO_SCR_MENU_SURROUND: return PRO_FN_ID_SURROUND_VIEW;
        default: return 0u;
    }
}

u32 gfx_pro_fn_tramp_eval_state(
    ProFnState *st,
    u32 menu_val,
    u32 btn_slot,
    u32 stock_func_id,
    ProFnDispatchResult *out
) {
    (void)stock_func_id;
    return gfx_pro_fn_dispatch(st, fn1_action(menu_val, btn_slot), out);
}

#if defined(__arm__) || defined(PRO_FN_HOST_TEST)
/* Read the current native selection on every press. This keeps manual menu
 * edits and slot changes authoritative without maintaining a second state. */
static u32 fn1_handle(u32 slot, u32 (*screenshot)(void)) {
    if (slot != PRO_FN_SCREENSHOT_DEFAULT_SLOT) return 0u;
    u32 action = fn1_action(gfx_pro_native_menus_get_val(PRO_MENU_PRO_FN_SHORTCUTS), slot);
    u32 id;
    switch (action) {
        case PRO_FN_ID_SCREENSHOT:
            if (!FN_BOX_SHOWN()) {   /* never with our own box in the picture */
                u32 saved = screenshot() != 0u;
                FN_SAY(0u, saved);
                (void)saved;
            }
            return 1u; /* A missing card must not trigger a second stock action. */
        case PRO_FN_ID_GLASS_EFFECT:   id = PRO_MENU_GLASS_EFFECT; break;
        case PRO_FN_ID_STARLIGHT_MODE: id = PRO_MENU_STARLIGHT_MODE; break;
        case PRO_FN_ID_SURROUND_VIEW:  id = PRO_MENU_SURROUND_VIEW; break;
        default: return 0u;
    }
    u32 count = id == PRO_MENU_SURROUND_VIEW ? FN_SURROUND_COUNT : 2u;
    u32 current = gfx_pro_native_menus_get_val(id);
    if (current >= count) return 0u;
    u32 next = current + 1u == count ? 0u : current + 1u;
    if (!gfx_pro_hook_menu_commit((u16)(PRO_DGRP_BASE + id), next)) return 0u;
    /* A choice can be refused, so say only what was really saved. */
    if (gfx_pro_native_menus_get_val(id) == next) FN_SAY(id, next);
    return 1u;
}
#endif

#if defined(__arm__) && !defined(PRO_FN_HOST_TEST)
__attribute__((naked)) static u32 stock_fn_dispatch_replay(u32 evt_ctx __attribute__((unused))) {
    __asm__ volatile(
        "push {r4, r5, r11, lr}\n\t"
        "ldr  pc, [pc, #-4]\n\t"
        ".word 0x020DEBCC\n\t"
    );
}

extern void gfx_pro_assist_refresh(void);

/* Hook @ 0x020DEBC8 (exp_orig = 0xE92D4830) */
__attribute__((used)) u32 gfx_pro_tramp_fn_dispatch(u32 evt_ctx) {
    u32 slot = *(volatile const u8 *)PRO_FN_ACTIVE_SLOT_ADDR;
    if (fn1_handle(slot, gfx_pro_screenshot_to_sd)) {
        gfx_pro_assist_refresh();
        return 0u; /* Matches stock 0x020E0BE4 handled return value */
    }
    return stock_fn_dispatch_replay(evt_ctx);
}
#endif

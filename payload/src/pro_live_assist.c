/* SPDX-License-Identifier: GPL-2.0-only
 * Live View assists for GFX100S 2.13. See docs/LIVE_ASSIST.md.
 *
 * Four stock calls are used. With every option off, each does the stock call
 * and nothing else.
 *
 * gfx_pro_assist_clear replaces the BL at 01281408 in the vglib task, where
 * stock clears the whole back buffer before it draws its own widgets. Frames
 * drawn here therefore sit below the stock icons, are complete before the
 * buffer is shown, and cost no display interrupt time. All drawing is done
 * by the stock vgClear, the call stock itself uses for rectangles.
 *
 * gfx_pro_assist_video replaces the BL at 0126961C, the last video geometry
 * write of each LCDC1 commit. Shadow registers stay stock, so the next commit
 * after an option is turned off restores the panel.
 *
 * gfx_pro_assist_wait replaces the BL at 01281780, where the vglib task waits
 * for its next message. Stock composes only when a UI value changes. While an
 * overlay is on, the wait gets a time limit, and a frame is started here if the
 * picture data is due or the overlay is not on screen yet (BACK from Setup
 * composes before Live View is ready).
 *
 * gfx_pro_assist_lock replaces the BL at 01281D8C. See own_frame. */
#include "pro_native_menus.h"
#include "pro_surround_crop.h"
#include "pro_telemetry_level_hud.h"
#include "pro_toplcd_hud.h"
#include "pro_live_assist.h"
#ifdef PRO_MOVIE_RAW
#include "pro_movie_raw.h"
#endif
#include "pro_live_tint.h"
#include "pro_ui_style.h"
#include "pro_live_zones.h"
#include "pro_play_preview.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;
#define RD8(a)  (*(const volatile u8 *)(a))
#define RD16(a) (*(const volatile u16 *)(a))
#define RD32(a) (*(const volatile u32 *)(a))

extern u32 gfx_pro_native_menus_get_val(u32 menu_id);

ProAssistState g_pro_assist;

#ifndef PRO_HOST_TEST
#define VG_SETFV ((void (*)(u32, int, const float *))0x0136ab1c)
#define VG_CLEAR ((void (*)(int, int, int, int))0x0136ba34)
#else
void VG_SETFV(u32, int, const float *);
void VG_CLEAR(int, int, int, int);
#endif
#define VG_CLEAR_COLOR 0x1121u

enum { MATTE, WHITE, GREEN, AMBER, RED, CYAN, DARK, NCOL };
/* The roles of docs/DESIGN_SYSTEM.md, R G B A. pro_live_tint gives the Starlight colour. */
static const u32 k_col[NCOL] = {
    UI_C_BACK | 0x66u, UI_C_TEXT | 255u, UI_C_LOCKED | 255u, UI_C_WARN | 255u, UI_C_ALERT | 255u, UI_C_ACTIVE | 255u, UI_C_BACK | 0xa6u,
};

/* Drawing state of one frame. Only the vglib task draws. */
static struct { int w, h, col, left; } D;
static struct { int x, y, w, h; } P;       /* picture area on the panel */

/* Sizes are written for the 1024 wide rear screen. The viewfinder is 1280. */
static int S(int v) { return v * D.w / 1024; }

static int span(int *x, int *y, int *w, int *h) {
    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < 0) { *h += *y; *y = 0; }
    if (*w > D.w - *x) *w = D.w - *x;
    if (*h > D.h - *y) *h = D.h - *y;
    if (*w <= 0 || *h <= 0 || D.left <= 0) return 0;
    D.left--;
    return 1;
}

/* v / 255 as the bits of a float, without the floating point unit. */
static u32 unit_float(u32 v) {
    if (!v) return 0;
    u32 m = v * 0x10101u, e = 126;
    while (!(m & 0x800000u)) { m <<= 1; e--; }
    return e << 23 | (m & 0x7fffffu);
}

static void ink(u32 px) {
    union { u32 u[4]; float f[4]; } c;
    for (int i = 0; i < 4; i++) c.u[i] = unit_float(px >> (24 - 8 * i) & 255);
    VG_SETFV(VG_CLEAR_COLOR, 4, c.f);
}

static void box(int c, int x, int y, int w, int h) {
    if (!span(&x, &y, &w, &h)) return;
    if (c != D.col) { D.col = c; ink(pro_live_tint(k_col[c])); }
    VG_CLEAR(x, D.h - y - h, w, h);         /* OpenVG counts rows upward */
}

/* Any colour, for the zone legend, which keeps the colours of the picture. */
static void paint(u32 rgb, int x, int y, int w, int h) {
    if (!span(&x, &y, &w, &h)) return;
    D.col = NCOL;
    ink(rgb << 8 | 255u);
    VG_CLEAR(x, D.h - y - h, w, h);
}

static void frame(int c, int x, int y, int w, int h, int t) {
    box(c, x - t, y - t, w + 2 * t, t);
    box(c, x - t, y + h, w + 2 * t, t);
    box(c, x - t, y, t, h);
    box(c, x + w, y, t, h);
}

/* The same box in rear screen sizes, measured from an anchor. */
static int AX, AY;
static void rb(int c, int x, int y, int w, int h) {
    int x0 = S(x), y0 = S(y);
    box(c, AX + x0, AY + y0, S(x + w) - x0, S(y + h) - y0);
}
static void rp(u32 rgb, int x, int y, int w, int h) {
    int x0 = S(x), y0 = S(y);
    paint(rgb, AX + x0, AY + y0, S(x + w) - x0, S(y + h) - y0);
}

/* What the wait needs to know about the last frame. */
static struct { u32 root; u16 period; u8 on; volatile u8 want; u8 drawn; u32 built, mode; } Q;   /* keep drawn at an even address */
volatile u8 pro_assist_own;   /* a frame of ours holds the lock */

static int iabs(int v) { return v < 0 ? -v : v; }
static int clampi(int v, int m) { return v > m ? m : v < -m ? -m : v; }

/* Sparse samples of the live picture, and when they were taken. */
static struct {
    u32 wave[64][2], vec[32], clip[42][2][2];
    u16 hist[64];
    short prof[2][2][128];
    u32 lo, pitch, w, h, tick_scope, tick_move;
    u8 cur, primed;
} V;

/* Refresh of the coloured picture. pic and tick_pic are written by the display
 * interrupt: the picture last shown, and when it changed. So are shown, the
 * display reads our copy, and tick_off, when that ended. */
static struct { volatile u32 pic, tick_pic, shown, tick_off; u32 tick_try, t0, row; } R;
/* Stock timer 7: counts down at 54 MHz, once round in 10 ms. */
#define PRO_TMR_CUR    0xfff3c348u
#define PRO_TMR_PERIOD 540000u
#define PRO_PASS_LIMIT 216000u          /* 4 ms */

/* ---- LCDC1 video plane ------------------------------------------------ */
#define SH(off) RD32(0x01cb1ce8u + (off))
static const u8 k_desq[5][2] = {{1, 1}, {3, 4}, {2, 3}, {5, 9}, {1, 2}};

/* 01CBFC98: stock UI mode, 3 is Live View and movie. 01CBFC9B: the mode stock
 * is about to enter, 0 when it is staying. The stock transition (0211E39C)
 * writes it before its teardown calls: 4 for Playback, 5 for Setup, 13 for
 * sleep, 14 and 15 for power-off. The mode itself changes only at the end
 * (01175BB0), so the pending byte is what stops the overlays in time.
 * 01B08A24: a menu is open. */
static int live(void) {
    return RD8(0x01cbfc98u) == 3u && !RD8(0x01cbfc9bu) && !RD8(0x01b08a24u) && (SH(8) & 0x10u);
}

/* Asleep or switching off, or about to be. */
static int going_down(void) {
    return RD8(0x01cbfc9bu) - 13u <= 2u || RD8(0x01cbfc98u) - 13u <= 2u;
}

/* Tele window on a picture w wide, after desqueeze r. */
static void pip_size(u32 w, const u8 *r, u32 *pw, u32 *ph, u32 *gap) {
    *pw = (w * PRO_PIP_W >> 10) & ~3u;
    *ph = ((w * PRO_PIP_H >> 10) * r[0] / r[1]) & ~1u;
    *gap = w * PRO_PIP_GAP >> 10;
}

void gfx_pro_assist_video(u32 reg, u32 value) {
    *(volatile u32 *)reg = value;
    if (Q.mode && SH(0x154) != R.pic) { R.pic = SH(0x154); R.tick_pic = RD32(0x0005c104u); }
    u32 plane = g_pro_assist.plane, zone = g_pro_assist.zone;
    if (gfx_pro_play_preview_show()) return;
    if (R.shown && !zone) { R.shown = 0; R.tick_off = RD32(0x0005c104u); }
    if (!(plane | zone) || !live()) return;
    volatile u32 *const L = (volatile u32 *)0xfffa9000u;
    u32 pos = SH(0x160), size = SH(0x164), step = SH(0x168);
    u32 w = size & 0xfff, h = size >> 16 & 0xfff, x = pos & 0xfff, y = pos >> 16 & 0xfff;
    u32 dx = step & 0xffff, dy = step >> 16;
    if (w < 320 || h < 240 || w > 1920 || h > 1200 || !dx || !dy || dx > 0x2000 || dy > 0x2000)
        return;
    u32 rows = h * dy >> 12, cols = w * dx >> 12;       /* source area shown */
    const u8 *r = k_desq[plane & 7u];
    u32 nh = (h * r[0] / r[1]) & ~1u;
    if (nh != h) {
        y += (h - nh) >> 1 & ~1u;
        dy = h * dy / nh;                       /* same source rows */
        h = nh;
        L[0x174 / 4] = y << 16 | x;
        L[0x178 / 4] = h << 16 | w;
        L[0x17c / 4] = dy << 16 | dx;
    }
    /* Coloured copy of the picture. A copy older than 0.6 s is not shown. */
    u32 map = zone && RD32(0x0005c104u) - V.tick_scope <= 60u ? gfx_pro_zones_map() : 0;
    if (map) {
        R.shown = 1;
        L[0x164 / 4] = 0;
        L[0x168 / 4] = map;
        L[0x16c / 4] = PRO_ZONE_MAP_W * 2 / 8;
        L[0x170 / 4] = PRO_ZONE_MAP_H << 16 | PRO_ZONE_MAP_W;
        L[0x17c / 4] = ((PRO_ZONE_MAP_H << 12) / h) << 16 | (PRO_ZONE_MAP_W << 12) / w;
    }
    u32 tele = plane >> 4;
    u32 lo = SH(0x154), pitch = SH(0x158);
    if (!tele || (SH(8) & 0x100u) || SH(0x150) || !lo || pitch > 0x400u) return;
    u32 pw, ph, gap;
    pip_size(w, r, &pw, &ph, &gap);
    u32 sx = tele == 2 ? dx >> 1 : dx * 5 / 7, sy = tele == 2 ? dy >> 1 : dy * 5 / 7;
    u32 sw = (pw * sx >> 12) & ~3u, shh = (ph * sy >> 12) & ~1u;
    u32 ox = ((cols - sw) >> 1) & ~31u, oy = (rows - shh) >> 1;
    L[0x130 / 4] = 0;
    L[0x134 / 4] = lo + oy * pitch * 8 + ox * 2;
    L[0x138 / 4] = pitch;
    L[0x13c / 4] = shh << 16 | sw;
    L[0x140 / 4] = (y + h - ph - gap) << 16 | (x + w - pw - gap);
    L[0x144 / 4] = ph << 16 | pw;
    L[0x148 / 4] = sy << 16 | sx;
    L[0x14c / 4] = 0;
    L[0x150 / 4] = 0;
    L[0x160 / 4] = 0xff;
    L[0x008 / 4] |= 0x100u;
}

/* ---- Sparse samples of the live picture -------------------------------- */

static int video_ok(void) {
    u32 size = SH(0x164), step = SH(0x168);
    V.lo = SH(0x154); V.pitch = SH(0x158) * 8;
    V.w = (size & 0xfff) * (step & 0xffff) >> 12;
    V.h = (size >> 16 & 0xfff) * (step >> 16) >> 12;
    return !SH(0x150) && V.lo >= 0x10000000u && V.lo < 0x7f000000u && !(V.lo & 7u) &&
           V.w >= 320 && V.w <= 2048 && V.h >= 240 && V.h <= 1536 &&
           V.pitch >= V.w * 2 && V.pitch <= 0x2000u;
}

/* The picture is written by hardware. Drop any copy the CPU still holds. */
static void drop(u32 a, u32 end) {
#ifdef __arm__
    for (a &= ~63u; a < end; a += 64)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)a; (void)end;
#endif
}

static void zero(void *p, u32 n) {
    volatile u32 *d = p;
    for (n /= 4; n; n--) *d++ = 0;
}

static void sample_scopes(void) {
    zero(V.wave, sizeof V.wave + sizeof V.vec + sizeof V.clip + sizeof V.hist);
    for (u32 j = 0; j < 42; j++) {
        u32 row = V.lo + (j * V.h / 42 + V.h / 84) * V.pitch;
        drop(row, row + V.w * 2);
        for (u32 i = 0; i < 64; i++) {
            u32 p = RD32(row + ((i * V.w >> 6) + (V.w >> 7)) / 2 * 4);
            u32 y = p & 255, cb = p >> 16 & 255, cr = p >> 24, b = 1u << (i & 31);
            V.wave[i][y >> 7] |= 1u << (y >> 2 & 31);
            V.vec[31 - (cr >> 3)] |= 1u << (cb >> 3);
            V.hist[y >> 2]++;
            if (y >= 250) V.clip[j][0][i >> 5] |= b;
            if (y <= 3) V.clip[j][1][i >> 5] |= b;
        }
    }
    g_pro_assist.samples++;
}

/* Shift between two profiles in 1/16 pixel. Returns 0 and clears *ok when
 * the scene has no usable detail in this direction. */
static int shift(const short *now, const short *old, int *ok) {
    u32 best = ~0u, sum = 0, s[33];
    int at = 0;
    for (int d = 0; d <= 32; d++) {
        u32 e = 0;
        for (int i = 16; i < 112; i++) e += (u32)iabs(now[i] - old[i + d - 16]);
        s[d] = e; sum += e >> 5;
        if (e < best) { best = e; at = d; }
    }
    *ok = sum > best + 1600 && sum > best * 3 / 2 && at > 0 && at < 32;
    if (!*ok) return 0;
    int a = (int)s[at - 1], c = (int)s[at + 1], den = a - 2 * (int)best + c;
    return (at - 16) * 16 + (den > 0 ? (a - c) * 8 / den : 0);
}

/* Take out the local mean, so exposure and light changes do not look like
 * movement. */
static void flatten(short *p) {
    static short t[128];
    for (int i = 0; i < 128; i++) t[i] = p[i];
    for (int i = 0; i < 128; i++) {
        int s = 0, a = i < 8 ? 0 : i > 120 ? 112 : i - 8;
        for (int k = 0; k < 16; k++) s += t[a + k];
        p[i] = (short)((t[i] * 16 - s) >> 2);
    }
}

static void sample_motion(void) {
    short (*n)[128] = V.prof[V.cur ^= 1];
    u32 edge = 0;
    zero(n, sizeof V.prof[0]);
    for (u32 r = 0; r < 8; r++) {
        u32 a = V.lo + V.h * (2 * r + 1) / 16 * V.pitch + ((V.w / 2 - 64) & ~1u) * 2;
        drop(a, a + 256);
        for (u32 i = 0; i < 128; i += 2) {
            u32 p = RD32(a + i * 2), y0 = p & 255, y1 = p >> 8 & 255;
            n[0][i] = (short)(n[0][i] + y0); n[0][i + 1] = (short)(n[0][i + 1] + y1);
            edge += (u32)iabs((int)y0 - (int)y1);
        }
    }
    for (u32 r = 0; r < 128; r++) {
        u32 a = V.lo + (V.h / 2 - 64 + r) * V.pitch;
        for (u32 c = 1; c < 16; c += 2) {
            u32 q = a + (V.w * c / 16 & ~1u) * 2;
            drop(q, q + 1);
            n[1][r] = (short)(n[1][r] + RD8(q));
        }
    }
    flatten(n[0]); flatten(n[1]);
    ProAssistState *g = &g_pro_assist;
    g->contrast = edge;
    g->peak = edge > g->peak ? edge : g->peak - (g->peak >> 7);
    if (!V.primed) { V.primed = 1; return; }
    int okx, oky;
    int dx = shift(n[0], V.prof[V.cur ^ 1][0], &okx);
    int dy = shift(n[1], V.prof[V.cur ^ 1][1], &oky);
    g->move_ok = (u8)(okx | oky << 1);
    g->dx_q4 = (short)dx; g->dy_q4 = (short)dy;
    g->yaw_q4 += dx;
    int m = okx || oky ? iabs(dx) + iabs(dy) : 64;
    g->shake_q8 += (m * 16 - g->shake_q8) / 4;
    g->steady = g->shake_q8 < 5 * 16 ? (u8)(g->steady + (g->steady < 250)) : 0;
}

/* ---- Focus -------------------------------------------------------------- */
/* Newest finished row of the stock phase-detection history. Position rises as
 * focus comes nearer. +44 is the lens now, +A94 the measured subject. */
static void read_focus(u32 now) {
    ProAssistState *g = &g_pro_assist;
    u32 idx = RD16(0x02ab3986u);
    if (idx == g->af_index) { if (now - g->af_tick > 80) g->focus_ok = 0; return; }
    u32 r = 0x02ab3994u + (idx + 199) % 200 * 0xab8u;
    int lens = (short)RD16(r + 0x44), subj = (short)RD16(r + 0xa94);
    u32 conf = RD16(r + 0xa3c), dof = RD16(r + 0x38), mm = RD16(r + 0x46), smm = RD16(r + 0xa96);
    if (RD32(0x02ab3980u) != 0x53544352u || idx >= 400 || RD16(0x02ab3986u) != idx) return;
    g->af_index = (u16)idx; g->af_tick = now;
    if (subj <= 0 || lens <= 0 || conf < 90 || conf > 1000 || !dof || dof > 512) {
        if (g->focus_ok && ++g->focus_miss > 6) g->focus_ok = 0;
        return;
    }
    int e = (subj - lens) * 16 / (int)dof;              /* 1/16 focus depth */
    e = clampi(e, 4000);
    g->defocus_q4 = (short)(g->focus_ok ? g->defocus_q4 + (e - g->defocus_q4) / 3 : e);
    g->focus_ok = 1; g->focus_miss = 0;
    g->lens_mm = (u16)mm; g->subject_mm = (u16)smm;
}

/* 0 to 9 and a point, 3x5, drawn by tools/gen_artwork.py. Bit 0 is the top left. */
static const u16 k_font[11] = {
    0x7B6F, 0x749A, 0x73E7, 0x79A7, 0x49ED, 0x79CF, 0x7BC9, 0x24A7, 0x7BEF, 0x49EF, 0x2000,
};
static int digit(int x, int y, u32 n) {       /* 12 by 20, and 15 by 25 in the viewfinder */
    int k = S(4);
    for (u32 r = 0; r < 5; r++)
        for (u32 c = 0, b = k_font[n] >> 3 * r & 7; c < 3; c++)
            if (b >> c & 1) {
                u32 e = c;
                while (e < 2 && b >> (e + 1) & 1) e++;
                box(WHITE, x + (int)c * k, y + (int)r * k, (int)(e - c + 1) * k, k);
                c = e;
            }
    return x + 4 * k;
}
static void metres(int x, int y, u32 mm) {
    box(DARK, x - S(6), y - S(6), S(92), S(32));
    if (mm < 2 || mm >= 60000) {                           /* beyond the scale */
        box(WHITE, x, y + S(8), S(40), S(4)); return;
    }
    u32 cm = mm / 10, m = cm / 100;
    if (m > 9) x = digit(x, y, m / 10);
    x = digit(x, y, m % 10); x = digit(x, y, 10) - S(4);
    x = digit(x, y, cm / 10 % 10); digit(x, y, cm % 10);
}

static void arrow(int c, int x, int y, int dir) {
    int k = S(3);
    for (int i = 0; i < 6; i++) box(c, x + dir * i * k, y - (5 - i) * k, k, (10 - 2 * i) * k);
}

static void draw_focus(u32 opt, u32 now) {
    ProAssistState *g = &g_pro_assist;
    if (RD8(0x01c97f22u)) return;                          /* manual focus only */
    read_focus(now);
    int cx = P.x + P.w / 2, y = D.h * 288 / 768;   /* clear of the stock distance scale */
    if (g->focus_ok) {
        int e = g->defocus_q4, a = iabs(e), n = a <= 24 ? 0 : a <= 64 ? 1 : a <= 200 ? 2 : 3;
        AX = cx; AY = y;
        rb(n ? DARK : GREEN, -18, -8, 36, 16);
        if (n) frame(WHITE, cx - S(16), y - S(6), 2 * S(16), 2 * S(6), 2);
        /* Left arrows, focus nearer. Right arrows, focus farther. */
        for (int i = 0; i < n; i++)
            arrow(n == 1 ? AMBER : WHITE, e > 0 ? cx - S(36) - i * S(26) : cx + S(34) + i * S(26), y, e > 0 ? -1 : 1);
        if (opt == 2) { metres(cx - S(220), y - S(10), g->lens_mm); metres(cx + S(140), y - S(10), g->subject_mm); }
    } else if (g->peak > 200) {                             /* sharpness against its recent best */
        int f = (int)(g->contrast * 100 / g->peak);
        AX = cx; AY = y;
        rb(DARK, -52, -8, 104, 16);
        rb(f > 94 ? GREEN : AMBER, -50, -6, f, 12);
    }
}

/* ---- Overlays ------------------------------------------------------------ */
static const u8 k_surround[9] = {0, PRO_ASPECT_65_24, PRO_ASPECT_17_6, PRO_ASPECT_3_4, PRO_ASPECT_7_6,
                                 PRO_ASPECT_5_4, PRO_ASPECT_1_1, PRO_ASPECT_239_100, PRO_ASPECT_3_2};
static void draw_surround(u32 v) {
    ProSurroundCropRect r;
    if (v > 8 || !pro_surround_calc_rect(P.w, P.h, k_surround[v], v == 8, &r) || !r.is_cropped) return;
    int x = r.fb_x0, y = r.fb_y0, w = r.fb_x1 - x, h = r.fb_y1 - y;
    x += P.x; y += P.y;
    if (v != 8) {
        box(MATTE, P.x, P.y, P.w, y - P.y);
        box(MATTE, P.x, y + h, P.w, P.y + P.h - y - h);
        box(MATTE, P.x, y, x - P.x, h);
        box(MATTE, x + w, y, P.x + P.w - x - w, h);
    }
    frame(WHITE, x, y, w, h, 2);
    for (int i = 0; i < 4; i++) {
        int t = S(4), n = S(24), rx = i & 1 ? x + w : x - t, ry = i & 2 ? y + h : y - t;
        box(WHITE, i & 1 ? rx + t - n : rx, ry, n, t);
        box(WHITE, rx, i & 2 ? ry + t - n : ry, t, n);
    }
}

static void runs(int c, const u32 *bits, int n, int x, int y, int sx, int sy, int vert) {
    for (int i = 0; i < n; i++)
        if (bits[i >> 5] >> (i & 31) & 1) {
            int e = i;
            while (e + 1 < n && bits[(e + 1) >> 5] >> ((e + 1) & 31) & 1) e++;
            if (vert) rb(c, x, y - (e + 1) * sy, sx, (e - i + 1) * sy);
            else rb(c, x + i * sx, y, (e - i + 1) * sx, sy);
            i = e;
        }
}

static void draw_scopes(u32 v) {
    int x = 0;
    if (v == 4) {                                            /* clipped areas */
        for (int j = 0; j < 42; j++)
            for (int k = 0; k < 2; k++)
                for (int i = 0; i < 64; i++)
                    if (V.clip[j][k][i >> 5] >> (i & 31) & 1) {
                        int e = i, x0 = P.x + i * P.w / 64;
                        while (e < 63 && V.clip[j][k][(e + 1) >> 5] >> ((e + 1) & 31) & 1) e++;
                        box(k ? CYAN : RED, x0, P.y + j * P.h / 42, P.x + (e + 1) * P.w / 64 - x0, S(6));
                        i = e;
                    }
        return;
    }
    AX = S(72); AY = D.h * 5 / 6;    /* between the exposure scale and the bottom row */
    if (v == 1 || v == 5) {
        rb(DARK, x, -132, 256, 132);
        for (int i = 0; i < 64; i++) runs(GREEN, V.wave[i], 64, x + i * 4, -2, 3, 2, 1);
        rb(WHITE, x, -130, 256, 1);
        rb(WHITE, x, -66, 256, 1);
        x += 272;
    }
    if (v == 2 || v == 5) {
        rb(DARK, x, -132, 132, 132);
        rb(WHITE, x + 65, -132, 1, 132); rb(WHITE, x, -66, 132, 1);
        for (int j = 0; j < 32; j++) runs(CYAN, &V.vec[j], 32, x + 2, -130 + j * 4, 4, 4, 0);
        for (int i = 0; i < 6; i++) {                        /* 75% bar targets, BT.601 */
            static const u8 t[6][2] = {{100, 212}, {72, 58}, {212, 114}, {156, 44}, {184, 198}, {44, 142}};
            frame(AMBER, AX + S(x + 2 + t[i][0] / 2 - 3), AY + S(-2 - t[i][1] / 2 - 3), S(6), S(6), 1);
        }
        x += 148;
    }
    if (v == 3 || v == 5) {
        u32 top = 1;
        for (int i = 0; i < 64; i++) if (V.hist[i] > top) top = V.hist[i];
        rb(DARK, x, -132, 256, 132);
        for (int i = 0; i < 64; i++)
            if (V.hist[i])
                rb(i == 63 ? RED : i ? WHITE : CYAN, x + i * 4, -2 - (int)(V.hist[i] * 124u / top) - 1,
                   3, (int)(V.hist[i] * 124u / top) + 1);
    }
}

/* Whole number, 0 to 999. */
static void number(int x, int y, u32 n) {
    if (n > 99) x = digit(x, y, n / 100);
    if (n > 9) x = digit(x, y, n / 10 % 10);
    digit(x, y, n % 10);
}

/* The strip keeps the colours of the picture in every theme. Numbers and
 * marks follow the theme. */
static void draw_zones(u32 v) {
    const ProZoneState *z = &g_pro_zones;
    AX = S(72); AY = D.h * 5 / 6;
    if (!z->block || (v == PRO_SCOPE_EV && !z->known)) {        /* no memory, or stops not known: "--", picture left as is */
        rb(DARK, 0, -60, 60, 60);
        rb(WHITE, 14, -32, 12, 4); rb(WHITE, 34, -32, 12, 4);
        return;
    }
    if (v == PRO_SCOPE_EV) {
        rb(DARK, 0, -60, 616, 60);
        for (int i = -PRO_EV_SPAN; i <= PRO_EV_SPAN; i++) {
            int x = 8 + (i + PRO_EV_SPAN) * 44;
            rp(gfx_pro_zones_ev_rgb(i), x, -50, 42, 18);
            if (i) {
                rb(WHITE, x + 7, -18, 12, 4);
                if (i > 0) rb(WHITE, x + 11, -22, 4, 12);
            } else rb(WHITE, x, -56, 42, 4);    /* middle grey */
            digit(AX + S(x + (i ? 23 : 15)), AY + S(-26), (u32)iabs(i));
        }
        rp(0xffffffu, 580, -50, 28, 18);       /* sensor full */
        return;
    }
    rb(DARK, 0, -60, 528, 60);
    for (int i = 0; i < 64; i++) {
        int e = i;
        u32 c = gfx_pro_zones_rgb((u32)i * 4 + 2);
        while (e < 63 && gfx_pro_zones_rgb((u32)e * 4 + 6) == c) e++;
        rp(c, 8 + i * 8, -50, (e - i + 1) * 8, 18);
        i = e;
    }
    number(AX + S(8), AY + S(-26), 0);
    number(AX + S(520 - 44), AY + S(-26), 100);
    if (z->known) {
        int g = (int)z->grey * 2;
        rb(WHITE, 8 + g - 1, -56, 3, 4);
        if (g > 48 && g < 430) number(AX + S(8 + g - 14), AY + S(-26), (z->grey * 100u + 127) / 255);
    }
}

/* Tangent of 1/100 degrees in Q16, third order. Good to 1% below 30 degrees. */
static int tan_q16(int cd) {
    int r = clampi(cd, 3000) * 1144 / 100, r8 = r >> 8;
    return r + ((r8 * r8 >> 8) * r8 >> 8) * 256 / 3;
}

/* Focal length from the fitted GF prime, 0 if unknown. */
static u32 focal(void) {
    const volatile u8 *p = (const volatile u8 *)0x0552803au;
    u32 f = 0;
    if (p[0] != 'G' || p[1] != 'F') return 0;
    for (p += 2; *p >= '0' && *p <= '9' && f < 1000; p++) f = f * 10 + *p - '0';
    return *p == 'm' && f >= 10 && f <= 1000 ? f : 0;
}

static void draw_keystone(u32 opt, u32 f) {
    ProImuSample m;
    pro_telem_read_fw_level_sample(&m, 0, 16u, 0u);
    if (!m.accel_valid || !f || iabs(m.roll_cdeg) > 3000) return;   /* landscape hold */
    int tp = tan_q16(m.pitch_cdeg), tr = tan_q16(m.roll_cdeg);
    /* 43.8 mm across the picture. k is tan(pitch) per panel row, Q20. */
    int k = tp * 438 / (int)(f * 10) * 16 / P.w, cx = P.x + P.w / 2, cy = P.y + P.h / 2;
    int c = iabs(m.pitch_cdeg) < 50 && iabs(m.roll_cdeg) < 50 ? GREEN : AMBER;
    if (opt == 1) {
        for (int side = -1; side <= 1; side += 2)
            for (int i = 0; i < 16; i++) {
                int v = P.h / 2 - (2 * i + 1) * P.h / 32;           /* rows above centre */
                int u = side * P.w * 35 / 100;
                u -= (u * v >> 4) * k >> 16;
                u += v * (tr >> 4) >> 12;
                box(c, cx + u - 1, cy - v - P.h / 64, 3, P.h / 32);
                if (!(i & 3)) box(WHITE, cx + side * P.w * 35 / 100, cy - v - S(8), 1, S(16));
            }
    } else {
        int s = 4096 + (iabs(k) * (P.h / 2) >> 8), w = (P.w << 12) / s, h = (P.h << 12) / s;
        frame(c, cx - w / 2, cy - h / 2, w - 4, h - 4, 2);
    }
}

static void draw_steady(u32 opt) {
    const ProAssistState *g = &g_pro_assist;
    int cx = P.x + P.w / 2, cy = P.y + P.h / 2, s = clampi(g->shake_q8, 1024) / 16;
    int c = !g->move_ok ? WHITE : s < 5 ? GREEN : s < 16 ? AMBER : RED;
    box(WHITE, cx - S(60), cy, S(40), 1); box(WHITE, cx + S(21), cy, S(40), 1);
    box(WHITE, cx, cy - S(60), 1, S(40)); box(WHITE, cx, cy + S(21), 1, S(40));
    int q = S(12 + s);
    frame(c, cx - q, cy - q, 2 * q + 1, 2 * q + 1, 2);
    q = S(3);
    box(c, cx - q + S(clampi(g->dx_q4, 64)), cy - q + S(clampi(g->dy_q4, 64)), 2 * q + 1, 2 * q + 1);
    if (opt == 2 && g->steady > 8) frame(GREEN, P.x + 8, P.y + 8, P.w - 16, P.h - 16, 4);
}

/* Pan since the display was switched on, from the picture itself. */
static void draw_yaw(u32 f) {
    ProAssistState *g = &g_pro_assist;
    if (!f) return;
    /* 43.8 mm over the source width gives 15.3 / f hundredths per 1/16 pixel. */
    int cd = g->yaw_q4 * 153 / (int)(f * 10) * 1024 / (int)(V.w ? V.w : 1024);
    g->yaw_cdeg = cd;
    int cx = P.x + P.w / 2, y = P.y + S(105);
    AX = cx; AY = y;
    rb(DARK, -150, 0, 300, 34);
    for (int d = cd / 100 - 13; d <= cd / 100 + 13; d++) {   /* 12 pixels a degree */
        int x = (d * 100 - cd) * 12 / 100;
        if (iabs(x) < 146) rb(d ? WHITE : CYAN, x, d % 5 ? 20 : 10, d ? 2 : 4, d % 5 ? 12 : 22);
    }
    box(iabs(cd) < 25 ? GREEN : AMBER, cx - 1, y, 3, S(34));
}

static void draw_lenses(u32 f) {
    static const u8 mm[3] = {35, 50, 80};
    for (int i = 0; f && i < 3; i++)
        if (mm[i] > f) {
            int w = P.w * (int)f / mm[i], h = P.h * (int)f / mm[i];
            int x = P.x + (P.w - w) / 2, y = P.y + (P.h - h) / 2;
            frame(i == 2 ? AMBER : WHITE, x, y, w, h, 2);
            digit(digit(x + S(6), y + S(6), mm[i] / 10u), y + S(6), mm[i] % 10u);
        }
}

/* The coloured picture has its own clock, 20 a second. It needs no UI frame and
 * no stock lock: the display already reads the map. The live picture is read
 * only while
 *   - live() holds, checked again before every row,
 *   - the display was given a new picture within the last 0.3 s, and
 *   - this pass has used less than 4 ms.
 * A pass that runs out of time goes on from the same row next time, so slow
 * memory costs refreshes and does not hold up the UI task. */
static int more(void) {
    u32 t = R.t0 - RD32(PRO_TMR_CUR);
    if ((int)t < 0) t += PRO_TMR_PERIOD;
    return live() && t < PRO_PASS_LIMIT && RD32(0x0005c104u) - R.tick_try < 2u;
}

static __attribute__((noinline)) void recolour(void) {
    u32 now = RD32(0x0005c104u);
    if (!Q.mode || now - R.tick_try < 4u) return;
    if (!live() || now - R.tick_pic > 30u || !video_ok()) { R.row = 0; return; }
    R.tick_try = now; R.t0 = RD32(PRO_TMR_CUR);
    int mem = gfx_pro_zones_open();
    if (mem != 1) g_pro_assist.zone = 0;
    if (!mem) return;
    u32 was = g_pro_zones.builds;
    if (!gfx_pro_zones_update(Q.mode, more)) return;
    if (was != g_pro_zones.builds) R.row = 0;
    R.row = gfx_pro_zones_draw(V.lo, V.pitch, V.w, V.h, R.row, more);
    if (R.row < PRO_ZONE_MAP_H) { if (!live()) R.row = 0; return; }
    R.row = 0;
    V.tick_scope = now;
    g_pro_assist.zone = (u8)Q.mode;             /* last: the display interrupt goes by it */
}

static void compose(int W, int H) {
    ProAssistState *g = &g_pro_assist;
    u32 sur = gfx_pro_native_menus_get_val(PRO_MENU_SURROUND_VIEW);
    u32 sco = gfx_pro_native_menus_get_val(PRO_MENU_CINEMA_SCOPES);
    u32 pip = gfx_pro_native_menus_get_val(PRO_MENU_DIRECTORS_PIP);
    u32 key = gfx_pro_native_menus_get_val(PRO_MENU_LEICA_KEYSTONE);
    u32 sta = gfx_pro_native_menus_get_val(PRO_MENU_STABILITY_TARGET);
    u32 foc = gfx_pro_native_menus_get_val(PRO_MENU_CANON_MF_GUIDE);
    u32 des = gfx_pro_native_menus_get_val(PRO_MENU_ANAMORPHIC_DESQ);
    u32 yaw = gfx_pro_native_menus_get_val(PRO_MENU_LEVEL_TELEM_HUD) == 3u;
    if (des > 4) des = 0;
    g->plane = (u8)(des | (pip == 1 || pip == 2 ? pip << 4 : 0));
    /* Milliseconds between requested frames. 0: nothing on screen moves. */
    Q.period = sta | yaw | foc ? 100u : sco && sco < PRO_SCOPE_FALSE ? 160u : key ? 250u : 0u;
    Q.on = (sur | sco | pip | key | sta | foc | yaw) != 0;
#ifdef PRO_MOVIE_RAW
    int rx, ry, rw, rh;         /* what RAW 2.3K records */
    u32 raw = pro_movie_raw_line((int)(SH(0x164) & 0xfff), (int)(SH(0x164) >> 16 & 0xfff), &rx, &ry, &rw, &rh);
    if (raw) Q.on = 1;
#endif
    Q.drawn = 0;
    Q.root = RD32(0x018a4544u);     /* view named by the message being served */
    if (sco > PRO_SCOPE_EV) sco = 0;
    Q.mode = 0;
    if (sco < PRO_SCOPE_FALSE) {
        g->zone = 0;
        /* Option off, and the display has left our copy for 50 ms: give the memory back. */
        if (gfx_pro_zones_map() && !R.shown && RD32(0x0005c104u) - R.tick_off > 5u && live()) gfx_pro_zones_close();
    }
    if (!Q.on) { V.primed = 0; g->yaw_q4 = 0; return; }
    if (!live() || SH(0x44) != ((u32)H << 16 | (u32)W)) { V.primed = 0; g->zone = 0; return; }
    u32 size = SH(0x164), pos = SH(0x160), now = RD32(0x0005c104u);
    P.w = size & 0xfff; P.h = size >> 16 & 0xfff; P.x = pos & 0xfff; P.y = pos >> 16 & 0xfff;
    if (P.w < 320 || P.h < 240 || P.x + P.w > W || P.y + P.h > H) { g->zone = 0; return; }
    if (des) {
        int h = (P.h * k_desq[des][0] / k_desq[des][1]) & ~1;
        P.y += (P.h - h) >> 1 & ~1; P.h = h;
    }
    D.w = W; D.h = H; D.col = -1; D.left = PRO_ASSIST_MAX_BOXES;
    g->frames++;
    Q.drawn = 1;
    u32 mf = foc && !RD8(0x01c97f22u);
    int mem = -1;                               /* -1: no picture, 0: no memory */
    if (video_ok()) {
        if (sco >= PRO_SCOPE_FALSE) {
            mem = gfx_pro_zones_open();         /* recolour() builds the tables and reads the picture */
            Q.built = g_pro_zones.builds;
            if (mem != 1 || g->zone != sco) g->zone = 0;        /* plain until its own map is ready */
            Q.mode = mem ? sco : 0;
        } else if (sco && now - V.tick_scope >= 16u) { V.tick_scope = now; sample_scopes(); }
        if ((sta || yaw || mf) && now - V.tick_move >= 6u) {
            if (now - V.tick_move > 60u) V.primed = 0;
            V.tick_move = now; sample_motion();
        }
    } else g->zone = 0;
    u32 f = key || yaw || pip == 3 ? focal() : 0;
    if (!yaw) g->yaw_q4 = 0;
#ifdef PRO_MOVIE_RAW
    if (raw) {
        if (des) { ry = ry * k_desq[des][0] / k_desq[des][1]; rh = rh * k_desq[des][0] / k_desq[des][1]; }
        frame(AMBER, P.x + rx, P.y + ry, rw, rh, 2);
    }
#endif
    if (sur) draw_surround(sur);
    if (pip == 3) draw_lenses(f);
    else if (pip && !(SH(8) & 0x100u)) {
        u32 pw, ph, gap;
        pip_size((u32)P.w, k_desq[des], &pw, &ph, &gap);
        frame(WHITE, P.x + P.w - (int)(pw + gap), P.y + P.h - (int)(ph + gap), (int)pw, (int)ph, 2);
    }
    if (key) draw_keystone(key, f);
    if (sco >= PRO_SCOPE_FALSE) {               /* a legend once its tables are built, "--" without memory */
        if (!mem || (mem > 0 && g_pro_zones.ready && g_pro_zones.mode == sco)) draw_zones(sco);
    }
    else if (sco) draw_scopes(sco);
    if (yaw && f) draw_yaw(f);
    if (sta) draw_steady(sta);
    if (mf) draw_focus(foc, now);
    g->boxes = (u16)(PRO_ASSIST_MAX_BOXES - D.left);
    if (D.col >= 0) VG_SETFV(VG_CLEAR_COLOR, 4, (const float *)0x018a4680u);   /* stock colour */
}

void gfx_pro_assist_clear(int x, int y, int w, int h) {
    VG_CLEAR(x, y, w, h);
    if (!(x | y) && ((w == 1024 && h == 768) || (w == 1280 && h == 960))) {
        compose(w, h);
    }
}

#ifndef PRO_HOST_TEST
#define MBX_RECV ((int (*)(u32, void *, int))0x012b6ee8)   /* -50: timed out */
#define MBX_SEND ((int (*)(u32, u32, const void *))0x012822c0)   /* to the vglib task */
#define SEM_WAIT ((int (*)(u32, int))0x012b6834)           /* 0: ours. A limit of 0 never waits */
#define SEM_POST ((int (*)(u32))0x012b6884)
#else
int MBX_RECV(u32, void *, int);
int MBX_SEND(u32, u32, const void *);
int SEM_WAIT(u32, int);
int SEM_POST(u32);
#endif
enum { VG_LOCK = 0x39, MSG_FRAME = 0x178d, MSG_WAKE = 0x17ff };

/* Start a frame from the vglib task, without the stock request call 01286BD0.
 *
 * The last shutdown step, 01286A44, keeps the drawing lock until this task has
 * answered it, so this task must never wait for that lock because of a frame
 * of ours. The request call waits for it, and so does the first step of every
 * frame, 01281D80. So: try the lock without waiting. If it is taken, leave the
 * frame out. If not, keep it, hand stock the frame message that 01286BD0 would
 * have sent, and let gfx_pro_assist_lock pass at the start of that step. The
 * step gives the lock back as always. Nothing between here and there waits.
 *
 * A frame of stock's must never wait behind ours: at power-off it would then be
 * more likely to wait for good. So with the lock held, look at stock's flags
 * again and into the mailbox. If stock has sent anything, it goes first.
 *
 * 01C924BC: the UI task has a frame under way. 0290AA52: it is laying one out.
 * 01CBFC9B: the mode stock is changing to, 13 to 15 for power-off.
 * 018BCA88: drawing is set up. Callback slot 4 and the empty stock callback
 * 01250248 are what stock passes at 01253860. */
static int quiet(void) {
    return Q.root && live() && !RD8(0x01cbfc9bu) && RD8(0x01c924bcu) != 1u && !RD8(0x0290aa52u);
}

/* 0: msg holds a message, ours or stock's. -50: nothing to do. */
static int own_frame(u32 box_id, u32 *msg) {
    int e = -50;
    if (!quiet() || SEM_WAIT(VG_LOCK, 0)) return e;
    if (!quiet() || !RD32(0x018bca88u) || RD8(0x018a4574u) || (e = MBX_RECV(box_id, msg, 0)) != -50) {
        SEM_POST(VG_LOCK);
        return e;
    }
    u32 *p = (u32 *)msg[2];
    p[0] = Q.root;
    for (u32 i = 1; i < 7; i++) p[i] = 0;
    p[5] = 0x01250248u;
    for (u32 i = 0; i < 4; i++) p[7 + i] = RD32(0x018bca94u + 4 * i);
    p[11] = RD8(0x018bcaa8u) | (u32)RD8(0x018bdb8du) << 8;
    *(volatile u16 *)msg = MSG_FRAME;
    msg[1] = 0x30;
    pro_assist_own = 1;
    return 0;
}

/* After an Fn1 change, which the stock UI does not notice. Any task: the
 * vglib task starts the frame. It ignores the message itself. */
void gfx_pro_assist_refresh(void) {
    static const u32 none[12];
    Q.want = 1;
    MBX_SEND(MSG_WAKE, sizeof none, none);
}

/* Replaces the BL at 01281D8C, where a frame takes the lock. Every frame passes here, also while the camera
 * switches off or goes to sleep. Unless the frame is ours, this is a jump into the routine that the BL called,
 * with every register but ip untouched, so stock's wait, its error handling and its return value stay. */
#ifndef PRO_HOST_TEST
__attribute__((naked)) int gfx_pro_assist_lock(void) {
    __asm__ volatile(
        "movw  ip, #:lower16:pro_assist_own\n"
        "movt  ip, #:upper16:pro_assist_own\n"
        "ldrb  ip, [ip]\n"
        "cmp   ip, #0\n"
        "bne   1f\n"
        "movw  ip, #0x375c\n"
        "movt  ip, #0x0128\n"
        "bx    ip\n"
        "1:\n"
        "mov   r0, #0\n"
        "movw  ip, #:lower16:pro_assist_own\n"
        "movt  ip, #:upper16:pro_assist_own\n"
        "strb  r0, [ip]\n"
        "bx    lr\n");
}
#endif

int gfx_pro_assist_wait(u32 box_id, void *msg, int timeout) {
    if (pro_assist_own) { pro_assist_own = 0; SEM_POST(VG_LOCK); }   /* stock did not start that frame */
    if (Q.want) {
        Q.want = 0;
        int e = own_frame(box_id, msg);
        if (e != -50) { if (!pro_assist_own) Q.want = 1; return e; }      /* stock's message first, then ours */
        Q.drawn = 0;
    }
    if (!Q.on) return MBX_RECV(box_id, msg, timeout);      /* a tail call */
    for (int waited = 0;;) {
        if (going_down()) { g_pro_assist.zone = 0; return MBX_RECV(box_id, msg, timeout); }
        int stale = 0, each = Q.period ? Q.period : 500, step;
        if (Q.mode) {                                           /* only changes when this task draws */
            recolour();
            stale = Q.built != g_pro_zones.builds;              /* legend out of date */
            if (stale && !Q.period) each = 100;
            step = each > 50 && live() ? 50 : each;
        } else step = each;
        int e = MBX_RECV(box_id, msg, step);
        if (e != -50) return e;
        waited += step;
        if (waited < each) continue;
        waited = 0;
        if ((Q.period || !Q.drawn || stale) && (e = own_frame(box_id, msg)) != -50) return e;
    }
}

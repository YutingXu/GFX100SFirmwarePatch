/* SPDX-License-Identifier: GPL-2.0-only
 * FALSE COLOR and EV ZONES for GFX100S 2.13. See docs/LIVE_ASSIST.md.
 *
 * The vglib task turns the live picture into a 256 by 192 coloured copy and
 * the display hardware scales that copy up in place of the video plane, so
 * the display interrupt only swaps an address. One table lookup per point.
 *
 * Stops come from the tables the camera has loaded for the live picture, run
 * forward from sensor light: gain curve, tone curve, 16 x 16 x 16 colour
 * table. Film looks, recipes, F-Log, HLG and custom tables are all covered,
 * because each acts by changing those tables. The result is approximate: the
 * live picture has 8 bits, and coloured subjects are read by brightness.
 *
 *   02D6CD18  live picture settings   +6F movie variant, +142 0 film 1 F-Log 2 HLG
 *   02D6E544  finished display tables +03 tone on, +05 gain on, +17 table on
 *             +34 40 gain points, 512 is one    +AE 10 tone section sizes
 *             +B8 +F8 +138 31 tone points each, red green blue, 14 bit
 *   029152E0  colour table, 4 halfwords a node, 12 bit */
#include "pro_live_zones.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;

ProZoneState g_pro_zones;

/* The coloured copy and its tables: 100,992 bytes, held only while one of the two options is on. They come from
 * uiMPL001, the 768,000 byte heap in which stock's interface keeps its mailboxes. Stock makes it once per start and
 * asks for memory there in one place, 012B6910, when a mailbox is made. In Live View every mailbox with a fixed
 * number exists, 329,116 bytes are free, and no change of mode takes this memory away. */
typedef struct {
    u32 map[PRO_ZONE_MAP_H][PRO_ZONE_MAP_W / 2];
    u32 lut[256], rgb[256];
    short stop[256];
} ZoneBlock;
#define BLOCK_BYTES (sizeof(ZoneBlock) + 128u)
#define BLOCK_MARK  0x455a5250u             /* first word of our block, so that the other slot finds it */
#define HEAP_AT     0x01b232bcu
#define HEAP_BYTES  768000u
#define HEAP_KEEP   131072u                 /* always left to stock */
_Static_assert(BLOCK_BYTES == 100992u, "docs/LIVE_ASSIST.md names the size");
static ZoneBlock *s_block __attribute__((used));     /* 0: no block. `used` keeps the name for the replays */

#ifndef PRO_HOST_TEST
#define CFG   ((const volatile u8 *)0x02d6cd18)
#define SECT  ((const volatile u8 *)0x02d6e544)
#define CUBE  ((const volatile u16 *)0x029152e0)
#define WORD(a) (*(volatile u32 *)(a))
#define HEAP_GET  ((int (*)(u32, u32, u32 *))0x0004f568)     /* never waits. 0: done */
#define HEAP_BACK ((int (*)(u32, u32))0x00050d00)
#else
u32 *zone_word(u32);
int HEAP_GET(u32, u32, u32 *), HEAP_BACK(u32, u32);
#define WORD(a) (*zone_word(a))
static const u8 *CFG, *SECT;
static const u16 *CUBE;
#endif
#define H(p, off) (*(const volatile u16 *)((p) + (off)))

/* One stop apart, centred on whole stops from middle grey. */
static const u32 k_ev[2 * PRO_EV_SPAN + 1] = {
    0x1c1638, 0x3a2470, 0x3f3fb4, 0x2a70d6, 0x2a98c0, 0x2c9682, 0x60c850,
    0xb4cc3c, 0xead03a, 0xf09c2c, 0xe86a34, 0xd8324e, 0xe070c0,
};
#define PRO_GREY_FILM 1361u      /* tone stage input, from the tables of the stock standard film */
#define EV_UNDER 0x050508u
#define EV_CLIP  0xffffffu
/* False colour, by level of the picture on screen. */
#define FC_BLACK 0x2438c8u
#define FC_LOW   0x1f8f96u
#define FC_GREY  0x4cc24cu
#define FC_UP1   0xd8a07cu      /* one stop above middle grey */
#define FC_HIGH  0xf0b020u
#define FC_CLIP  0xe02890u

/* The heap's control block, or 0 if it is not the one described above. */
static u32 heap(void) {
    u32 id = WORD(HEAP_AT + 0xbb800u);
    if (!id || id > WORD(0x0005b610u) || id > 64u) return 0;
    u32 c = WORD(0x0007bd00u + 4u * (id - 1u));
    if (c < 0x00060000u || c >= 0x00100000u || (c & 3u)) return 0;
    return WORD(c) == 0x42595445u && WORD(c + 0x18) == HEAP_AT && WORD(c + 0x1c) == HEAP_BYTES ? c : 0;
}

/* Still ours? The other slot may have given it back. */
static int mine(u32 c, u32 at) {
    return at && WORD(at - 4u) == c && WORD(at) == BLOCK_MARK && WORD(at + 4u) == BLOCK_BYTES;
}

/* A block that the other slot left behind. */
static u32 left_behind(u32 c) {
    u32 at = WORD(c + 0x10);
    for (u32 n = WORD(c + 0x0c); n && n < 4096u; n--) {
        if (at < HEAP_AT || at > HEAP_AT + HEAP_BYTES - 16u || (at & 3u)) return 0;
        if (mine(c, at + 8u)) return at + 8u;
        at = WORD(at);
    }
    return 0;
}

int gfx_pro_zones_open(void) {
    u32 c = heap(), at = g_pro_zones.block;
    if (c && s_block && mine(c, at)) return 1;
    s_block = 0;
    g_pro_zones.block = g_pro_zones.ready = 0;
    if (!c) return 0;
    at = left_behind(c);
    if (!at) {
        if (WORD(c + 8u) < BLOCK_BYTES + HEAP_KEEP) return 0;
        if (HEAP_GET(WORD(HEAP_AT + 0xbb800u), BLOCK_BYTES, &at) || !at) return 0;
        WORD(at + 4u) = BLOCK_BYTES;
        WORD(at) = BLOCK_MARK;
    }
    s_block = (ZoneBlock *)(uintptr_t)((at + 8u + 63u) & ~63u);
    g_pro_zones.block = at;
    return 2;
}

void gfx_pro_zones_close(void) {
    u32 c = heap(), at = g_pro_zones.block;
    s_block = 0;
    g_pro_zones.block = g_pro_zones.ready = 0;
    if (!c || !mine(c, at)) return;
    WORD(at) = 0;
    HEAP_BACK(WORD(HEAP_AT + 0xbb800u), at);
}

/* Cubic sections. Positions are in 1/64, section i is 1 << (sh[i]) wide. */
static u32 curve(const volatile u8 *p, const u8 *sh, int n, u32 x) {
    int i = 0;
    while (i < n - 1 && x >= 64u << sh[i]) { x -= 64u << sh[i]; i++; }
    if (x > 64u << sh[i]) x = 64u << sh[i];
    int t = (int)((x << 6) >> sh[i]), v[4];              /* 0..4096 */
    for (int k = 0; k < 4; k++) v[k] = H(p, (i * 3 + k) * 2) << 3;
    for (int m = 3; m; m--)
        for (int k = 0; k < m; k++) v[k] += (v[k + 1] - v[k]) * t >> 12;
    return (u32)(v[0] + 4) >> 3;
}

static const u8 k_gain[13] = {6, 6, 7, 8, 9, 9, 9, 10, 10, 10, 10, 10, 10};
static u8 s_sh[10];

/* Tone stage input for a sensor level, both in 1/64. */
static u32 tone_in(u32 l) {
    u32 x = SECT[5] ? l * curve(SECT + 0x34, k_gain, 13, l) >> 9 : l;
    return x > 8192u << 6 ? 8192u << 6 : x;
}

/* Brightness on screen, 0..255, of a neutral sensor level. */
static u32 shown(u32 l) {
    static const u16 at[3] = {0xb8, 0xf8, 0x138}, wt[3] = {77, 150, 29};
    u32 x = tone_in(l), y = 0;
    for (u32 c = 0; c < 3; c++) {
        u32 v = curve(SECT + at[c], s_sh, 10, x);
        if (v > 16383) v = 16383;
        if (SECT[0x17]) {
            u32 f = v * 15, i = f >> 14;
            f &= 16383;
            v = (CUBE[i * 273 * 4 + c] * (16384 - f) + CUBE[(i + 1) * 273 * 4 + c] * f) >> 12;
            if (v > 16383) v = 16383;
        }
        y += v * wt[c];
    }
    return (y >> 8) * 255 / 16383;
}

/* Sensor level where middle grey sits. F-Log and HLG define it by their own
 * signal, 45.9 and 38 percent. Film pictures put it where the standard film
 * shows 118 of 255, the level stock exposure aims at, whatever the look does
 * after that. */
extern u32 pro_real_log_grey(void) __attribute__((weak));       /* a log profile in place of F-Log */
static u32 find_grey(u32 kind, int (*more)(void)) {
    u32 lo = 0, hi = 8192u << 6, log = kind != 1 ? 6226u : pro_real_log_grey ? pro_real_log_grey() : 7520u;
    while (hi - lo > 8) {
        if (!more()) return 0;
        u32 m = (lo + hi) >> 1, x = tone_in(m);
        int over = kind == 0 ? x >= PRO_GREY_FILM << 6
                             : curve(SECT + 0xf8, s_sh, 10, x) >= log;
        if (over) hi = m; else lo = m;
    }
    return hi;
}

static int tables_ok(void) {
    u32 sum = 0;
    if (SECT[3] != 1 || CFG[0x142] > 2) return 0;
    for (u32 i = 0; i < 10; i++) {
        if (SECT[0xae + i] > 9) return 0;
        s_sh[i] = (u8)(SECT[0xae + i] + 4);
        sum += 1u << s_sh[i];
    }
    if (sum != 8192) return 0;
    for (u32 c = 0xb8; c <= 0x138; c += 0x40)
        for (u32 i = 0; i < 30; i++)
            if (H(SECT + c, i * 2) > H(SECT + c, i * 2 + 2) || H(SECT + c, i * 2 + 2) > 16383) return 0;
    if (SECT[5])
        for (u32 i = 0; i < 40; i++)
            if (H(SECT + 0x34, i * 2) < 128 || H(SECT + 0x34, i * 2) > 8000) return 0;
    return 1;
}

static u32 pack(u32 rgb) {
    int r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    int y = (77 * r + 150 * g + 29 * b + 128) >> 8;
    int cb = 128 + ((-43 * r - 85 * g + 128 * b) >> 8), cr = 128 + ((128 * r - 107 * g - 21 * b) >> 8);
    if (cb > 255) cb = 255;
    if (cr > 255) cr = 255;
    return (u32)cr << 24 | (u32)(cb << 16 | y << 8 | y);
}

/* The build in steps of one short row. It stops when more() says so and goes on from there next time. If stock
 * changes its tables meanwhile, the sum below differs afterwards and the next pass builds again. */
static struct { u32 step, mode, sum, block, l0, prev, y; int first, s; } s_build __attribute__((used));
enum { B_IDLE, B_LIGHT, B_COLOUR };

static int build(int (*more)(void)) {
    /* 2^(n/16) in Q14 */
    static const u16 k_pow[16] = {16384, 17109, 17867, 18658, 19484, 20347, 21247, 22188,
                                  23170, 24196, 25268, 26386, 27554, 28774, 30048, 31379};
    ProZoneState *z = &g_pro_zones;
    short *const stop = s_block->stop;
    if (s_build.step == B_IDLE) {
        z->ready = 0;
        z->mode = s_build.mode;
        z->curve = CFG[0x142];
        z->known = (u32)tables_ok();
        z->floor = 0; z->top = 255; z->grey = 0; z->grey_in = 0;
        for (u32 i = 0; i < 256; i++) stop[i] = 0x7fff;
        s_build.y = 0;
        if (z->known) {
            if (!(s_build.l0 = find_grey(z->curve, more))) return 0;
            z->grey_in = s_build.l0 >> 6;
            z->grey = shown(s_build.l0);
            z->floor = shown(0);
            z->top = shown(8192u << 6);
            s_build.prev = 0; s_build.first = s_build.s = -160;
        }
        s_build.step = z->known ? B_LIGHT : B_COLOUR;
    }
    if (s_build.step == B_LIGHT) {
        /* Light to picture, 1/16 stop a step, then read the other way. A level
         * shared by several steps gets the middle one. */
        for (; s_build.s <= 160; s_build.s++) {
            if (!(s_build.s & 3) && !more()) return 0;
            int s = s_build.s, e = s >> 4;
            u32 f = k_pow[s & 15], l, y;
            l = e < 0 ? (s_build.l0 * (f >> 2) >> 12) >> -e : s_build.l0 * (f >> 2) >> 12;
            if (e > 0) l = l >= (8192u << 6) >> e ? 8192u << 6 : l << e;
            if (l > 8192u << 6) l = 8192u << 6;
            y = shown(l);
            if (y < s_build.prev) y = s_build.prev;
            if (s == -160 || y != s_build.prev) {
                if (s > -160) stop[s_build.prev] = (short)((s_build.first + s - 1) >> 1);
                for (u32 k = s_build.prev + 1; k < y; k++) stop[k] = (short)s;
                s_build.first = s;
            }
            s_build.prev = y;
        }
        stop[s_build.prev] = (short)s_build.first;
        for (u32 i = 0; i < 256; i++)
            if (stop[i] == 0x7fff) stop[i] = i < z->floor ? -160 : 160;
        /* A picture without contrast gives no usable stops. */
        if (z->top < z->floor + 64 || z->grey <= z->floor || z->grey >= z->top ||
            s_build.l0 >= 4096u << 6) z->known = 0;
        if (z->top < z->floor + 64) { z->floor = 0; z->top = 255; }
        s_build.step = B_COLOUR;
    }
    int span = (int)(z->top - z->floor);
    for (; s_build.y < 256; s_build.y++) {
        if (!(s_build.y & 15) && !more()) return 0;
        int y = (int)s_build.y, d = stop[y], f = (y - (int)z->floor) * 1000 / span;
        u32 c = s_build.y * 0x010101u;
        if (s_build.mode == PRO_SCOPE_EV) {
            if (z->known) {
                int n = (d + 8) >> 4;
                c = y >= (int)z->top - 1 ? EV_CLIP : n < -PRO_EV_SPAN ? EV_UNDER
                    : k_ev[(n > PRO_EV_SPAN ? PRO_EV_SPAN : n) + PRO_EV_SPAN];
            }
        } else if (f <= 10) c = FC_BLACK;
        else if (f >= 985) c = FC_CLIP;
        else if (z->known && d >= -4 && d <= 4) c = FC_GREY;
        else if (z->known && d >= 12 && d <= 20) c = FC_UP1;
        else if (f <= 40) c = FC_LOW;
        else if (f >= 930) c = FC_HIGH;
        s_block->rgb[y] = c;
        s_block->lut[y] = pack(c);
    }
    s_build.step = B_IDLE;
    z->sum = s_build.sum;
    z->builds++;
    z->ready = 1;
    return 1;
}

int gfx_pro_zones_update(u32 mode, int (*more)(void)) {
    if (!s_block) return 0;
    if (s_build.step != B_IDLE && s_build.mode == mode && !g_pro_zones.ready && g_pro_zones.block == s_build.block) return build(more);
    u32 s = 2166136261u ^ mode;
#define MIX(v) (s = (s ^ (v)) * 16777619u)
    MIX(CFG[0x142]);
    MIX(SECT[3] | (u32)SECT[5] << 8 | (u32)SECT[0x17] << 16);
    for (u32 i = 0x34; i < 0x176; i += 2) MIX(H(SECT, i));
    if (SECT[0x17])
        for (u32 i = 0; i < 16; i++)
            for (u32 c = 0; c < 3; c++) MIX(CUBE[i * 273 * 4 + c]);
    if (s == g_pro_zones.sum && g_pro_zones.ready) return 1;
    s_build.step = B_IDLE; s_build.mode = mode; s_build.sum = s; s_build.block = g_pro_zones.block;
    return build(more);
}

/* The picture is written by hardware and the map is read by it. */
static void lines(uintptr_t a, uintptr_t end, int clean) {
#ifdef __arm__
    for (a &= ~63u; a < end; a += 64)
        if (clean) __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(a) : "memory");
        else __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)a; (void)end; (void)clean;
#endif
}

u32 gfx_pro_zones_draw(u32 src, u32 pitch, u32 w, u32 h, u32 j, int (*more)(void)) {
    u32 step = (w << 16) / PRO_ZONE_MAP_W;
    if (!s_block) return j;
    const u32 *const lut = s_block->lut;
    for (; j < PRO_ZONE_MAP_H; j++) {
        if (!more()) return j;
        const u32 *row = (const u32 *)(uintptr_t)(src + (j * h + h / 2) / PRO_ZONE_MAP_H * pitch);
        u32 *out = s_block->map[j], x = step >> 1;
        lines((uintptr_t)row, (uintptr_t)row + w * 2, 0);
        for (u32 i = 0; i < PRO_ZONE_MAP_W / 2; i++, x += 2 * step) {
            u32 p = row[x >> 17], q = row[(x + step) >> 17];    /* two pixels a word */
            u32 a = lut[((p & 255) + (p >> 8 & 255)) >> 1];
            u32 b = lut[((q & 255) + (q >> 8 & 255)) >> 1];
            out[i] = (a & 0xffff00ffu) | (b & 0xff00u);
        }
        lines((uintptr_t)out, (uintptr_t)(out + PRO_ZONE_MAP_W / 2), 1);
    }
    g_pro_zones.frames++;
    return j;
}

u32 gfx_pro_zones_map(void) { return s_block ? (u32)(uintptr_t)s_block->map : 0; }
u32 gfx_pro_zones_rgb(u32 level) { return s_block ? s_block->rgb[level & 255] : 0; }
u32 gfx_pro_zones_ev_rgb(int stop) { return k_ev[stop + PRO_EV_SPAN]; }

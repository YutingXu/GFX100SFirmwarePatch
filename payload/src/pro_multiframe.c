/* SPDX-License-Identifier: GPL-2.0-only
 * LIVE ND, SW DGO, LIVE GND, STAR TRAILS and FOCUS STACK for 2.13.
 *
 * Stock takes and saves the exposures. While its RAW to YC task still holds
 * the mapped sensor plane (call at 0x02304658) this file edits that plane,
 * so the stock JPEG and the later stock RAW compression both see the result.
 * Frames are kept between exposures in planes borrowed from the stock frame
 * pool, never waiting for one. Every refusal leaves an ordinary photo. */
#include "pro_multiframe.h"
#include "pro_mf_fast.h"
#include "pro_memory.h"
#include "pro_live_nd_dgo_hook.h"
#include "pro_native_menus.h"
#include "pro_shoot_gate.h"
#ifdef PRO_CAPTURE_MERGE
#include "pro_capture.h"
#endif

#define RD(a)   (*(volatile const uint32_t *)(uintptr_t)(a))
#define RD8(a)  (*(volatile const uint8_t *)(uintptr_t)(a))
#define ROW     ((volatile const uint32_t *)(uintptr_t)0x0399FBD0u)

enum { PITCH = 23616, WIDTH = 11664, HEIGHT = 8749, LINE = PITCH / 2,
       PLANE = 8921 * PITCH, OFFSET = 71 * PITCH,
       CLASS = 0x1b, TAG = 0x7ff0, KIND = 0x21,  /* kinds above 0x1E search from the top */
       SUM_ROWS = 4375, OWNER = 12, TILE = 32,
       TW = (WIDTH + TILE - 1) / TILE, TH = (HEIGHT + TILE - 1) / TILE };
_Static_assert(SUM_ROWS * WIDTH * 4 <= PLANE && 2 * SUM_ROWS >= HEIGHT, "sum planes");
_Static_assert(WIDTH * 2 % 32 == 0, "row copy");
_Static_assert(WIDTH % 16 == 0, "row loops");

/* Stock drive modes in the current input block. Film, white balance, ISO and
 * dynamic range brackets develop one RAW several times, so they are refused. */
enum { DRIVE_STILL = 0, DRIVE_CH = 1, DRIVE_AE = 5, DRIVE_FOCUS = 0xb };

typedef uint32_t (*pool_open_fn)(const void *tag, uint32_t cls, uint32_t kind, uint32_t size,
                                 uint32_t no_wait, uint32_t group, void *desc);
typedef void (*pool_close_fn)(const void *tag, uint32_t cls, uint32_t kind, uint32_t size);
typedef int32_t (*map_fn)(uint32_t owner, uint64_t pa, uint32_t size, uint32_t wait,
                          uint32_t *va, uint32_t *handle);
typedef int32_t (*unmap_fn)(uint32_t handle, uint32_t *va);

ProMfTrace g_pro_mf_trace;
static uint32_t chosen;          /* mode << 8 | option */
static uint32_t lock, events;
enum { EV_DROP = 1, EV_PRESS = 2, EV_UP = 4, EV_STOP = 8 };

static struct {
    uint32_t chosen, count, planes, depth, last;
    uint64_t pa[2];
} group;

static uint32_t now(void) { return RD(0x0005C104u); }

/* The stock table is the owner of record. A mode change keeps its rows but
 * moves the layout, so pro_mf_pool_mode empties ours first. */
static uint64_t plane_row(uint32_t i) {
    const uint32_t key = TAG | CLASS << 16 | (KIND + i) << 24;
    volatile const uint32_t *r = ROW;
    if (RD8(0x0399B348u)) return 0;
    for (uint32_t n = 0; n < 512u; ++n, r += 14)
        if (r[0] == key && r[8] == PLANE) return (uint64_t)r[5] << 32 | r[4];
    return 0;
}

static void drop_planes(void) {
    if (!PRO_MF_OFFERED(PRO_MF_ND)) return;
    const uint32_t tag[3] = { TAG, 0, 4 };
    for (uint32_t i = 0; i < 2u; ++i)
        if (plane_row(i)) ((pool_close_fn)0x0229263Cu)(tag, CLASS, KIND + i, 0);
    group.count = group.planes = 0;
}

static uint32_t take_planes(uint32_t n) {
    const uint32_t tag[3] = { TAG, 0, 4 };
    drop_planes();               /* also returns rows left by the other slot */
    for (uint32_t i = 0; i < n; ++i) {
        if (((pool_open_fn)0x02293644u)(tag, CLASS, KIND + i, 0, 1, 4, 0) != 1u ||
            !(group.pa[i] = plane_row(i))) {
            drop_planes();
            return 0;
        }
    }
    group.planes = n;
    return 1;
}

static uint32_t stopped(void) { return __atomic_load_n(&events, __ATOMIC_ACQUIRE) & EV_STOP; }

static uint32_t enter(void) {
    uint32_t idle = 0;
    return __atomic_compare_exchange_n(&lock, &idle, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static void leave(void) {
    if (__atomic_fetch_and(&events, ~(EV_DROP | EV_STOP), __ATOMIC_ACQ_REL) & EV_DROP) drop_planes();
    __atomic_store_n(&lock, 0u, __ATOMIC_RELEASE);
}
static void request_drop(void) {
    __atomic_fetch_or(&events, EV_DROP, __ATOMIC_RELEASE);
    if (enter()) leave();        /* otherwise the running frame does it */
}

/* In place of stock's two calls that change the pool layout. That call clears
 * the map of used buffers, so a plane still listed is not protected, and the
 * new layout may reuse its address. So a running merge stops within a row and
 * the planes go back first. The lock stays taken across the change, so a late
 * frame borrows nothing. A merge that gets no time within 100 waits is the one
 * case left: it stops as soon as it runs again. */
uint32_t pro_mf_pool_mode(uint32_t mode) {
    if (!PRO_MF_OFFERED(PRO_MF_ND)) return ((uint32_t (*)(uint32_t))0x022912A4u)(mode);
    uint32_t mine = 0;
    __atomic_fetch_or(&events, EV_DROP | EV_STOP, __ATOMIC_RELEASE);
    for (uint32_t n = 0; !(mine = enter()) && n < 100u; ++n)
        (void)((int32_t (*)(uint32_t))0x012B60A4u)(1u);
    if (mine) drop_planes();
    const uint32_t result = ((uint32_t (*)(uint32_t))0x022912A4u)(mode);
    __atomic_fetch_or(&events, EV_DROP, __ATOMIC_RELEASE);
    if (mine || enter()) leave();
    return result;
}

uint32_t pro_mf_mode(void) { return __atomic_load_n(&chosen, __ATOMIC_ACQUIRE) >> 8; }
uint32_t pro_mf_option(uint32_t mode) {
    uint32_t c = __atomic_load_n(&chosen, __ATOMIC_ACQUIRE);
    return c >> 8 == mode ? c & 255u : 0u;
}
static uint32_t drive_known(uint32_t d) {
    return d == DRIVE_STILL || d == DRIVE_CH || d == DRIVE_AE || d == DRIVE_FOCUS;
}
/* 1 when photos in the present drive mode get the gradient, whatever LIVE GND is set to. */
uint32_t pro_mf_gnd_drive(void) { return drive_known(RD8(0x01C97EBCu)); }
/* The LIVE GND strength the next photo gets, for the ARMED mark. ES FAST's 12-bit frames stay
 * ordinary: "12 BIT" or "PRE 12" with the electronic shutter in a series, as sg_fast() decides. */
uint32_t pro_mf_gnd_armed(void) {
    if (!pro_mf_gnd_drive() || (RD8(0x01C97EBCu) && RD8(0x01C97F42u) == 1u &&
        (gfx_pro_native_menus_get_val(PRO_MENU_ES_FAST_PRESHOT) & 1u))) return 0;
    return pro_mf_option(PRO_MF_GND);
}
uint32_t pro_mf_select(uint32_t mode, uint32_t option) {
    static const uint8_t last[] = { 0, 6, 1, 5, 2, 1 };
    if (mode > PRO_MF_FOCUS || option > last[mode] || !PRO_MF_OFFERED(mode)) return 0;
    if (!option) mode = 0;
    __atomic_store_n(&chosen, mode << 8 | option, __ATOMIC_RELEASE);
    request_drop();
    return 1;
}

/* LIVE ND adds up equal frames. A timed bulb or a pre-shot frame is not one. The
 * menu lets the last choice win. If both are still set, the photo stays ordinary. */
static uint32_t nd_refused(void) {
    return pro_shoot_bulb_ms(gfx_pro_native_menus_get_val(PRO_MENU_EXT_SHUTTER),
                             gfx_pro_native_menus_get_val(PRO_MENU_BULB_TIMER)) ||
           gfx_pro_native_menus_get_val(PRO_MENU_ES_FAST_PRESHOT) >= 2u;
}

/* The drive each mode needs. Leaving it, or turning to movie, ends the group. */
static uint32_t drive_fits(uint32_t mode, uint32_t drive) {
    return mode == PRO_MF_GND || (mode == PRO_MF_DGO ? drive == DRIVE_AE :
           mode == PRO_MF_FOCUS ? drive == DRIVE_FOCUS : drive <= DRIVE_CH);
}

/* Runs in the UI task before stock handles the event. Playback and power
 * events return the borrowed planes first. */
void pro_mf_ui(uint32_t event, uint32_t modifiers) {
    if (event == 8u) {
        if (modifiers & 0x0800u) __atomic_fetch_or(&events, EV_UP, __ATOMIC_RELAXED);
        else if (__atomic_fetch_and(&events, ~EV_UP, __ATOMIC_RELAXED) & EV_UP)
            __atomic_fetch_or(&events, EV_PRESS, __ATOMIC_RELEASE);
        return;
    }
    if (!__atomic_load_n(&group.planes, __ATOMIC_RELAXED)) return;
    uint32_t limit = pro_mf_mode() == PRO_MF_STAR ? 90000u : 12000u;
    if (event == 0x3000u || event == 6u || event == 0x2004u || event == 0xA002u ||
        event == 0xA004u || event == 0xA00Bu || event == 0xA05Du || (RD(0x01CBF518u) & 0x04000000u) ||
        !drive_fits(pro_mf_mode(), RD8(0x01C97EBCu)) || now() - group.last > limit) request_drop();
}

/* Write back and discard, so no line outlives a lease. */
static void flush(const void *va, uint32_t bytes) {
    uintptr_t p = (uintptr_t)va & ~(uintptr_t)63u, end = (uintptr_t)va + bytes;
    for (; p < end; p += 64u) __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static void copy_row(uint32_t *d, const uint32_t *s) {
    uint32_t n = WIDTH * 2 / 32; /* the masked columns stay as captured */
    __asm__ volatile("1: ldmia %1!, {r2-r9}\n stmia %0!, {r2-r9}\n subs %2, %2, #1\n bne 1b"
                     : "+&r"(d), "+&r"(s), "+&r"(n) :: "r2","r3","r4","r5","r6","r7","r8","r9","cc","memory");
}

/* Brighter sample wins. An optional tail fades the older light. */
static void trail_row(uint32_t *raw, uint32_t *held, uint32_t ob, uint32_t keep) {
    for (uint32_t i = 0; i < WIDTH / 2; ++i) {
        uint32_t p = held[i], v, t;
        if (keep) {
            uint32_t a = p & 0xffffu, b = p >> 16;
            if (a > ob) a = ob + ((a - ob) * keep >> 8);
            if (b > ob) b = ob + ((b - ob) * keep >> 8);
            p = a | b << 16;
        }
        __asm__("usub16 %0, %2, %3\n sel %1, %2, %3" : "=&r"(t), "=r"(v) : "r"(raw[i]), "r"(p) : "cc");
        raw[i] = held[i] = v;
    }
}

/* Focus maps live after the pixels in the same borrowed plane. */
typedef struct { uint32_t best[TW * TH], now[TW * TH]; uint8_t win[TW * TH]; uint16_t row[TW + 1]; } FocusMaps;
_Static_assert(HEIGHT * PITCH + sizeof(FocusMaps) <= PLANE, "focus maps");

static void focus_measure(const uint16_t *raw, uint32_t *m) {
    for (uint32_t i = 0; i < TW * TH; ++i) m[i] = 0;
    for (uint32_t y = 0; y < HEIGHT && !stopped(); ++y, raw += LINE) {
        if (y & 2u) continue;    /* one full Bayer pair in two */
        uint32_t *row = m + y / TILE * TW;
        for (uint32_t t = 0; t < TW; ++t) {
            uint32_t x = t ? t * TILE : 2u, end = (t + 1u) * TILE, sum = 0;
            if (end > WIDTH - 2u) end = WIDTH - 2u;
            for (; x < end; ++x) {
                int32_t d = 2 * raw[x] - raw[x - 2u] - raw[x + 2u];
                sum += (uint32_t)(d < 0 ? -d : d);
            }
            row[t] += sum;
        }
        flush(raw, PITCH);
    }
}

/* Sharper by an eighth over the 3x3 neighborhood. Returns the tiles taken. */
static uint32_t focus_choose(FocusMaps *f, uint32_t first) {
    uint32_t taken = 0;
    for (uint32_t y = 0; y < TH; ++y) for (uint32_t x = 0; x < TW; ++x) {
        uint32_t sum = 0, i = y * TW + x;
        for (uint32_t v = y ? y - 1u : 0u; v <= y + 1u && v < TH; ++v)
            for (uint32_t u = x ? x - 1u : 0u; u <= x + 1u && u < TW; ++u) sum += f->now[v * TW + u] >> 1;
        f->win[i] = first || sum - (sum >> 3) > f->best[i];
        if (f->win[i]) { f->best[i] = sum; ++taken; }
    }
    return taken;
}

/* Feather between tile centers so a tile edge never shows as a step. */
static void focus_blend(uint16_t *held, const uint16_t *raw, FocusMaps *f, uint32_t y) {
    uint32_t c = y < TILE / 2 ? 0u : y - TILE / 2, ty = c / TILE, fy = c % TILE;
    const uint8_t *a = f->win + ty * TW, *b = ty + 1u < TH ? a + TW : a;
    for (uint32_t t = 0; t < TW; ++t) f->row[t] = (uint16_t)(a[t] * (TILE - fy) + b[t] * fy);
    f->row[TW] = f->row[TW - 1u];
    for (uint32_t x = 0; x < WIDTH;) {
        uint32_t cx = x < TILE / 2 ? 0u : x - TILE / 2, t = cx / TILE, k = cx % TILE;
        uint32_t p = f->row[t], q = f->row[t + 1u];
        uint32_t end = x < TILE / 2 ? TILE / 2 : x + TILE - k;
        if (x < TILE / 2) q = p;
        if (end > WIDTH) end = WIDTH;
        if (!(p | q)) { x = end; continue; }
        for (; x < end; ++x, ++k)
            held[x] = (uint16_t)(held[x] + (((int32_t)raw[x] - held[x]) * (int32_t)(p * (TILE - k) + q * k) >> 10));
    }
}

/* Exposure ratio of the pair in Q8 from samples that neither clip nor sit
 * near black. The ratio is above one when the held frame is the darker. */
static uint32_t pair_gain(const uint16_t *held, const uint16_t *raw, uint32_t ob, uint32_t sat, uint32_t *swap) {
    uint64_t a = 0, b = 0;
    const uint32_t floor = ob + (sat - ob) / 64u, top = ob + (sat - ob) / 4u * 3u;
    for (uint32_t y = 8; y < HEIGHT; y += 32u)
        for (uint32_t x = 8; x < WIDTH; x += 17u) {
            uint32_t h = held[y * LINE + x], r = raw[y * LINE + x];
            if (h < floor || r < floor || h > top || r > top) continue;
            a += h - ob;
            b += r - ob;
        }
    *swap = a > b;
    if (*swap) { uint64_t t = a; a = b; b = t; }
    while (b >> 24) { a >>= 1; b >>= 1; }
    uint32_t low = (uint32_t)a, gain = low > 4096u ? (((uint32_t)b << 8) + low / 2u) / low : 0u;
    return gain > 1012u && gain < 1036u ? 1024u : gain;
}

/* The window of the job still shows its RAW plane, by stock's own records. */
static uint32_t still_mapped(const ProMfTrace *t) {
    uint64_t base = ((uint64_t)t->pa_hi << 32 | t->pa_lo) - OFFSET;
    if (base + PLANE <= 0x86000000u) return t->va == (uint32_t)base;
    return RD8(0x034E1768u) == 2u && lnd_nd_stock_span(t->va, base, PLANE, t->handle, 2u);
}

/* Where the memory unit leads an address right now, reduced to the start of its
 * 16 MB, or 1 for nowhere. Pages, sections and supersections all give one value
 * per 16 MB as long as they lie in a row. The answer sits in a register of this
 * core, so no task switch between. */
static uint32_t where(uint32_t va) {
    uint32_t state, par;
    __asm__ volatile("mrs %0, cpsr\n\tcpsid i\n\tmcr p15, 0, %2, c7, c8, 0\n\tisb\n\t"
                     "mrc p15, 0, %1, c7, c4, 0\n\tmsr cpsr_c, %0"
                     : "=&r"(state), "=&r"(par) : "r"(va) : "memory");
    if (par & 1u) return 1u;
    return par & 2u ? par & 0xffff0002u : (par & 0xfffff000u) - (va & 0x00fff000u);
}

/* Playback can lay its own memory over 0x80000000 and up while a photo is still
 * being developed. LIVE GND therefore notes where its picture lies and asks again
 * before every row. This narrows the gap to one row. It does not close it. */
enum { GUARDED = 0x80, PARTS = HEIGHT * PITCH / 0x1000000 + 2 };
static uint32_t note_places(uint32_t *seen, uint32_t first, uint32_t last, const ProMfTrace *t) {
    for (uint32_t part = first >> 24, va = first; part <= last >> 24; ++part, va = part << 24) {
        uint32_t p = part < GUARDED ? 0u : where(va);
        if (p == 1u || (part >= GUARDED && part < 0x86u && (p & ~2u) != part << 24)) return 0;
        *seen++ = p;
    }
    return last >> 24 < GUARDED || still_mapped(t);   /* noted first, then checked */
}
static uint32_t moved(const uint32_t *seen, uint32_t first, const uint16_t *at) {
    uint32_t va = (uintptr_t)at;
    return va >> 24 >= GUARDED && where(va) != seen[(va >> 24) - (first >> 24)];
}

/* Memory group 0 lies below 0x80000000, where no window shows a change. Two signs together say that
 * the place still belongs to this photo. Both are asked again before every row.
 * 1. Stock still counts a photo as being taken or saved: bit 0x2000 for a single photo, bit 8 for a
 *    series. It tests the same two bits (0x020DE224) before it lets Playback have more than its small
 *    layout, 0x2A69C000 to 0x49310FFF, which none of the three places touches. Later on it gives
 *    Playback the full layout only when every bit is clear (0x0117BF7C).
 * 2. Stock's own records: the row, the memory mode, and Playback's claim on the full layout. */
static ProMemRow place;          /* used under the lock */
static uint32_t is_low(const ProMfTrace *t) { return !t->pa_hi && t->pa_lo < 0x80000000u; }
static uint32_t still_ours(void) { return (RD(0x01CBF4D8u) & 0x2008u) && pro_mem_row_there(&place); }

static uint32_t validate(const uint8_t *job, const uint32_t *d, const uint32_t *stack, uint32_t lr, ProMfTrace *t) {
    t->drive = RD8(0x01C97EBCu);
    if (!stack || lr != 0x0230465Cu || (uintptr_t)d != (uintptr_t)job + 0x38u || stack[5] != 1u) return PRO_MF_BAD_CALL;
    /* 0x906: 2 for a captured still, 0 when playback develops a file. Noted first, so the message about
     * a photo without the filter comes for a wrong drive mode too, and only for captured stills. */
    t->kind = job[0x906];
    if (!drive_known(t->drive)) return PRO_MF_BAD_DRIVE;
    t->tag = RD(job + 0x2c) & 0xffffu;
    t->va = d[1];
    t->pa_lo = d[2];
    t->pa_hi = d[3];
    t->flags = d[10];
    t->handle = stack[0x64 / 4];
    t->depth = job[PRO_JOB_DEPTH_OFF];
    if (t->kind != 2u || job[PRO_JOB_GEOMETRY_OFF] || !t->tag || t->tag > 0x7fffu) return PRO_MF_BAD_JOB;
    uint64_t base = (uint64_t)d[5] << 32 | d[4], pa = (uint64_t)d[3] << 32 | d[2];
    if (d[0] > 3u || !d[0] != (pa < 0x80000000u) || pa != base + OFFSET || d[6] != (uint32_t)HEIGHT * PITCH || d[7] != PITCH ||
        d[8] != WIDTH * 2u || d[9] != HEIGHT || !(d[10] & 0x10000000u) || d[11] || t->va & 63u)
        return PRO_MF_BAD_SHAPE;
    if (RD8(0x0399B348u) || RD8(0x02FECD64u) <= 8u) return PRO_MF_BAD_POOL;
    volatile const uint32_t *r = ROW;
    uint32_t n = 0;
    for (; n < 512u; ++n, r += 14)
        if ((r[0] & 0xffffu) == t->tag && (r[2] & 255u) == d[0] && r[4] == d[4] && r[5] == d[5] &&
            r[8] == PLANE && r[9] == PITCH && r[11] == 8921u) break;
    if (n == 512u) return PRO_MF_BAD_POOL;
    place = (ProMemRow){ n, r[0], d[0], d[4], d[5] };
    if (!t->handle) return PRO_MF_BAD_MAP;
    return still_mapped(t) ? PRO_MF_NONE : PRO_MF_BAD_MAP;
}

/* The black level stock took from this very frame, chosen as at 0x02321EB0. It is on the
 * 16-bit scale at every depth, and so is the plane: stock moves both down by two bits
 * only for a 14-bit file (0x02321EFC, 0x022983D0). Stock fills these words in step 217,
 * before the RAW to YC step. 0x0129D578 reads two bytes of a table in memory and waits for
 * nothing at these indexes (only from 0x720000 up). 0 when one of the four is not plausible. */
static uint32_t frame_blacks(const uint8_t *job, uint32_t *each) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 4u; ++i) {
        const int32_t w = (int32_t)RD(job + 0xed0u + i * 4u);
        const uint32_t v = job[0xd45] ? ((w > 0 ? (uint32_t)w : 0u) + 256u) >> 9
                                      : ((uint32_t (*)(uint32_t))0x0129D578u)(0x1fc35u + i * 2u);
        if (v < 3900u || v > 4400u) return 0;
        if (each) each[i] = v;
        sum += v;
    }
    return (sum + 2u) / 4u;
}
static uint32_t frame_black(const uint8_t *job) { return frame_blacks(job, 0); }

static uint32_t merge(uint32_t mode, uint32_t option, const uint8_t *job, uint16_t *raw, ProMfTrace *t) {
    const uint32_t wide = t->depth != 0x15u && t->depth != 0x29u;
    const uint32_t sat = PRO_IMX461_SAT_16B;
    uint32_t ob = 0;
    uint16_t *line = raw;

    /* These three subtract the black level. ES FAST gives 12-bit frames (depth 41), whose
     * scale is not known. Those, and a frame without a plausible level, stay ordinary. */
    if ((mode == PRO_MF_GND || mode == PRO_MF_DGO || (mode == PRO_MF_STAR && option == 2u)) &&
        (t->depth == 0x29u || !(ob = frame_black(job)))) {
        drop_planes();
        return PRO_MF_BAD_JOB;
    }
    const uint32_t low = is_low(t);
    if (low && mode != PRO_MF_GND) return PRO_MF_BAD_SHAPE;      /* only the loop below asks before every row */
    if (PRO_MF_OFFERED(PRO_MF_GND) && mode == PRO_MF_GND) {
        const uint32_t first = (uintptr_t)raw;
        uint32_t seen[PARTS];
        if (!note_places(seen, first, first + HEIGHT * PITCH - 1u, t)) return PRO_MF_BAD_MAP;
        for (uint32_t y = 0; y < HEIGHT; ++y, line += LINE) {
            const uint32_t gain = pro_live_gnd_gain_q15_for_row(y, HEIGHT, option);
            if (gain == 32768u) break;
            /* Not one more write. t->changed tells how far it got, 0 for an untouched photo. */
            if (low && !still_ours()) return PRO_MF_BAD_POOL;
            if (moved(seen, first, line) || moved(seen, first, line + LINE - 1)) return PRO_MF_BAD_MAP;
            /* Stock empties the caches before it maps a window (0x012B9360), but not for low memory.
             * Lines of an older photo could still be there. The loop reads ahead inside its own row only. */
            if (low) flush(line, PITCH);
            pro_mf_gnd_row((uint32_t *)line, WIDTH, ob, gain);
            t->changed += WIDTH;
            flush(line, PITCH);
        }
        return PRO_MF_MERGED;
    }
    if (!PRO_MF_OFFERED(PRO_MF_ND)) return PRO_MF_BAD_JOB;   /* a constant, so nothing below is in that build */
    if (!drive_fits(mode, t->drive) || (mode == PRO_MF_ND && nd_refused())) {
        drop_planes();
        return PRO_MF_BAD_DRIVE;
    }

    uint32_t gap = now() - group.last, press = 0;
    if (gap > 300u) press = __atomic_fetch_and(&events, ~EV_PRESS, __ATOMIC_ACQ_REL) & EV_PRESS;
    /* A fresh press ends an unfinished burst. Single shots may each add a frame. */
    if (group.count && (group.chosen != (mode << 8 | option) || group.depth != wide ||
        (press && mode != PRO_MF_STAR && t->drive != DRIVE_STILL) || (mode != PRO_MF_STAR && gap > 12000u)))
        group.count = 0;
    /* Only the first two frames of an AE bracket form the pair. */
    if (mode == PRO_MF_DGO && group.count >= 2u) { group.last = now(); return PRO_MF_SKIPPED; }

    const uint32_t need = mode == PRO_MF_ND ? 2u : 1u;
    if (group.count && (group.planes != need || plane_row(0) != group.pa[0] ||
                        (need == 2u && plane_row(1) != group.pa[1]))) group.count = 0;
    const uint32_t first = !group.count;
    if (first) {
        if (!take_planes(need)) return PRO_MF_NO_MEMORY;
        group.chosen = mode << 8 | option;
        group.depth = wide;
        __atomic_fetch_and(&events, ~EV_PRESS, __ATOMIC_RELAXED);
    }
    uint32_t va[2] = { 0, 0 }, handle[2] = { 0, 0 }, open = 0, result = PRO_MF_HELD;
    for (; open < need; ++open) {
        t->plane[open] = (uint32_t)(group.pa[open] >> 24);
        if (((map_fn)0x02312F18u)(OWNER, group.pa[open], PLANE, 0, &va[open], &handle[open]) ||
            !handle[open] || !va[open]) break;
    }
    if (open != need) result = PRO_MF_NO_WINDOW;
    else if (mode == PRO_MF_ND) {
        const uint32_t end = group.count + 1u == 1u << option;
        t->target = 1u << option;
        for (uint32_t y = 0; y < HEIGHT && !stopped(); ++y, line += LINE) {
            uint32_t *sum = (uint32_t *)(uintptr_t)va[y >= SUM_ROWS] + (y % SUM_ROWS) * WIDTH;
            if (end) lnd_finish(line, sum, WIDTH, option);
            else pro_lnd_accum_raw16(line, sum, WIDTH, first);
            flush(line, PITCH);
            flush(sum, WIDTH * 4u);
        }
        if (end) result = PRO_MF_MERGED;
    } else {
        uint16_t *held = (uint16_t *)(uintptr_t)va[0];
        FocusMaps *f = (FocusMaps *)(uintptr_t)(va[0] + HEIGHT * PITCH);
        ProSwDgoParams p = { WIDTH, (uint16_t)ob, (uint16_t)sat, 0, 0, 0, 0 };
        uint32_t swap = 0, write = 1;
        if (mode == PRO_MF_DGO) {
            t->target = 2;
            if (!first) {
                t->gain_q8 = pair_gain(held, raw, ob, sat, &swap);
                if (t->gain_q8 < 288u || t->gain_q8 > 4096u) { result = PRO_MF_BAD_PAIR; write = 0; }
                else {
                    p.ev_gain_q8 = (uint16_t)t->gain_q8;
                    p.num_samples = HEIGHT * LINE;
                    p.lcg_weight_q8 = (uint16_t)pro_dgo_shadow_weight(swap ? raw : held, swap ? held : raw, LINE, &p);
                    p.num_samples = WIDTH;
                }
            }
        } else if (mode == PRO_MF_FOCUS) {
            /* Stock shows the frame count it will take. Without one, every
             * frame carries the stack so far. */
            t->target = RD(0x01C97ECCu);
            if (t->target < 2u || t->target > 999u || RD8(0x01C97ED4u) == 1u) t->target = 0;
            write = !t->target || group.count + 1u >= t->target;
            focus_measure(raw, f->now);
            t->changed = focus_choose(f, first);
        }
        for (uint32_t y = 0; result != PRO_MF_BAD_PAIR && y < HEIGHT && !stopped(); ++y, line += LINE, held += LINE) {
            uint32_t dirty = write && !first;
            if (first) copy_row((uint32_t *)held, (const uint32_t *)line);
            else if (mode == PRO_MF_STAR)
                trail_row((uint32_t *)line, (uint32_t *)held, ob, option == 2u ? 248u : 0u);
            else if (mode == PRO_MF_DGO)
                t->changed += pro_dgo_fuse_bayer16(swap ? line : held, swap ? held : line, line, &p);
            else {
                focus_blend(held, line, f, y);
                if (write) copy_row((uint32_t *)line, (const uint32_t *)held);
            }
            if (dirty) flush(line, PITCH);
            flush(held, PITCH);
        }
        if (mode == PRO_MF_FOCUS) flush(f, sizeof(*f));
        if (!first && write) result = PRO_MF_MERGED;
    }
    while (open) {
        --open;
        (void)((unmap_fn)0x02313520u)(handle[open], &va[open]);
    }
    group.last = now();
    if (stopped()) return PRO_MF_BAD_POOL;      /* leave() returns the planes */
    if (result == PRO_MF_HELD || result == PRO_MF_MERGED || result == PRO_MF_BAD_PAIR) t->count = ++group.count;
    /* A finished stack starts again on the next frame. */
    if (t->target && group.count >= t->target) {
        drop_planes();
        if (mode == PRO_MF_DGO) { group.count = 2; group.chosen = mode << 8 | option; group.depth = wide; }
    }
    return result;
}

#ifdef PRO_CAPTURE_MERGE
uint32_t pro_mf_put(const uint8_t *job, const uint32_t *d, const uint32_t *stack, uint32_t lr,
                    const uint16_t *file, uint32_t up, const uint32_t black[4], uint32_t *wrote) {
    static ProMfTrace t;                            /* used under the lock */
    uint32_t mine[4], seen[PARTS];
    if (!enter()) return PRO_MF_BUSY;
    uint32_t result = validate(job, d, stack, lr, &t);
    if (!result && !frame_blacks(job, mine)) result = PRO_MF_BAD_JOB;
    if (!result && file) {
        const uint32_t first = t.va + OFFSET, low = is_low(&t), white = 0xffffu >> up;
        uint16_t *line = (uint16_t *)(uintptr_t)first;
        if (!note_places(seen, first, first + HEIGHT * PITCH - 1u, &t)) result = PRO_MF_BAD_MAP;
        /* Stock's picture starts at the second row of the file. */
        const uint16_t *from = file + LINE;
        for (uint32_t y = 0; !result && y < HEIGHT; ++y, line += LINE, from += LINE) {
            const uint32_t c = ((y + 1u) & 1u) * 2u;
            const int32_t move[2] = { black[c] ? (int32_t)mine[c] - (int32_t)(black[c] << up) : 0,
                                      black[c + 1u] ? (int32_t)mine[c + 1u] - (int32_t)(black[c + 1u] << up) : 0 };
            if (low && !still_ours()) { result = PRO_MF_BAD_POOL; break; }
            if (moved(seen, first, line) || moved(seen, first, line + LINE - 1)) { result = PRO_MF_BAD_MAP; break; }
            if (low) flush(line, PITCH);
            for (uint32_t x = 0; x < WIDTH; ++x) {
                const uint32_t s = from[x];
                int32_t v = (int32_t)(s << up) + move[x & 1u];
                if (!s || v < 0) v = 0;
                if (s >= white || v > 0xffff) v = (int32_t)(white << up);
                line[x] = (uint16_t)v;
            }
            flush(line, PITCH);
            *wrote = y + 1u;
        }
    }
    leave();
    return result;
}
#endif

__attribute__((used, noinline)) static void mf_frame(const uint8_t *job, const uint32_t *d,
                                                     const uint32_t *stack, uint32_t lr) {
    uint32_t c = __atomic_load_n(&chosen, __ATOMIC_ACQUIRE);
    if (!c || !enter()) return;
    ProMfTrace *t = &g_pro_mf_trace;
    __atomic_add_fetch(&t->sequence, 1u, __ATOMIC_ACQ_REL);
    for (uint32_t *w = &t->mode; w < (uint32_t *)(t + 1); ++w) *w = 0;
    t->mode = c >> 8;
    t->option = c & 255u;
    t->start = now();
    uint32_t result = validate(job, d, stack, lr, t);
    if (!result) result = merge(t->mode, t->option, job, (uint16_t *)(uintptr_t)(t->va + OFFSET), t);
    t->stop = now();
    t->result = result;
    __atomic_add_fetch(&t->sequence, 1u, __ATOMIC_RELEASE);
    leave();
}

#ifdef PRO_CAPTURE_MERGE
#define MF_ENTRY "mf_frame_all"
__attribute__((used, noinline)) static void mf_frame_all(const uint8_t *job, const uint32_t *d,
                                                         const uint32_t *stack, uint32_t lr) {
    mf_frame(job, d, stack, lr);
    pro_cap_frame(job, d, stack, lr);
}
#else
#define MF_ENTRY "mf_frame"
#endif

/* Stock caller FP = SP + 0xec. Its lease handle is at SP + 0x64. All twelve
 * arguments and LR are preserved for the stock call. */
__attribute__((naked)) void pro_mf_tramp_owned(void) {
    __asm__ volatile(
        "add    r12, sp, #0xec\n\t"
        "cmp    r11, r12\n\t"
        "cmpeq  r2, #0\n\t"
        "addeq  r12, sp, #0x98\n\t"
        "cmpeq  r3, r12\n\t"
        "push   {r0-r3, r12, lr}\n\t"
        "addeq  r2, sp, #24\n\t"
        "movne  r2, #0\n\t"
        "mov    r3, lr\n\t"
        "bl     " MF_ENTRY "\n\t"
        "pop    {r0-r3, r12, lr}\n\t"
        "ldr    pc, [pc, #-4]\n\t"
        ".word  0x0229c424\n\t");
}

/* SPDX-License-Identifier: GPL-2.0-only
 * One line in Playback that says why RAW CONVERSION did not merge a series.
 * Part of pro_osd_abgr_hook.c. Runs in its display interrupt when stock shows a picture:
 * it reads, draws and never waits.
 *
 * - Stock's settings list, its question and the result can all be on the screen here. So the
 *   line asks for no menu state. It takes only a place where every pixel is empty.
 * - All texts have one box of one size at one of three places. The box carries its own marks, so
 *   it is found again in any picture memory, also when stock has copied it there.
 * - It goes by time, when the next conversion starts, and with Playback. The one about a restart
 *   has no end: it is there whenever Playback is. Only pixels that still have its own colors are
 *   cleared.
 * - Each picture looks through one place at most: the first three in a row, then two in a second. */
#include "pro_stack_series.h"

enum { NOTE_SHOW = 600, NOTE_WAIT = 12000, NOTE_AGAIN = 50, /* 10 ms steps */
       NOTE_CHARS = 36, NOTE_W = NOTE_CHARS * 12 - 2 + 32, NOTE_H = 34, NOTE_PLACES = 3 };

static const char *const kNoteText[] = {
    0, "NOT MERGED: SET RAW TO UNCOMPRESSED", "NOT MERGED: PHOTOS DO NOT MATCH", "NOT MERGED: PHOTO MISSING",
    "NOT MERGED: CARD ERROR", "NOT MERGED: CARD BUSY", "NOT MERGED: NO MEMORY", "NOT MERGED: NO EXPOSURE PAIR",
    "NOT MERGED: NOTHING IN FOCUS", "CARD ERROR: RESTART CAMERA",
#if PRO_SERIES_HDR
    "NOT MERGED: LIGHT OR SCENE CHANGED",
#endif
};
static struct {
    u32 seen, since, tried;
    u8 on, shown, used;                                 /* used: a box was drawn since the camera started */
    u8 place, fixed, fails;                             /* fixed: the box has found its place */
} s_note;

#ifdef __arm__
#define NOTE_TICKS() (*(volatile const u32 *)0x0005C104u)
#else
extern u32 note_ticks;
#define NOTE_TICKS() note_ticks
#endif

/* What memory holds, not an older copy: other hardware can draw into this layer too. */
static void note_fresh(const u32 *p, u32 pixels) {
#ifdef __arm__
    const uintptr_t end = (uintptr_t)(p + pixels);
    for (uintptr_t a = (uintptr_t)p & ~(uintptr_t)63u; a < end; a += 64u)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)p; (void)pixels;
#endif
}
static int note_empty(const u32 *p, int stride) {
    for (int i = 0; i < NOTE_H; ++i, p += stride) {
        note_fresh(p, NOTE_W);
        for (int j = 0; j < NOTE_W; ++j) if (p[j]) return 0;
    }
    return 1;
}
static int note_y(int H, u32 place) { return place == 0u ? H - H / 6 : place == 1u ? H / 6 - NOTE_H : (H - NOTE_H) / 2; }

__attribute__((noinline))
static void series_note(u32 *fb, int stride, int W, int H, int play) {
    const u32 say = pro_ser_notice(), now = NOTE_TICKS();
    /* The count tells two conversions with the same reason apart. */
    const u32 n = say ? __atomic_load_n(&g_pro_ser_trace.sequence, __ATOMIC_RELAXED) << 8 | (say & 255u) : 0u;
    if (n != s_note.seen) {
        s_note.seen = n;
        s_note.since = now;
        s_note.shown = s_note.fixed = s_note.fails = s_note.place = 0u;
        s_note.on = say && say < sizeof kNoteText / sizeof kNoteText[0];
    }
    if (say == PRO_SER_SAY_RESTART) s_note.on = (u8)play;
    else if (s_note.on && (!play || now - s_note.since >= (s_note.shown ? (u32)NOTE_SHOW : (u32)NOTE_WAIT))) s_note.on = 0u;
    if ((!s_note.on && !s_note.used) || W < NOTE_W || H < 6 * NOTE_H + 6 || stride < W) return;

    /* The last row holds three marks: the frame color, a fixed one, and the text's number in blue. */
    const u32 back = abgr(14, 18, 24, 232), mark = abgr(15, 18, 24, 232), ink = pro_live_tint(UI_C_WARN | 255u);
    const u32 tag = back + ((s_note.seen & 15u) << 8);
    const int left = (W - NOTE_W) / 2;
    for (u32 k = 0; k < NOTE_PLACES; ++k) {
        u32 *box = fb + note_y(H, k) * stride + left, *last = box + (NOTE_H - 1) * stride;
        note_fresh(box, 1u);
        note_fresh(last, 3u);
        const u32 color = box[0];
        if (last[1] != mark || last[0] != color || last[2] - back > 0xF00u || ((last[2] - back) & 255u)) continue;
        if (s_note.on && s_note.fixed && s_note.place == k && last[2] == tag && color == ink) return;
        const u32 old = last[2];
        for (int i = 0; i < NOTE_H; ++i) {
            u32 *p = box + i * stride;
            note_fresh(p, NOTE_W);
            for (int j = 0; j < NOTE_W; ++j) if (p[j] == back || p[j] == color || p[j] == mark || p[j] == old) p[j] = 0u;
        }
        clean_rect_dcache((u32)(uintptr_t)fb, stride, W, H, left, note_y(H, k), NOTE_W, NOTE_H);
    }
    if (!s_note.on || (s_note.fails >= (s_note.shown ? 1u : (u32)NOTE_PLACES) && now - s_note.tried < NOTE_AGAIN)) return;

    const int y = note_y(H, s_note.place);
    u32 *box = fb + y * stride + left, *last = box + (NOTE_H - 1) * stride;
    if (!note_empty(box, stride)) {
        s_note.tried = now;
        s_note.fails = s_note.fails < 252u ? (u8)(s_note.fails + 1u) : 4u;
        /* Try the next place. A line that is already there moves only after two seconds. */
        if (!s_note.shown || !(s_note.fails & 3u)) {
            s_note.fixed = 0u;
            s_note.place = (u8)((s_note.place + 1u) % NOTE_PLACES);
        }
        return;
    }
    const char *text = kNoteText[s_note.seen & 255u];
    int len = 0;
    while (text[len]) ++len;
    osd_fill_rect(fb, stride, W, H, left, y, NOTE_W, NOTE_H, back);
    osd_fill_rect(fb, stride, W, H, left, y, NOTE_W, 3, ink);
    osd_draw_str(fb, stride, W, H, left + (NOTE_W - len * 12 + 2) / 2, y + 12, text, 2, ink);
    last[0] = ink; last[1] = mark; last[2] = tag;
    clean_rect_dcache((u32)(uintptr_t)fb, stride, W, H, left, y, NOTE_W, NOTE_H);
    s_note.fixed = s_note.used = 1u;
    s_note.fails = 0u;
    if (!s_note.shown) { s_note.shown = 1u; s_note.since = now; }
}

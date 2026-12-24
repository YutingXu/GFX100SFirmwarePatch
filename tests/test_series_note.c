/* SPDX-License-Identifier: GPL-2.0-only
 * The line in Playback about a series that was not merged.
 * cc -DPRO_SAVED_SERIES -ffunction-sections -Wl,-dead_strip -Ipayload/src tests/test_series_note.c -o /tmp/test_note && /tmp/test_note
 * On ELF hosts use -Wl,--gc-sections in place of -Wl,-dead_strip. */
#include <stdio.h>
#include <string.h>
#include "pro_osd_abgr_hook.c"
#undef NDEBUG
#include <assert.h>

u32 note_ticks;
static u8 red;
u8 gfx_pro_ui_get_starlight(void) { return red; }
ProSerTrace g_pro_ser_trace;
static u32 notice;                                      /* conversion * 256 + reason */
u32 pro_ser_notice(void) { g_pro_ser_trace.sequence = notice >> 8; return notice & 255u; }

enum { MAXW = 1312, MAXH = 1000, N = MAXW * MAXH };
static u32 a[N], b[N], c[N], was[N];
static int W, H, S;
static u32 used(const u32 *fb) { u32 n = 0; for (int i = 0; i < S * H; ++i) n += fb[i] != 0; return n; }
static int same(const u32 *p, const u32 *q) { return !memcmp(p, q, (size_t)(S * H) * 4u); }
static void show(u32 *fb) { series_note(fb, S, W, H, 1); }
static void only_empty(const u32 *fb) {
    for (int i = 0; i < S * H; ++i) if (fb[i] != was[i]) assert(!was[i] && i % S < W);
}
static void fresh(int w, int h, int s) {
    W = w; H = h; S = s; red = 0;
    memset(a, 0, sizeof a); memset(b, 0, sizeof b); memset(c, 0, sizeof c); memset(was, 0, sizeof was);
    memset(&s_note, 0, sizeof s_note);
    notice = 0; note_ticks = 0xfffffff0u;               /* the clock may wrap */
}
static void block(u32 *fb, u32 place) { for (int i = 0; i < NOTE_W; i += 40) fb[(note_y(H, place) + 20) * S + (W - NOTE_W) / 2 + i] = 0x11223344u; }

int main(void) {
    static const int size[][3] = { { 1024, 768, 1024 }, { 1280, 960, 1312 }, { 640, 480, 640 } };
    enum { REASONS = sizeof kNoteText / sizeof kNoteText[0] };
    assert(REASONS == 10 + PRO_SERIES_HDR && PRO_SER_SAY_RESTART == 9 && PRO_SER_SAY_LIGHT == 10);
    for (int k = 0; k < 3; ++k) for (u32 r = 1; r < REASONS; ++r) {
        if (r == PRO_SER_SAY_RESTART) continue;         /* has no end, see below */
        fresh(size[k][0], size[k][1], size[k][2]);
        show(a); show(b);
        assert(!used(a) && !used(b));                   /* nothing without a reason */
        assert(strlen(kNoteText[r]) <= NOTE_CHARS);
        for (const char *t = kNoteText[r]; *t; ++t) if (*t != ' ') {
            int any = 0;
            for (int i = 0; i < 7; ++i) any |= pro_glyph5x7(*t)[i];
            assert(any);                                /* every letter exists */
        }
        notice = 0x700u + r;
        show(a); show(b);
        assert(used(a) == NOTE_W * NOTE_H && same(a, b));
        only_empty(a);
        memcpy(was, a, sizeof a);
        note_ticks += NOTE_SHOW - 1;
        show(a); assert(same(was, a));                  /* stays as it is */
        memset(a, 0, sizeof a); show(a); assert(same(was, a));      /* stock has drawn the screen anew */
        memcpy(c, a, sizeof a);                         /* stock copies one picture memory into another */
        ++note_ticks;
        show(a); show(b);
        assert(!used(a) && !used(b));                   /* gone by time */
        note_ticks += 5000; show(c); assert(!used(c));  /* also where we have never drawn it */
        show(a); assert(!used(a));                      /* and not back */
    }

    /* the same reason again; a conversion that merged; a value that is no reason */
    fresh(1024, 768, 1024); notice = 0x101; show(a); note_ticks += NOTE_SHOW; show(a); assert(!used(a));
    notice = 0x201; show(a); assert(used(a));
    notice = 0; show(a); assert(!used(a));
    notice = 0x400 + REASONS; show(a); assert(!used(a));

    /* another conversion while the line is there: new text and new time in both pictures */
    fresh(1024, 768, 1024); notice = 0x101; show(a); show(b); memcpy(c, a, sizeof a);
    note_ticks += NOTE_SHOW - 1; notice = 0x208; show(a); show(b);
    assert(!same(a, c) && same(a, b) && used(a) == NOTE_W * NOTE_H);
    note_ticks += NOTE_SHOW - 1; notice = 0x308; show(a); assert(used(a));
    note_ticks += NOTE_SHOW - 1; show(a); assert(used(a));
    ++note_ticks; show(a); show(b); assert(!used(a) && !used(b));

    /* the restart line stays, in every picture, and is there again when Playback is entered again */
    fresh(1024, 768, 1024); notice = 0x105; show(a); notice = 0x209; show(a); assert(used(a) == NOTE_W * NOTE_H); memcpy(c, a, sizeof a);
    for (int i = 0; i < 9; ++i) { note_ticks += NOTE_WAIT; show(a); show(b); assert(same(a, c) && same(b, c)); }
    series_note(a, S, W, H, 0); assert(!used(a)); show(a); assert(same(a, c));
    memset(a, 0xFF, (size_t)(S * H) * 4u); show(a); memset(a, 0, sizeof a); note_ticks += 4 * NOTE_AGAIN; show(a); assert(used(a) == used(c));

    /* the last place, found in the third picture; then the same place in every picture */
    fresh(1024, 768, 1024); notice = 0x102;
    block(a, 0); block(a, 1); memcpy(was, a, sizeof a);
    show(a); assert(same(a, was)); show(a); assert(same(a, was)); show(a); only_empty(a); assert(!same(a, was));
    memset(b, 0, sizeof b); show(b); assert(b[note_y(H, 2) * S + W / 2] && !b[note_y(H, 0) * S + W / 2]);
    note_ticks += NOTE_SHOW; show(a); assert(same(a, was));

    /* the other picture memory has no room at this place: the line stays calm, then moves for both */
    fresh(1024, 768, 1024); notice = 0x102; show(a); block(b, 0); memcpy(was, b, sizeof b); memcpy(c, a, sizeof a);
    for (int i = 0; i < 90; ++i) { show(a); show(b); assert(same(a, c) && same(b, was)); note_ticks += 1; }
    for (int i = 0; i < 90; ++i) { show(a); show(b); note_ticks += 2; }
    assert(!a[note_y(H, 0) * S + W / 2] && a[note_y(H, 1) * S + W / 2] && b[note_y(H, 1) * S + W / 2]);
    only_empty(b);

    /* a full screen in front: no pixel changes, few looks; shown when the screen is free, given up in the end */
    fresh(1024, 768, 1024); notice = 0x102;
    for (int i = 0; i < S * H; ++i) c[i] = 0x000000FFu; /* black, not empty */
    memcpy(was, c, sizeof c);
    u32 looks = 0;
    for (int i = 0; i < 600; ++i) { const u32 p = s_note.place; show(c); looks += p != s_note.place; if (i % 6) note_ticks += 2; }
    assert(same(c, was) && looks >= 15 && looks <= 3 + 1000 / NOTE_AGAIN + 1);
    note_ticks += NOTE_AGAIN; show(a); assert(used(a)); note_ticks += NOTE_SHOW - 1; show(a); assert(used(a));
    ++note_ticks; show(a); assert(!used(a));
    fresh(1024, 768, 1024); notice = 0x102; block(a, 0); block(a, 1); block(a, 2); show(a); note_ticks += NOTE_WAIT; show(b); assert(!used(b));

    /* stock draws over a part: only our own pixels go */
    fresh(1024, 768, 1024); notice = 0x104; show(a);
    for (int i = 0; i < 300; ++i) a[(note_y(H, 0) + 10) * S + 300 + i] = 0x55667788u;
    note_ticks += NOTE_SHOW; show(a); assert(used(a) == 300);

    /* shooting: the line goes and does not come back */
    fresh(1024, 768, 1024); notice = 0x105; show(a); series_note(a, S, W, H, 0); assert(!used(a)); show(a); assert(!used(a));

    /* the red theme is switched on */
    fresh(1024, 768, 1024); notice = 0x107; show(a); memcpy(c, a, sizeof a);
    red = 1; show(a); assert(used(a) == used(c) && !same(a, c));
    note_ticks += NOTE_SHOW; show(a); assert(!used(a));

    /* too small a picture */
    fresh(320, 240, 320); notice = 0x101; show(a); assert(!used(a));
    puts("PASS");
    return 0;
}

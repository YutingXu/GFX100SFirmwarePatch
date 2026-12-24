/* SPDX-License-Identifier: GPL-2.0-only
 * Short messages of ours over the shooting view. GFX100S 2.13.
 *
 * Stock redraws a whole screen in one of two ways, by the flag at +0x1E in its table
 * of screens (0x0400B5F4). Without it, 0x03C006F0 runs the warning handler 0x03BFE36C,
 * which leaves through 0x03BFEEDC if no stock warning is active: our first hook. With
 * it, as for Live View, 0x03BFEF04 only notes a warning, the screen's own code clears
 * the picture and draws, and our second hook at 0x03BFF3D0 comes after that, if no
 * stock warning is active. So a stock warning always goes first. We raise no stock
 * warning number: while one is active, stock refuses some keys. Nothing of
 * stock's changes but the drawing flag "a box is shown", as for stock's own.
 *
 * There is no hook for events and no timer. A box goes by time: the first picture
 * that stock draws after its time is over comes without it. Lost and stopped photos
 * are noticed while drawing; stock redraws by itself when a photo has been saved.
 * Only an Fn1 press asks for a redraw, from the Fn1 path that was there already. That
 * is a note for the UI task's own loop, as for stock's "show the last screen".
 * Nothing here waits or takes a lock. */
#include "pro_message.h"
#include "pro_multiframe.h"
#include "pro_native_menus.h"
#include "pro_live_tint.h"
#ifdef PRO_HDR_JPEG
#include "pro_hdr_heif_neon.h"
#endif
#ifdef PRO_HDR_HEIF
#include "pro_hdr_still.h"
#endif
#ifdef PRO_MOVIE_RAW
#include "pro_movie_raw.h"
#endif
#ifdef PRO_CLARITY_AHEAD
#include "pro_clarity_async.h"
#endif
#ifdef PRO_CAPTURE_MERGE
#include "pro_capture.h"
#include "pro_stack_series.h"
#endif

static uint32_t put(char *o, uint32_t n, const char *s) {
    while (*s && n < 31u) o[n++] = *s++;
    o[n] = 0;
    return n;
}

static uint32_t number(char *o, uint32_t n, uint32_t v) {
    char d[11];
    uint32_t i = 10u;
    d[10] = 0;
    do { d[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    return put(o, n, d + i);
}

uint32_t pro_msg_text(char out[32], uint32_t kind, const char *mode, const char *option, uint32_t frame, uint32_t total) {
    uint32_t n = 0u;
    out[0] = 0;
    if (kind == PRO_MSG_LOST) {
        if (!frame || frame > 999u) return 0u;
        n = number(out, put(out, 0u, "PHOTO "), frame);
        /* Above 9 the total makes the line wider than a label may be. */
        if (total >= frame && total <= 9u) n = number(out, put(out, n, " OF "), total);
        return put(out, n, " LOST");
    }
    if (kind == PRO_MSG_NOT_READY || kind == PRO_MSG_STOPPED || kind == PRO_MSG_SKIPPED || kind == PRO_MSG_INCOMPLETE) {
        if (!mode || !*mode) return 0u;
        return put(out, put(out, 0u, mode), kind == PRO_MSG_STOPPED ? " STOPPED" : kind == PRO_MSG_SKIPPED ? " SKIPPED" :
                   kind == PRO_MSG_INCOMPLETE ? " INCOMPLETE" : " NOT READY");
    }
    if (kind == PRO_MSG_FN) {
        if (!mode || !*mode || !option || !*option) return 0u;
        return put(out, put(out, put(out, 0u, mode), ": "), option);
    }
    if (kind == PRO_MSG_SHOT) return put(out, 0u, frame ? "SCREENSHOT SAVED" : "SCREENSHOT NOT SAVED");
    if (kind == PRO_MSG_RESTART) return put(out, 0u, "RESTART THE CAMERA");
    if (kind == PRO_MSG_14_BIT) return put(out, 0u, "ND64: USE 14-BIT RAW");
    if (kind == PRO_MSG_ONE_MORE) return put(out, 0u, "ONE MORE PHOTO");
    if (kind == PRO_MSG_HDR_DARK) return put(out, 0u, "HDR: NO HIGHLIGHTS");
    if (kind == PRO_MSG_HDR_SKIPPED) return put(out, 0u, "HDR JPEG SKIPPED");
    if (kind == PRO_MSG_HEIF_SKIPPED) return put(out, 0u, "HDR HEIF SKIPPED");
    if (kind == PRO_MSG_NOT_RAW) return put(out, 0u, "CLIP IS NOT RAW");
    if (kind == PRO_MSG_UNFINISHED) return put(out, 0u, "PHOTO UNFINISHED");
    if (kind == PRO_MSG_COUNT) return put(out, 0u, "CHANGE FRAME COUNT");
#ifdef PRO_CAPTURE_MERGE
    if (kind == PRO_MSG_TO_STOP) return put(out, 0u, "HALF PRESS TO STOP");
    if (kind == PRO_MSG_MERGING) return put(out, number(out, put(out, 0u, "MERGING "), frame > 99u ? 99u : frame), " %");
    if (kind == PRO_MSG_WHY && frame != PRO_CAP_STOPPED && frame != PRO_CAP_NEEDS_ES) {
        static const struct { uint8_t why; char text[21]; } k[] = {
            { PRO_SER_SAY_PACKED, "USE UNCOMPRESSED RAW" }, { PRO_SER_SAY_NO_MATCH, "PHOTOS DO NOT MATCH" },
            { PRO_SER_SAY_MISSING, "PHOTO NOT FOUND" }, { PRO_SER_SAY_CARD, "CARD ERROR" }, { PRO_SER_SAY_BUSY, "CARD BUSY" },
            { PRO_SER_SAY_MEMORY, "NOT ENOUGH MEMORY" }, { PRO_SER_SAY_NO_PAIR, "HDR: NO PAIR" },
            { PRO_SER_SAY_RESTART, "RESTART THE CAMERA" }, { PRO_SER_SAY_LIGHT, "HDR: LIGHT CHANGED" },
            { PRO_CAP_NEEDS_RAW, "TURN RAW ON" }, { PRO_CAP_NEEDS_3, "AE BKT: 3 FRAMES" }, { PRO_CAP_LOST, "PHOTOS NOT MERGED" },
            { PRO_CAP_NEEDS_CONT, "AE BKT: CONTINUOUS" }, { PRO_CAP_NEEDS_BOTH, "3 FRAMES, CONTINUOUS" } };
        for (uint32_t i = 0u; i < sizeof k / sizeof k[0]; ++i) if (k[i].why == frame) return put(out, 0u, k[i].text);
        return 0u;
    }
    if (kind == PRO_MSG_TAKING || kind == PRO_MSG_DONE || kind == PRO_MSG_WHY) {
        if (!mode || !*mode) return 0u;
        n = put(out, 0u, mode);
        if (kind == PRO_MSG_DONE) return put(out, n, " MERGED");
        if (kind == PRO_MSG_WHY) return put(out, n, frame == PRO_CAP_STOPPED ? " STOPPED" : " NEEDS ES");
        n = number(out, put(out, n, " "), frame);
        return number(out, put(out, n, "/"), total);
    }
#endif
    return 0u;
}

#if (defined(__arm__) && !defined(PRO_HOST_TEST) && defined(PRO_MESSAGES)) || defined(PRO_MSG_SIM)
#ifndef PRO_MSG_SIM       /* the host test has its own */
#define RD8(a)  (*(const volatile uint8_t *)(uintptr_t)(a))
#define RD16(a) (*(const volatile uint16_t *)(uintptr_t)(a))
#define RD32(a) (*(const volatile uint32_t *)(uintptr_t)(a))
#define WR8(a, v) (*(volatile uint8_t *)(uintptr_t)(a) = (v))
#define WR32(a, v) (*(volatile uint32_t *)(uintptr_t)(a) = (v))
#define FN(a, ...) ((uint32_t (*)(__VA_ARGS__))(uintptr_t)(a))
#define STATE ((volatile uint32_t *)(uintptr_t)0x03A2F318u)   /* text position and style of the UI library */
#endif

enum {                       /* 10 ms ticks */
    SHOW = 400u,
    FN_SHOW = 200u,          /* only confirms what the user just did */
    GAP = 300u,              /* photos closer together than this are one series */
    STALE = 1000u,           /* a stopped series is no news after this; a lost photo always is */
    STATE_ROW = 5u           /* clear of exposure, battery, shots left, and the date that stock shows for some seconds */
};

static struct {
    /* Written by the UI task at an Fn1 press. gen is odd during a change, 0 before the first. */
    volatile uint32_t gen, menu, value, action, since;
    /* Our box is in the last picture, and until when. Written by the drawing side. */
    volatile uint32_t box, until;
    /* Drawing side only. */
    uint32_t kind, mode, frame, total, noted, from, drawn;
#ifdef PRO_CAPTURE_MERGE
    const char *name;
#endif
    uint32_t lost_seen, stopped_seen, missed_seen, trace_seen, started;
    uint32_t gnd_told, gnd_seq, gnd_last;
#ifdef PRO_MOVIE_RAW
    uint32_t raw_seen;
#endif
    uint32_t hdr_started, hdr_skipped, hdr_dark, hdr_last, hdr_told;
    uint32_t sum, quiet, looked;     /* see due() */
#ifdef PRO_CLARITY_AHEAD
    uint32_t jobs_seen;
#endif
} S;
static char g_line[32];

/* Shooting mode, no change of mode under way (power-off included), and stock
 * still lets the UI open screens. */
static uint32_t usable(void) {
    return RD8(0x01CBFC98u) == 3u && !RD8(0x01CBFC9Bu) && !RD8(0x01CBFFDAu);
}

#if defined(PRO_MSG_FRAMES) || defined(PRO_CLARITY_AHEAD) || defined(PRO_CAPTURE_MERGE)
static uint32_t still(void) {
    return RD16(0x01CC6424u) != 0x208u && !(RD32(0x01CBF518u) & 0x04000000u);
}
#endif

static uint32_t ticks10(void) { return RD32(0x0005C104u); }

/* Stock's condition 0x0208: a clip is about to start. */
static uint32_t clip_starts(void) { return FN(0x0115966Cu, uint32_t)(0x02080000u); }

/* UI task, Fn1 path only. Stores "show the last screen" unless another screen is
 * already wanted, which then draws everything anyway. Not while a clip starts. */
static void redraw(void) { if (usable() && !clip_starts()) FN(0x02123E70u, uint32_t)(0x50Au); }

#ifdef PRO_CAPTURE_MERGE
void gfx_pro_msg_refresh(void) { redraw(); }
#endif

void gfx_pro_msg_fn(uint32_t menu_id, uint32_t value) {
    if (!usable()) return;
    __atomic_add_fetch(&S.gen, 1u, __ATOMIC_ACQ_REL);
    S.menu = menu_id;
    S.value = value;
    S.action = menu_id ? gfx_pro_native_menus_get_val(PRO_MENU_PRO_FN_SHORTCUTS) : 0u;
    S.since = ticks10();
    __atomic_add_fetch(&S.gen, 1u, __ATOMIC_RELEASE);
    redraw();
}

uint32_t gfx_pro_msg_box_shown(void) {
    if (!usable() || !S.box) return 0u;
    if ((int32_t)(ticks10() - S.until) < 0) return 1u;
    /* Its time is over, but nothing has redrawn the view. This press does, the next one counts. */
    S.box = 0u;
    redraw();
    return 1u;
}

/* ---- Drawing side ---- */
/* The same tests that keep stock's own warning text off the screen (0x03C26EC4). */
static uint32_t stock_shows_text(void) {
    static const uint16_t k[] = { 0x85u, 0x91u, 0x92u, 0x312u, 0x6Cu, 0x6Du, 0x6Eu, 0x6Fu, 0x5A2u };
    uint32_t screen = RD16(0x03AB7C70u) & 0xFFFu;
    if (screen == 0xF8u || screen == 0xFCu || screen == 0xFEu || screen == 0x107u) return 0u;
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); ++i)
        if (RD8(0x03AB7C2Cu + k[i]) == 1u) return 0u;
    return RD32(0x03AB7F74u) != 1u;
}

/* The text goes to stock from the stack, not from our memory, so stock prints it in its own fixed letters, 20 wide. The
 * letters of the menu look closer to stock's warnings, but stock has to load them anew for every picture of the view:
 * in the emulator it then redrew the view 8 times in 5 s, not 40. */
static void line(const char *s, uint32_t row, uint32_t rows) {
    uint32_t keep[17], night = pro_live_red(), font = RD32(0x03A2F310u), n = 0u;
    char text[32];
    while (n < 31u && s[n]) { text[n] = s[n]; ++n; }
    text[n] = 0;
    if (!n) return;
    for (uint32_t i = 0u; i < 17u; ++i) keep[i] = STATE[i];
    /* The view can leave its origin (x and y, 16 bits each) at something it drew. */
    const uint32_t origin = RD32(0x03A25164u);
    WR32(0x03A25164u, 0u);
    STATE[8] = STATE[9] = STATE[14] = STATE[15] = 0u;         /* its scale, turn and clip too: 0 is "none" */
    /* Stock's box: columns 1 to 32, rows of 24, font 12, white at 80 percent. Black in Starlight. A line that
     * stays is only as wide as its text and a column on each side, so it covers less of the picture. */
    const int from = row == STATE_ROW && n < 30u ? (int)((32u - n) / 2u) : 1;
    FN(0x03BF4464u, int, int, int, int, uint32_t, uint32_t, uint32_t)(
        from, (int)row, 33 - from, (int)(row + rows - 1u), 12u, night ? 0u : 7u, 0xCCu);
    FN(0x03BF3DD4u, uint32_t)(11u);
    uint32_t ink = night ? pro_live_tint(0xFFFFFFFFu) : 0x000000FFu;
    FN(0x03FCA5F4u, uint32_t, uint32_t, uint32_t, uint32_t)(ink >> 24, ink >> 16 & 255u, ink >> 8 & 255u, ink & 255u);
    FN(0x03BF3008u, uint32_t, uint32_t, uint32_t, const char *, uint32_t, uint32_t, uint32_t, uint32_t,
       uint32_t, uint32_t, uint32_t)(0u, (640u - 20u * n) / 2u, (row - 1u) * 24u + (rows * 24u - 36u) / 2u, text,
                                     0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0u, 0xFFFFu, 0xFFFFu);
    for (uint32_t i = 0u; i < 17u; ++i) STATE[i] = keep[i];
    WR32(0x03A25164u, origin);
    FN(0x03BF3DD4u, uint32_t)(font);
}

#ifdef PRO_MJPEG
/* The start of ProMovieMjpeg in pro_movie_mjpeg.c. Its counters only go up. */
extern struct { uint32_t a[12], dead, ended, skipped; } g_pro_movie_mjpeg;
enum { MODE_MJPEG = 0x80u };     /* no PRO_MF code */
#endif

static const char *mode_name(uint32_t mode) {
#ifdef PRO_MJPEG
    if (mode == MODE_MJPEG) return "MJPEG";
#endif
    static const uint8_t k[][2] = {
        { PRO_MF_ND, PRO_MENU_LIVE_ND }, { PRO_MF_DGO, PRO_MENU_DRIVE_SW_DGO },
        { PRO_MF_STAR, PRO_MENU_STAR_TRAILS }, { PRO_MF_FOCUS, PRO_MENU_FOCUS_STACK },
        { PRO_MF_GND, PRO_MENU_LIVE_GND } };
    for (uint32_t i = 0u; i < 5u; ++i) if (k[i][0] == mode) return gfx_pro_native_menus_row_label(k[i][1]);
    return 0;
}

static void note(uint32_t kind, uint32_t mode, uint32_t frame, uint32_t total, uint32_t now) {
    S.kind = kind; S.mode = mode; S.frame = frame; S.total = total; S.noted = now; S.drawn = 0u;
}

/* What happened since the last picture. A record that is being written is read at the next one. */
/* now can be read just before a photo ends, so its age can be below 0. */
static uint32_t fresh(uint32_t now, uint32_t stop) { return (int32_t)(now - stop) <= (int32_t)STALE; }

/* The photo is saved, but without its gradient, whatever the reason was. Only for captured stills (kind 2), not for
 * a file that playback develops. The drive is tested before the depth is read, so depth says nothing here. */
static uint32_t gnd_skipped(uint32_t result, uint32_t kind) {
    return kind == 2u && (result == PRO_MF_BAD_SHAPE || result == PRO_MF_BAD_POOL || result == PRO_MF_BAD_MAP ||
                          result == PRO_MF_BAD_DRIVE || result == PRO_MF_BAD_JOB);
}

/* LIVE GND, after a photo: one box for a whole series. q counts two for every photo. */
static void gnd(uint32_t now, uint32_t q, uint32_t stop, uint32_t skipped) {
    uint32_t n = (q - S.gnd_seq) >> 1;
    if (n > 10u) n = 10u;                                        /* photos since the last look */
    if ((int32_t)(stop - S.gnd_last) > (int32_t)(GAP * n)) S.gnd_told = 0u;
    S.gnd_seq = q;
    S.gnd_last = stop;
    if (skipped && !S.gnd_told && S.kind != PRO_MSG_INCOMPLETE && fresh(now, stop)) note(PRO_MSG_SKIPPED, PRO_MF_GND, 0u, 0u, now);
}

#ifndef PRO_MSG_FRAMES
/* LIVE GND only. The record holds the last photo, so in a burst the next one can write over it
 * before a picture is drawn. */
static void news(uint32_t now) {
    uint32_t q = __atomic_load_n(&g_pro_mf_trace.sequence, __ATOMIC_ACQUIRE);
    if (!S.started) { S.started = 1u; S.trace_seen = q & ~1u; }  /* old results are not news */
    if ((q & 1u) || q == S.trace_seen) return;
    uint32_t mode = g_pro_mf_trace.mode, result = g_pro_mf_trace.result, stop = g_pro_mf_trace.stop, changed = g_pro_mf_trace.changed,
             kind = g_pro_mf_trace.kind;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_pro_mf_trace.sequence, __ATOMIC_RELAXED) != q) return;
    S.trace_seen = q;
    if (mode == PRO_MF_GND) {
        /* Stopped after some rows: this photo has a part of its gradient. Told every time. */
        uint32_t part = changed && (result == PRO_MF_BAD_MAP || result == PRO_MF_BAD_POOL);
        gnd(now, q, stop, !part && gnd_skipped(result, kind));
        if (part && fresh(now, stop)) note(PRO_MSG_INCOMPLETE, PRO_MF_GND, 0u, 0u, now);
    } else S.gnd_told = 0u;
}
#else
static void news(uint32_t now) {
    uint32_t lost = __atomic_load_n(&g_pro_mf_lost.count, __ATOMIC_ACQUIRE);
    uint32_t stopped = __atomic_load_n(&g_pro_mf_lost.stopped, __ATOMIC_ACQUIRE);
    uint32_t missed = __atomic_load_n(&g_pro_mf_lost.missed, __ATOMIC_ACQUIRE);
    uint32_t q = __atomic_load_n(&g_pro_mf_trace.sequence, __ATOMIC_ACQUIRE);
    if (!S.started) {        /* after a start or a change of slot: old counts are not news */
        S.started = 1u; S.lost_seen = lost; S.stopped_seen = stopped; S.missed_seen = missed; S.trace_seen = q & ~1u;
    }
    if (lost != S.lost_seen) {
        uint32_t frame = g_pro_mf_lost.frame, total = g_pro_mf_lost.total;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_pro_mf_lost.count, __ATOMIC_RELAXED) != lost) return;
        S.lost_seen = lost;
        S.trace_seen = q & ~1u;  /* matters more than the series that stopped with it */
        note(PRO_MSG_LOST, 0u, frame, total, now);
        return;
    }
    if (S.kind == PRO_MSG_LOST) return;                          /* after that box */
    /* LIVE GND kept the photo, but without a finished gradient. Counted, because the
     * next photo of a burst writes over the trace. */
    if (stopped != S.stopped_seen) {
        S.stopped_seen = stopped;
        gnd(now, q & ~1u, now, 1u);
        return;
    }
    /* LIVE ND had all its frames, but no photo came for the picture. All photos stay ordinary. */
    if (missed != S.missed_seen) {
        S.missed_seen = missed;
        S.trace_seen = q & ~1u;  /* "one more photo" is over */
        note(PRO_MSG_STOPPED, PRO_MF_ND, 0u, 0u, now);
        return;
    }
    /* A series that could not start, or one that had to stop. The photo itself is saved. */
    if ((q & 1u) || q == S.trace_seen) return;
    uint32_t mode = g_pro_mf_trace.mode, result = g_pro_mf_trace.result, ended = g_pro_mf_trace.lost, stop = g_pro_mf_trace.stop,
             kind = g_pro_mf_trace.kind;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_pro_mf_trace.sequence, __ATOMIC_RELAXED) != q) return;
    S.trace_seen = q;
    if (S.kind == PRO_MSG_ONE_MORE) S.kind = PRO_MSG_NONE;       /* the next photo is here */
    if (mode == PRO_MF_GND) { gnd(now, q, stop, gnd_skipped(result, kind)); return; }
    S.gnd_told = 0u;
    if (!fresh(now, stop)) return;
    if (result == PRO_MF_ONE_MORE) { note(PRO_MSG_ONE_MORE, 0u, 0u, 0u, now); return; }
    if (result != PRO_MF_NO_MEMORY) return;
    if (ended) note(PRO_MSG_STOPPED, mode, 0u, 0u, now);
    else if (still()) note(PRO_MSG_NOT_READY, mode, 0u, 0u, now);
}

#endif

#ifdef PRO_MJPEG
/* A clip that MJPEG ended early, or that was recorded with the normal codec instead. */
static void mjpeg_news(uint32_t now) {
    static uint32_t started, ended, skipped;
    uint32_t e = __atomic_load_n(&g_pro_movie_mjpeg.ended, __ATOMIC_RELAXED), k = __atomic_load_n(&g_pro_movie_mjpeg.skipped, __ATOMIC_RELAXED);
    if (started && (e != ended || k != skipped) && S.kind != PRO_MSG_LOST)
        note(g_pro_movie_mjpeg.dead ? PRO_MSG_RESTART : e != ended ? PRO_MSG_STOPPED : PRO_MSG_SKIPPED, MODE_MJPEG, 0u, 0u, now);
    started = 1u; ended = e; skipped = k;
}
#endif

#ifdef PRO_HDR_JPEG
/* JPEG QUALITY HDR, but the photo was saved as an ordinary JPEG. One box for a whole series, as for LIVE GND. */
static void hdr_news(uint32_t now) {
    uint32_t skipped = g_pro_uhdr_log.skipped, dark = g_pro_uhdr_log.dark;
    if (!S.hdr_started) { S.hdr_started = 1u; S.hdr_skipped = skipped; S.hdr_dark = dark; }
    if (skipped == S.hdr_skipped && dark == S.hdr_dark) return;
    if (S.kind && S.kind != PRO_MSG_HDR_DARK && S.kind != PRO_MSG_HDR_SKIPPED) return;      /* after that box */
    uint32_t kind = skipped != S.hdr_skipped ? PRO_MSG_HDR_SKIPPED : PRO_MSG_HDR_DARK;
    S.hdr_skipped = skipped;
    S.hdr_dark = dark;
    if (now - S.hdr_last > GAP || kind > S.hdr_told) S.hdr_told = 0u;
    S.hdr_last = now;
    if (S.hdr_told) return;
    S.hdr_told = kind;
    note(kind, 0u, 0u, 0u, now);
}
#endif

#ifdef PRO_CLARITY_AHEAD
/* Stills, and none of stock's own screens "storing" (0x112, 0x508, 0x509). */
static uint32_t clarity_may(void) {
    uint32_t screen = RD16(0x01CC6424u);
    return still() && screen != 0x112u && screen != 0x508u && screen != 0x509u;
}

/* A photo was saved with an unfinished picture: a mixer job of it was left out after 10 s of waiting, or failed with the lock.
 * Said for each such photo, also if CLARITY SPEED is on OFF by now. What can't be shown now is owed. Without AHEAD since
 * the start nothing is counted. */
static void clarity_news(uint32_t now) {
    if (S.kind == PRO_MSG_UNFINISHED && !clarity_may()) S.kind = PRO_MSG_NONE;
    if (S.kind || !clarity_may()) return;                        /* after the box that is there */
    if (__atomic_load_n(&g_pro_clarity_mix.jobs_failed, __ATOMIC_ACQUIRE) != S.jobs_seen) note(PRO_MSG_UNFINISHED, 0u, 0u, 0u, now);
}
#endif

#ifdef PRO_HDR_HEIF
/* A photo converted in Playback became a TIFF. Told in the next shooting view. */
static void heif_news(uint32_t now) {
    static uint32_t skipped, stuck;      /* from 0, like the counters: the camera may have started in Playback */
    uint32_t s = g_pro_hdr_still.skipped, k = g_pro_hdr_still.stuck;
    if ((s == skipped && k == stuck) || S.kind) return;     /* after that box */
    note(k != stuck ? PRO_MSG_RESTART : PRO_MSG_HEIF_SKIPPED, 0u, 0u, 0u, now);
    skipped = s; stuck = k;
}
#endif

#ifdef PRO_CAPTURE_MERGE
/* A series during capture: which frame, then how far the merge is. It reads count + 1 photos, 201,889 KB each. */
static uint32_t capture_text(uint32_t now) {
    const char *name = g_pro_cap.mode == PRO_SER_PAIR ? "HDR" : g_pro_cap.mode == PRO_SER_TRAILS ? "STAR TRAILS" : "LIVE ND";
    const uint32_t state = __atomic_load_n(&g_pro_cap.state, __ATOMIC_ACQUIRE), total = g_pro_cap.count + 1u;
    static uint32_t seen, started;
    const uint32_t ended = __atomic_load_n(&g_pro_cap.ended, __ATOMIC_ACQUIRE);
    if (!started) { started = 1u; seen = ended; }
    if (state == PRO_CAP_MERGING) {
        const uint32_t busy = g_pro_ser_trace.sequence & 1u, part = busy ? g_pro_ser_trace.kbytes / (2019u * total) : 0u;
        S.kind = PRO_MSG_NONE;
        return pro_msg_text(g_line, (now / 200u) & 1u ? PRO_MSG_TO_STOP : PRO_MSG_MERGING, 0, 0, part, 0u);
    }
    if (state != PRO_CAP_IDLE) {
        S.kind = PRO_MSG_NONE;
        return pro_msg_text(g_line, PRO_MSG_TAKING, name, 0, g_pro_cap.shown, g_pro_cap.mode == PRO_SER_PAIR ? 3u : total);
    }
    if (ended != seen) {
        seen = ended;
        note(g_pro_cap.why ? PRO_MSG_WHY : PRO_MSG_DONE, 0u, g_pro_cap.why, 0u, now);
        S.name = name;
    }
    return 0u;
}
#endif

/* The first question of every picture: can there be anything to say? If not, that is all we do in stock's redraw. A box or a
 * mode that is on always counts. The rest are counts that only go up: their sum is compared with the sum before the last
 * look that went to its end and found nothing. What a look could not show or finish reading does not become quiet. */
static uint32_t due(void) {
#ifdef PRO_MSG_FRAMES
    return 1u;
#else
    uint32_t on = S.kind | S.box, sum = g_pro_mf_trace.sequence + S.gen;
#ifdef PRO_CAPTURE_MERGE
    on |= g_pro_cap.state | pro_ser_mode();
    sum += g_pro_cap.ended;
#endif
#ifdef PRO_CLARITY_AHEAD
    on |= g_pro_clarity_mix.jobs_failed ^ S.jobs_seen;
#endif
#ifdef PRO_MJPEG
    sum += g_pro_movie_mjpeg.ended + g_pro_movie_mjpeg.skipped;
#endif
#ifdef PRO_HDR_JPEG
    sum += g_pro_uhdr_log.skipped + g_pro_uhdr_log.dark;
#endif
#ifdef PRO_HDR_HEIF
    sum += g_pro_hdr_still.skipped + g_pro_hdr_still.stuck;
#endif
#ifdef PRO_MOVIE_RAW
    uint32_t raw_state;
    sum += pro_movie_raw_ordinary(&raw_state);
    on |= raw_state;
#endif
    S.sum = sum;
    return on || !S.looked || sum != S.quiet;
#endif
}

/* Draws at most one box or line. Returns when a box has to go, or 0 without a box. */
static uint32_t picture(uint32_t now) {
    news(now);
#ifdef PRO_CAPTURE_MERGE
    if (capture_text(now)) {
        if (!stock_shows_text() || FN(0x03BFE118u, uint32_t)(0x2Cu) != 1u) return 0u;
        line(g_line, STATE_ROW, 2u);
        return 0u;
    }
#endif
#ifdef PRO_MJPEG
    mjpeg_news(now);
#endif
    if (S.kind && (S.drawn ? now - S.from >= SHOW : S.kind != PRO_MSG_LOST && S.kind != PRO_MSG_NOT_RAW && now - S.noted > STALE)) S.kind = PRO_MSG_NONE;
#ifdef PRO_MOVIE_RAW
    /* RAW was set, but this clip is an ordinary one. After a lost photo and before all others: the clip can still be started
     * again, the photos of the others are saved. A box of HDR JPEG that comes meanwhile is shown after this one. */
    uint32_t raw_state, raw = pro_movie_raw_ordinary(&raw_state);
    if (raw != S.raw_seen && S.kind != PRO_MSG_LOST) { S.raw_seen = raw; note(PRO_MSG_NOT_RAW, 0u, 0u, 0u, now); }
#endif
#ifdef PRO_HDR_JPEG
    hdr_news(now);
#endif
#ifdef PRO_HDR_HEIF
    heif_news(now);
#endif
#ifdef PRO_CLARITY_AHEAD
    clarity_news(now);
#endif
    /* Stock's own rule for the screens that may show a warning. 0x2C has no sender. */
    if (!stock_shows_text() || FN(0x03BFE118u, uint32_t)(0x2Cu) != 1u) return 0u;
    if (S.kind) {
        const char *name = mode_name(S.mode);
#ifdef PRO_CAPTURE_MERGE
        if (S.kind >= PRO_MSG_TAKING) name = S.name;
#endif
        if (!pro_msg_text(g_line, S.kind, name, 0, S.frame, S.total)) { S.kind = PRO_MSG_NONE; return 0u; }
        if (!S.drawn) { S.drawn = 1u; S.from = now; if (S.kind == PRO_MSG_SKIPPED && S.mode == PRO_MF_GND) S.gnd_told = 1u; }
        line(g_line, 10u, 2u);
#ifdef PRO_CLARITY_AHEAD
        /* The jobs of one photo fail within its box: they are one piece of news. */
        if (S.kind == PRO_MSG_UNFINISHED) { S.jobs_seen = g_pro_clarity_mix.jobs_failed; line("RESTART THE CAMERA", 12u, 2u); }
#endif
        return (S.from + SHOW) | 1u;
    }
    uint32_t g = __atomic_load_n(&S.gen, __ATOMIC_ACQUIRE);
    uint32_t menu = S.menu, value = S.value, action = S.action, since = S.since;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (g && !(g & 1u) && __atomic_load_n(&S.gen, __ATOMIC_RELAXED) == g && now - since < FN_SHOW) {
        /* The action as the Fn1 menu calls it, which is shorter than some rows, then the choice. */
        uint32_t ok = menu ? pro_msg_text(g_line, PRO_MSG_FN, gfx_pro_native_menus_option_label(PRO_MENU_PRO_FN_SHORTCUTS, action, 1u),
                                          gfx_pro_native_menus_option_label(menu, value, 0u), 0u, 0u)
                           : pro_msg_text(g_line, PRO_MSG_SHOT, 0, 0, value, 0u);
        if (ok) { line(g_line, 10u, 2u); return (since + FN_SHOW) | 1u; }
    }
#ifdef PRO_MOVIE_RAW
    if (raw_state) {
        if (pro_msg_text(g_line, raw_state == 2u ? PRO_MSG_RESTART : PRO_MSG_NOT_RAW, 0, 0, 0u, 0u)) line(g_line, STATE_ROW, 2u);
        return 0u;
    }
#endif
#ifdef PRO_CAPTURE_MERGE
    /* A series mode stays on through the mode dial, movie and back, as a drive mode of stock does. Stock's icon shows only the
     * drive below it, so the name stands here, and what keeps it from working if the dial or a button brought another drive. */
    const uint32_t mode = still() ? pro_ser_mode() : 0u;
    if (mode == PRO_SER_ND || mode == PRO_SER_TRAILS || mode == PRO_SER_PAIR) {
        const char *name = mode == PRO_SER_PAIR ? "HDR MERGE" : mode == PRO_SER_TRAILS ? "STAR TRAILS" : "LIVE ND";
        uint32_t n = 0u;
        if (RD8(0x01C97EBCu) != (mode == PRO_SER_PAIR ? 5u : 0u)) n = pro_msg_text(g_line, PRO_MSG_NOT_READY, mode == PRO_SER_TRAILS ? "TRAILS" : name, 0, 0u, 0u);
        else if (mode == PRO_SER_PAIR) n = put(g_line, 0u, name);
        else if (RD8(0x01C97F42u) != 1u) n = pro_msg_text(g_line, PRO_MSG_WHY, name, 0, PRO_CAP_NEEDS_ES, 0u);
        else n = number(g_line, put(g_line, put(g_line, 0u, name), " "), 1u << pro_ser_option(mode));
        if (n) { line(g_line, STATE_ROW, 2u); return 0u; }
    }
#endif
#ifdef PRO_MSG_FRAMES
    /* A state that lasts, read anew at every redraw. */
    uint32_t kind;
    switch (still() ? pro_mf_status() : PRO_MF_READY) {
    case PRO_MF_NOT_READY:     kind = PRO_MSG_NOT_READY; break;
    case PRO_MF_NEEDS_RESTART: kind = PRO_MSG_RESTART; break;
    case PRO_MF_NEEDS_14_BIT:  kind = PRO_MSG_14_BIT; break;
    case PRO_MF_OTHER_COUNT:   kind = PRO_MSG_COUNT; break;
    default: return 0u;
    }
    if (pro_msg_text(g_line, kind, mode_name(pro_mf_mode()), 0, 0u, 0u)) line(g_line, STATE_ROW, 2u);
#endif
    S.quiet = S.sum;
    S.looked = 1u;
    return 0u;
}

static void draw(void) {
    uint32_t until = usable() ? picture(ticks10()) : 0u;
    if (until) {
        S.until = until;
        WR8(0x03AB7CB1u, 1u);     /* a box is shown, as stock notes its own */
    }
    S.box = until != 0u;
}

void gfx_pro_msg_draw(void) { if (due()) draw(); }

/* After the view has drawn itself. The same two tests as in front of 0x03BFEEDC. */
void gfx_pro_msg_draw_view(void) {
    if (due() && !RD8(0x01CBFCA3u) && !(RD32(0x03AB7CBCu) & 0x00FFFF00u)) draw();
}

#ifdef __arm__
/* Replaces the first word of 0x03BFEEDC: stock clears the flag "a box is shown"
 * and leaves. The handler has saved r4 to r11, and its frame is on r11. */
__attribute__((naked)) void gfx_pro_tramp_msg_draw(void) {
    __asm__ volatile(
        "movw  r3, #0x7c2c\n\t"
        "movt  r3, #0x03ab\n\t"
        "mov   r2, #0\n\t"
        "strb  r2, [r3, #0x85]\n\t"
        "bl    gfx_pro_msg_draw\n\t"
        "movw  r12, #0xeeec\n\t"
        "movt  r12, #0x03bf\n\t"
        "bx    r12\n\t");
}
/* Replaces the first word of 0x03BFF3D0: stock clears a byte and goes on. r4 to r11 are
 * the routine's own and stay. */
__attribute__((naked)) void gfx_pro_tramp_msg_draw_view(void) {
    __asm__ volatile(
        "movw  r3, #0x7c2c\n\t"
        "movt  r3, #0x03ab\n\t"
        "mov   r2, #0\n\t"
        "strb  r2, [r3, #0xd8]\n\t"
        "bl    gfx_pro_msg_draw_view\n\t"
        "movw  r12, #0xf3e0\n\t"
        "movt  r12, #0x03bf\n\t"
        "bx    r12\n\t");
}
#endif
#endif

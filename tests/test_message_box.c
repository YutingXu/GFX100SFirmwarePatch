/* SPDX-License-Identifier: GPL-2.0-only
 * Boxes come and go by time only, and only in a picture that is drawn anyway.
 * cc -DPRO_HOST_TEST -DPRO_MSG_SIM -I<tree>/payload/src test_message_box.c && ./a.out, also with -DPRO_HDR_JPEG, -DPRO_MOVIE_RAW,
 * -DPRO_CLARITY_AHEAD and all three */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#undef NDEBUG
static uint32_t mode_byte = 3u, ticks = 5000u, redraws, clip, movie, hidden, texts, lights, status, screen, ahead = 1u;
static uint32_t style[17];
static char shown[64];
static uint32_t rd(uint32_t a);
static uint32_t (*fn(uint32_t a))();
#define RD8(a)   ((uint8_t)rd(a))
#define RD16(a)  ((uint16_t)rd(a))
#define RD32(a)  rd(a)
#define WR8(a, v) ((void)(a), lights += (v))
#define WR32(a, v) (assert((a) == 0x03A25164u), (void)(v))
#define FN(a, ...) ((uint32_t (*)(__VA_ARGS__))fn(a))
#define STATE ((volatile uint32_t *)style)
#include "pro_message.c"

#ifdef PRO_MSG_FRAMES
ProMfLost g_pro_mf_lost;
#endif
ProMfTrace g_pro_mf_trace;
#ifdef PRO_HDR_HEIF
ProHdrStillState g_pro_hdr_still;
#endif
#ifdef PRO_HDR_JPEG
volatile ProUhdrLog g_pro_uhdr_log;
#endif
#ifdef PRO_CLARITY_AHEAD
ProClarityMix g_pro_clarity_mix;
#endif
static uint32_t rd(uint32_t a) {
    switch (a) {
    case 0x01CBFC98u: return mode_byte;
    case 0x0005C104u: return ticks;
    case 0x01CC6424u: return screen;
    case 0x01CBF518u: return movie ? 0x04000000u : 0u;
    default: return 0u;
    }
}
static uint32_t nop() { return 0u; }
static uint32_t may() { return !hidden; }
static uint32_t clip_() { return clip; }
static uint32_t redraw_(uint32_t what) { assert(what == 0x50Au && !clip); return ++redraws; }
static uint32_t text_(uint32_t a, uint32_t x, uint32_t y, const char *s) { (void)a; (void)x; (void)y; ++texts; if (shown[0]) strcat(shown, "/"); strcat(shown, s); return 0u; }
static uint32_t (*fn(uint32_t a))() {
    switch (a) {
    case 0x02123E70u: return (uint32_t (*)())redraw_;
    case 0x0115966Cu: return clip_;
    case 0x03BFE118u: return may;
    case 0x03BF3008u: return (uint32_t (*)())text_;
    case 0x03BF4464u: case 0x03BF3DD4u: case 0x03FCA5F4u: return nop;
    default: assert(!"no other stock call: no event, no timer, no wait"); return nop;
    }
}
#ifdef PRO_MSG_FRAMES
uint32_t pro_mf_status(void) { return status; }
#endif
uint8_t gfx_pro_ui_get_starlight(void) { return 0u; }
uint32_t pro_mf_mode(void) { return PRO_MF_ND; }
uint32_t gfx_pro_native_menus_get_val(uint32_t m) { return m == 8u ? ahead : 1u; }
const char *gfx_pro_native_menus_row_label(uint32_t m) { (void)m; return "ROW"; }
const char *gfx_pro_native_menus_option_label(uint32_t m, uint32_t v, uint32_t p) { (void)m; (void)v; return p ? "THEME" : "ON"; }

#ifdef PRO_MOVIE_RAW
static uint32_t raw_clips, raw_state;
uint32_t pro_movie_raw_ordinary(uint32_t *state) { *state = raw_state; return raw_clips; }
#endif
static const char *drawn(void) { shown[0] = 0; gfx_pro_msg_draw(); return shown; }
#ifdef PRO_MSG_FRAMES
static void lose(void) { g_pro_mf_lost.frame = 4u; g_pro_mf_lost.total = 9u; ++g_pro_mf_lost.count; }
static void trace(uint32_t result, uint32_t lost) {
    g_pro_mf_trace.mode = PRO_MF_ND; g_pro_mf_trace.result = result; g_pro_mf_trace.lost = lost; g_pro_mf_trace.kind = 2u; g_pro_mf_trace.stop = ticks; g_pro_mf_trace.sequence += 2u;
}
#endif
#define IS(s) assert(!strcmp(drawn(), s))
/* RAW was set and the clip is an ordinary one: 4 s from the first picture drawn, however late, then a line until the clip ends. */
static void raw(void) {
#ifdef PRO_MOVIE_RAW
    ticks += 2000u; redraws = 0u; IS(""); ++raw_clips; raw_state = 1u; hidden = 1u; IS(""); ticks += 3000u; hidden = 0u;
    IS("CLIP IS NOT RAW"); assert(gfx_pro_msg_box_shown()); ticks += 400u; IS("CLIP IS NOT RAW"); assert(!gfx_pro_msg_box_shown());
    raw_state = 0u; IS(""); raw_state = 2u; IS("RESTART THE CAMERA"); raw_state = 0u; IS("");
    /* A lost photo goes first, also when it comes second. */
    note(PRO_MSG_LOST, 0u, 4u, 9u, ticks); ++raw_clips; IS("PHOTO 4 OF 9 LOST"); ticks += 399u; IS("PHOTO 4 OF 9 LOST"); ticks += 1u;
    IS("CLIP IS NOT RAW"); note(PRO_MSG_LOST, 0u, 5u, 9u, ticks); IS("PHOTO 5 OF 9 LOST"); ticks += 400u; IS("");
#ifdef PRO_HDR_JPEG
    /* Before an HDR JPEG box, whichever was first. One that is still owed comes after it. */
    ticks += 1000u; ++g_pro_uhdr_log.skipped; ++raw_clips; IS("CLIP IS NOT RAW"); ticks += 400u; IS("HDR JPEG SKIPPED"); ticks += 400u; IS("");
    ticks += 1000u; ++g_pro_uhdr_log.dark; IS("HDR: NO HIGHLIGHTS"); ++raw_clips; IS("CLIP IS NOT RAW"); ticks += 400u; IS("");
#endif
    ticks += 1000u; assert(!redraws);
    puts("RAW clip messages: OK");
#endif
}
/* CLARITY SPEED: a photo gave up waiting for the mixer. */
static void clarity(void) {
#ifdef PRO_CLARITY_AHEAD
    static const char box[] = "PHOTO UNFINISHED/RESTART THE CAMERA";
    volatile ProClarityMix *m = &g_pro_clarity_mix;
    ticks += 2000u; redraws = 0u; IS("");
    /* The jobs of one photo: one box. A photo that gave up but lost nothing: none. */
    ++m->jobs_failed; m->photo_gave_up = 1u; IS(box); assert(gfx_pro_msg_box_shown());
    ++m->jobs_failed; ticks += 399u; IS(box); ticks += 1u; IS(""); assert(!gfx_pro_msg_box_shown());
    for (uint32_t k = 0u; k < 200u; ++k) { ++m->photo_gave_up; ticks += 50u; IS(""); }
    for (uint32_t k = 0u; k < 4u; ++k) { ++m->jobs_failed; IS(box); ticks += 400u; IS(""); }      /* every such photo */
    /* Not on stock's screens "storing", not with the dial on movies or as a clip starts, not under a warning. It is owed, however late. */
    static const uint16_t not[] = { 0x112u, 0x508u, 0x509u, 0x208u };
    for (uint32_t k = 0u; k < 6u; ++k) {
        ++m->jobs_failed;
        if (k < 4u) screen = not[k]; else if (k == 4u) movie = 1u; else hidden = 1u;
        for (uint32_t i = 0u; i < 30u; ++i) { IS(""); assert(!gfx_pro_msg_box_shown()); ticks += 100u; }
        screen = movie = hidden = 0u;
        IS(box);
        if (k < 4u) screen = not[k]; else if (k == 4u) movie = 1u; else ticks += 400u;      /* also away from the middle of a box */
        IS("");
        screen = movie = 0u; IS(""); ticks += 1000u;
    }
    /* The row says nothing about it: what is counted was lost with the lock. */
    ahead = 0u; for (uint32_t k = 0u; k < 30u; ++k) { IS(""); ticks += 100u; }
    ++m->jobs_failed; IS(box); ahead = 1u; IS(box); ahead = 0u; ticks += 400u; IS(""); ahead = 1u; IS("");
#ifdef PRO_HDR_JPEG
    ticks += 1000u; ++g_pro_uhdr_log.skipped; IS("HDR JPEG SKIPPED"); ++m->jobs_failed; IS("HDR JPEG SKIPPED"); ticks += 400u; IS(box); ticks += 400u; IS("");
#endif
    ticks += 1000u; assert(!redraws);
    puts("CLARITY SPEED messages: OK");
#endif
}
/* HDR HEIF: photos converted in Playback that became a TIFF, however long ago. The first one before any shooting view. */
static void heif_first(void) {
#ifdef PRO_HDR_HEIF
    ++g_pro_hdr_still.skipped; IS("HDR HEIF SKIPPED"); ticks += 400u; IS("");
#endif
}
static void heif(void) {
#ifdef PRO_HDR_HEIF
    ticks += 2000u; IS(""); mode_byte = 5u; g_pro_hdr_still.skipped += 3u; IS(""); ticks += 60000u; mode_byte = 3u;
    IS("HDR HEIF SKIPPED"); ticks += 400u; IS(""); ++g_pro_hdr_still.skipped; ++g_pro_hdr_still.stuck; IS("RESTART THE CAMERA"); ticks += 400u; IS("");
    puts("HDR HEIF messages: OK");
#endif
}
/* JPEG QUALITY HDR: photos that stayed ordinary, with other a box that goes first. */
static void hdr(void (*other)(void), const char *says) {
#ifdef PRO_HDR_JPEG
    ticks += 2000u; IS("");
    ++g_pro_uhdr_log.photos; IS("");                                 /* a photo with its gain map: no box */
    ++g_pro_uhdr_log.dark; IS("HDR: NO HIGHLIGHTS"); ticks += 399u; IS("HDR: NO HIGHLIGHTS"); ticks += 1u; IS("");
    ++g_pro_uhdr_log.skipped; IS("HDR JPEG SKIPPED"); ticks += 400u; IS(""); IS("");
    uint32_t boxes = 0u, on = 0u;
    ticks += 1000u;
    for (uint32_t k = 0u; k < 60u; ++k, ticks += 20u) {              /* a series: one box */
        if (k % 4u == 1u) ++g_pro_uhdr_log.skipped;
        uint32_t is = !strcmp(drawn(), "HDR JPEG SKIPPED");
        boxes += is && !on; on = is;
    }
    assert(boxes == 1u);
    ticks += 1000u; ++g_pro_uhdr_log.dark; IS("HDR: NO HIGHLIGHTS"); ++g_pro_uhdr_log.skipped; IS("HDR JPEG SKIPPED"); ticks += 400u; IS("");
    ticks += 1000u; other(); ++g_pro_uhdr_log.skipped; IS(says); ticks += 400u; IS("HDR JPEG SKIPPED"); ticks += 400u; IS("");
    ticks += 1000u; hidden = 1u; ++g_pro_uhdr_log.dark; IS(""); hidden = 0u; IS("HDR: NO HIGHLIGHTS"); ticks += 400u; IS(""); ticks += 1000u;
    puts("HDR JPEG messages: OK");
#else
    (void)other; (void)says;
#endif
}
#ifdef PRO_MSG_FRAMES
int main(void) {
    g_pro_mf_lost.count = 7u; g_pro_mf_trace.sequence = 12u; heif_first();
    IS("");                                                          /* old counts are not news */
    for (uint32_t k = 0u; k < 8u; ++k) {                             /* at any clock value, wrap included */
        ticks = k < 4u ? 9000u + k : 0u - 404u + k;
        lose(); IS("PHOTO 4 OF 9 LOST"); assert(gfx_pro_msg_box_shown());
        ticks += 399u; IS("PHOTO 4 OF 9 LOST"); ticks += 1u; IS(""); assert(!gfx_pro_msg_box_shown());
    }
    assert(!redraws);                                                /* none of that asked for a redraw */
    /* Lost while another view is open, or under a stock warning: kept, and its 4 s start when it shows. */
    ticks = 20000u; lose(); mode_byte = 5u; IS(""); mode_byte = 3u; hidden = 1u; IS(""); ticks += 6000u; hidden = 0u;
    IS("PHOTO 4 OF 9 LOST"); ticks += 400u; IS("");
    /* Fn1: one redraw is asked for. After 2 s it is gone with the next picture. */
    gfx_pro_msg_fn(5u, 1u); assert(redraws == 1u); IS("THEME: ON"); ticks += 199u; IS("THEME: ON"); ticks += 1u; IS("");
    gfx_pro_msg_fn(0u, 1u); IS("SCREENSHOT SAVED"); assert(gfx_pro_msg_box_shown() && redraws == 2u);
    /* Nothing redrew the view: the press after its time takes the box away, the next one counts. */
    ticks += 300u; assert(gfx_pro_msg_box_shown() && redraws == 3u); assert(!gfx_pro_msg_box_shown());
    gfx_pro_msg_fn(0u, 0u); IS("SCREENSHOT NOT SAVED"); ticks += 300u; IS("");
    /* A lost photo goes first; the Fn1 text does not cover it. */
    gfx_pro_msg_fn(5u, 1u); lose(); IS("PHOTO 4 OF 9 LOST"); ticks += 400u; IS("");
    /* Not while a clip starts, not outside the shooting view. */
    redraws = 0u; clip = 1u; gfx_pro_msg_fn(5u, 1u); assert(!redraws); clip = 0u; ticks += 300u; mode_byte = 5u; gfx_pro_msg_fn(5u, 1u); assert(!redraws && !gfx_pro_msg_box_shown()); IS(""); mode_byte = 3u;
    /* Series. */
    trace(PRO_MF_NO_MEMORY, 3u); IS("ROW STOPPED"); ticks += 400u; IS("");
    trace(PRO_MF_NO_MEMORY, 0u); IS("ROW NOT READY"); ticks += 400u; IS("");
    trace(PRO_MF_NO_MEMORY, 3u); ticks += 1001u; IS("");             /* too old */
    trace(PRO_MF_MERGED, 0u); IS("");
    trace(PRO_MF_NO_MEMORY, 3u); lose(); IS("PHOTO 4 OF 9 LOST"); ticks += 400u; IS("");
    ++g_pro_mf_lost.stopped; IS("ROW SKIPPED"); ticks += 400u; IS("");
    /* The counter and the record tell of the same photo: one box. The next series gets its own. */
    ++g_pro_mf_lost.stopped; trace(PRO_MF_BAD_MAP, 0u); g_pro_mf_trace.mode = PRO_MF_GND; IS("ROW SKIPPED"); IS("ROW SKIPPED"); ticks += 400u; IS(""); IS("");
    trace(PRO_MF_BAD_SHAPE, 0u); g_pro_mf_trace.mode = PRO_MF_GND; IS("ROW SKIPPED"); ticks += 400u; IS("");
    trace(PRO_MF_NO_MEMORY, 3u); ++g_pro_mf_trace.stop; IS("ROW STOPPED"); ticks += 400u; IS("");     /* ends just after the clock was read */
    ++g_pro_mf_lost.missed; IS("ROW STOPPED"); ticks += 400u; IS("");
    trace(PRO_MF_ONE_MORE, 0u); IS("ONE MORE PHOTO"); trace(PRO_MF_MERGED, 0u); IS("");       /* gone with the next photo */
    trace(PRO_MF_ONE_MORE, 0u); IS("ONE MORE PHOTO"); ++g_pro_mf_lost.missed; IS("ROW STOPPED"); ticks += 400u; IS("");
    trace(PRO_MF_ONE_MORE, 0u); ticks += 1001u; IS("");              /* too old */
    /* The series is over before anything was drawn: the older news must not come after it. */
    trace(PRO_MF_ONE_MORE, 0u); ++g_pro_mf_lost.missed; IS("ROW STOPPED"); IS("ROW STOPPED"); ticks += 400u; IS("");
    trace(PRO_MF_NO_MEMORY, 3u); ++g_pro_mf_trace.sequence; IS("");       /* half written: read at the next picture */
    ++g_pro_mf_trace.sequence; IS("ROW STOPPED"); ticks += 400u; IS("");
    /* The lasting line: no box, so a screenshot is not held back by it. */
    status = PRO_MF_NEEDS_14_BIT; lights = 0u; IS("ND64: USE 14-BIT RAW"); assert(!lights && !gfx_pro_msg_box_shown());
    ticks += 5000u; IS("ND64: USE 14-BIT RAW"); movie = 1u; IS(""); movie = 0u; status = PRO_MF_OTHER_COUNT; IS("CHANGE FRAME COUNT"); status = PRO_MF_READY; IS("");
    hdr(lose, "PHOTO 4 OF 9 LOST"); heif(); raw(); clarity();
    puts("boxes go by time, no event or timer: OK");
    return 0;
}
#else
static uint32_t kind = 2u;
static void trace(uint32_t mode, uint32_t result) {
    g_pro_mf_trace.mode = mode; g_pro_mf_trace.result = result; g_pro_mf_trace.kind = kind; g_pro_mf_trace.stop = ticks; g_pro_mf_trace.sequence += 2u;
}
static void skip(void) { trace(PRO_MF_GND, PRO_MF_BAD_MAP); }
int main(void) {
    (void)status; (void)movie;
    trace(PRO_MF_GND, PRO_MF_BAD_MAP); heif_first(); IS("");         /* from before the start: not news */
    for (uint32_t k = 0u; k < 8u; ++k) {                             /* at any clock value, wrap included */
        ticks = k < 4u ? 9000u + k : 0u - 404u + k;
        trace(PRO_MF_ND, PRO_MF_MERGED); IS("");                     /* another mode ends the series */
        trace(PRO_MF_GND, PRO_MF_BAD_MAP); IS("ROW SKIPPED"); assert(gfx_pro_msg_box_shown());
        ticks += 399u; IS("ROW SKIPPED"); ticks += 1u; IS(""); assert(!gfx_pro_msg_box_shown());
    }
    assert(!redraws);
    trace(PRO_MF_GND, PRO_MF_MERGED); IS(""); trace(PRO_MF_ND, PRO_MF_BAD_MAP); IS(""); trace(PRO_MF_ND, PRO_MF_NO_MEMORY); IS("");
    trace(PRO_MF_GND, PRO_MF_BAD_MAP); ticks += 1001u; IS("");       /* too old */
    trace(PRO_MF_GND, PRO_MF_BAD_MAP); ++g_pro_mf_trace.sequence; IS(""); ++g_pro_mf_trace.sequence; IS("ROW SKIPPED"); ticks += 400u; IS("");
    trace(PRO_MF_GND, PRO_MF_BAD_MAP); hidden = 1u; IS(""); ticks += 300u; hidden = 0u; IS("ROW SKIPPED"); ticks += 400u; IS("");
    trace(PRO_MF_GND, PRO_MF_BAD_MAP); ++g_pro_mf_trace.stop; IS("ROW SKIPPED"); ticks += 400u; IS("");  /* ends just after the clock was read */
    trace(PRO_MF_GND, PRO_MF_BAD_SHAPE); IS("ROW SKIPPED"); ticks += 400u; IS("");       /* memory group 0 */
    trace(PRO_MF_GND, PRO_MF_BAD_POOL); IS("ROW SKIPPED"); ticks += 400u; IS("");        /* entry already gone */
    trace(PRO_MF_GND, PRO_MF_BAD_DRIVE); IS("ROW SKIPPED"); ticks += 400u; IS("");       /* pre-shot, or a drive that does not fit */
    trace(PRO_MF_GND, PRO_MF_BAD_JOB); IS("ROW SKIPPED"); ticks += 400u; IS("");         /* 12 bits, or no black level that can be right */
    kind = 0u; trace(PRO_MF_GND, PRO_MF_BAD_JOB); IS(""); ticks += 400u;                 /* a file that playback develops */
    trace(PRO_MF_GND, PRO_MF_BAD_DRIVE); IS(""); ticks += 400u; kind = 2u;
    /* A series of 60 photos, every fourth without its gradient: one box, 4 s from the first. */
    uint32_t boxes = 0u, start = 0u, on = 0u, last = 0u;
    for (uint32_t k = 0u; k < 60u; ++k, ticks += 20u) {
        trace(PRO_MF_GND, k % 4u == 1u ? PRO_MF_BAD_SHAPE : PRO_MF_MERGED);
        uint32_t is = !strcmp(drawn(), "ROW SKIPPED");
        if (is && !on) { ++boxes; start = ticks; }
        if (is) last = ticks;
        on = is;
    }
    assert(boxes == 1u && last - start == 380u);
    /* Few pictures during a series: 8 photos in 8 s between two looks are still the same one. */
    for (uint32_t k = 0u; k < 8u; ++k) { ticks += 100u; trace(PRO_MF_GND, PRO_MF_BAD_SHAPE); }
    IS("");
    ticks += 301u; trace(PRO_MF_GND, PRO_MF_BAD_SHAPE); IS("ROW SKIPPED"); ticks += 400u; IS("");  /* the next series */
    /* Not shown yet, because stock had something to say: the box is still owed. */
    ticks += 301u; hidden = 1u; trace(PRO_MF_GND, PRO_MF_BAD_MAP); IS(""); ticks += 50u; trace(PRO_MF_GND, PRO_MF_MERGED); IS(""); hidden = 0u; IS("ROW SKIPPED"); ticks += 400u; IS("");
    /* A photo with a part of its gradient is always told, also inside a series that had its box. */
    ticks += 1000u; trace(PRO_MF_GND, PRO_MF_BAD_SHAPE); IS("ROW SKIPPED"); ticks += 100u;
    g_pro_mf_trace.changed = 5u; trace(PRO_MF_GND, PRO_MF_BAD_MAP); IS("ROW INCOMPLETE");
    g_pro_mf_trace.changed = 0u; ticks += 100u; trace(PRO_MF_GND, PRO_MF_BAD_SHAPE); IS("ROW INCOMPLETE"); ticks += 300u; IS("");
    ticks += 100u; g_pro_mf_trace.changed = 5u; trace(PRO_MF_GND, PRO_MF_BAD_MAP); IS("ROW INCOMPLETE"); ticks += 400u; IS("");
    trace(PRO_MF_GND, PRO_MF_MERGED); IS(""); g_pro_mf_trace.changed = 0u;     /* a finished gradient changes rows too */
    ticks += 1000u;
    gfx_pro_msg_fn(5u, 1u); assert(redraws == 1u); IS("THEME: ON"); ticks += 199u; IS("THEME: ON"); ticks += 1u; IS("");
    gfx_pro_msg_fn(0u, 1u); IS("SCREENSHOT SAVED"); assert(gfx_pro_msg_box_shown() && redraws == 2u);
    ticks += 300u; assert(gfx_pro_msg_box_shown() && redraws == 3u); assert(!gfx_pro_msg_box_shown());
    gfx_pro_msg_fn(0u, 0u); IS("SCREENSHOT NOT SAVED"); ticks += 300u; IS("");
    redraws = 0u; clip = 1u; gfx_pro_msg_fn(5u, 1u); assert(!redraws); clip = 0u; ticks += 300u; mode_byte = 5u; gfx_pro_msg_fn(5u, 1u);
    assert(!redraws && !gfx_pro_msg_box_shown()); IS("");
    mode_byte = 3u; clip = 0u; hdr(skip, "ROW SKIPPED"); heif(); raw(); clarity();
    puts("boxes go by time, no event or timer, without frame modes: OK");
    return 0;
}
#endif

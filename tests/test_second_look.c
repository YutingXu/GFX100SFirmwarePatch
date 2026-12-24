/* SPDX-License-Identifier: GPL-2.0-only
 * SECOND LOOK on the host: the real pro_subject.c with made-up stock memory, network and clock (see test_second_look.py).
 * `trace SEED MODE CUTOFF OPTION` prints everything a caller or the USB report can see, so builds can be compared.
 * `rules` checks what ON does. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static struct { uint32_t at; uint8_t b[4]; } s_cell[64] __attribute__((aligned(8)));
static void *mem(uint32_t a) {
    unsigned i = 0;
    while (i < 64 && s_cell[i].at != (a & ~3u)) { if (!s_cell[i].at) { s_cell[i].at = a & ~3u; break; } ++i; }
    assert(i < 64);
    return s_cell[i].b + (a & 3u);
}
#define IMAGE 0x00100000u
static uint8_t s_picture[2*640*480];
static uint8_t *host(uint32_t a) { return s_picture + (a - IMAGE); }

#include SUBJECT_C

/* ---- the rest of the camera ---- */
uint8_t g_pro_af_option[AFOPT_COUNT];
static uint64_t s_us = 5000000;
static uint32_t s_step_us = 500;                   /* one network step */
uint64_t gfx_pro_hil_hw_now_us(void) { return s_us; }

/* ---- the network: finishes after s_steps and answers what the script says ---- */
typedef struct { int32_t score; SnnBox box; } Say; /* 1/256 logit, and the place in the picture it was given */
static Say s_whole, s_close;                       /* what a look at the whole picture and at the crop find */
static uint32_t s_steps = 100, s_at, s_looks, s_crops;
static int s_is_crop;
int gfx_snn_check(const void *f, uint32_t n) { (void)f; (void)n; return 1; }
void gfx_snn_begin(const void *f, SnnWork *w) {
    (void)f; (void)w; s_at = 0; ++s_looks;
#ifdef PRO_SECOND_LOOK
    s_is_crop = s_busy == LOOK_WAIT;
#endif
    s_crops += (uint32_t)s_is_crop;
}
int gfx_snn_step(const void *f, SnnWork *w) { (void)f; (void)w; s_us += s_step_us; return ++s_at >= s_steps; }
static const Say *say(void) { return s_is_crop ? &s_close : &s_whole; }
void gfx_snn_point(const void *f, const SnnWork *w, unsigned c, int32_t *o) {
    (void)f; (void)w; (void)c;
    o[0] = say()->score; o[1] = (say()->box.x + say()->box.w/2)*512/3; o[2] = (say()->box.y + say()->box.h/2)*96; o[3] = 0;
}
uint32_t gfx_snn_boxes(const void *f, SnnWork *w, uint32_t kinds, int32_t slack, SnnBox *out, uint32_t max) {
    const SnnHeader *h = f;
    const int32_t s = say()->score - h->cutoff[0];
    (void)w; (void)max;
    if (!(kinds >> h->kind[0] & 1u) || s <= -slack) return 0;
    out[0] = say()->box; out[0].kind = h->kind[0]; out[0].score = (int16_t)s;
    return 1;
}
#ifdef PRO_SECOND_LOOK
int32_t gfx_snn_inside(const void *f, const SnnWork *w, unsigned c, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    const int32_t x = s_whole.box.x + s_whole.box.w/2, y = s_whole.box.y + s_whole.box.h/2;
    (void)f; (void)w; (void)c;
    return x >= x0 && x <= x1 && y >= y0 && y <= y1 ? s_whole.score : SNN_LOW;
}
#endif

static void put8(uint32_t a, uint32_t v) { *(uint8_t *)mem(a) = (uint8_t)v; }
static void put16(uint32_t a, uint32_t v) { *(uint16_t *)mem(a) = (uint16_t)v; }
static void put32(uint32_t a, uint32_t v) { *(uint32_t *)mem(a) = v; }
static void setup(uint32_t mode, int32_t c0, int32_t c1, int32_t c2, int32_t c3) {
    SnnHeader *h = (SnnHeader *)(void *)s_file;
    memset(h, 0, sizeof *h);
    h->magic = 0x32435347; h->version = 2; h->bytes = 1000; h->crc = 77; h->classes = 1; h->kind[0] = (uint8_t)mode;
    h->cutoff[0] = c0; h->cutoff[1] = c1; h->cutoff[2] = c2; h->cutoff[3] = c3;
    s_mode = (uint8_t)mode; s_ld.have = 1; s_file_ok = 1; s_model_crc = 77; s_bytes = 1000; s_primary = TRACKS;
    put32(0x03ADE068u, IMAGE); put16(0x03AD9D84u + 0x0c, 639); put16(0x03AD9D84u + 0x0e, 479);
    put8(0x01C97F22u, 1);                          /* wide: no box */
    put8(0x01C97F46u, 0); put8(0x01C97F47u, 0);
}
static AfTarget s_out[AF_TARGET_MAX];
static uint32_t s_mode_now;
static uint32_t pass(uint32_t ms) {
    s_us += ms*1000u - s_us % 1000u;
    put32(PRO_HIL_HW_TICK10MS_ADDR, (uint32_t)(s_us/10000u));
    for (int i = 0; i < 9000; ++i) s_picture[rand() % (int)sizeof s_picture] = (uint8_t)rand();
    return gfx_af_target_find(s_mode_now, 0, s_out);
}
static void paint(int noise) { for (unsigned i = 0; i < sizeof s_picture; ++i) s_picture[i] = (uint8_t)(noise ? (unsigned)rand() : i*7 + (i >> 9)*13); }

static void trace(uint32_t seed, uint32_t mode, int32_t c1, uint32_t option) {
    srand(seed); paint(1);
    s_mode_now = mode; setup(mode, 100, c1, c1, c1 == 32767 ? 32767 : -50);
#ifdef PRO_SECOND_LOOK
    g_pro_af_option[AFOPT_LOOK] = (uint8_t)option;
#endif
    (void)option;
    for (int i = 0; i < 3000; ++i) {
        if (!(rand() % 25)) {
            const int x = rand() % 900, y = rand() % 900, w = 100 + rand() % 400, h = 100 + rand() % 400;
            s_whole.score = rand() % 500 - 200; s_close = s_whole;
            s_whole.box.x = (int16_t)x; s_whole.box.y = (int16_t)y; s_whole.box.w = (int16_t)w; s_whole.box.h = (int16_t)h;
            s_close.box = s_whole.box;
        }
        if (!(rand() % 50)) g_pro_af_option[AFOPT_SUBJ_HOLD] = (uint8_t)(rand() & 1);
        if (!(rand() % 200)) s_steps = 40u + (uint32_t)rand() % 400u;
        if (!(rand() % 60)) paint(1);
        const uint32_t ms = rand() % 100 ? 33u*(1u + (uint32_t)rand() % 3u) : 700u;
        const uint32_t n = pass(ms);
        printf("%d %u %u", i, n, gfx_subj_badge());
        for (uint32_t k = 0; n != AF_TARGET_STOCK && k < n; ++k) printf(" %d,%d,%d,%d", s_out[k].x, s_out[k].y, s_out[k].w, s_out[k].h);
        const uint32_t *w = (const uint32_t *)(const void *)&g_pro_subj_report;
        for (unsigned k = 0; k < sizeof g_pro_subj_report/4; ++k) printf(" %x", w[k]);
        printf(" %u %u %llu\n", g_pro_subj_hold[0], g_pro_subj_hold[1], (unsigned long long)s_us);
    }
}

#ifdef PRO_SECOND_LOOK
#define L (&g_pro_subj_look)
static SnnBox at(int x, int y, int w, int h) { SnnBox b = {(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, 0, 0, 0}; return b; }
static void again(uint32_t mode) {
    memset(L, 0, sizeof *L); memset(&g_pro_subj_report, 0, sizeof g_pro_subj_report);
    memset(&s_look, 0, sizeof s_look); forget();
    s_mode_now = mode; setup(mode, 100, 120, 180, -50); s_steps = 100; s_step_us = 500; s_looks = s_crops = 0;
    g_pro_af_option[AFOPT_LOOK] = 1; g_pro_af_option[AFOPT_SUBJ_HOLD] = 0;
    s_whole.score = -300; s_whole.box = at(700, 700, 150, 150); s_close = s_whole;
    paint(1); s_us += 5000000; pass(33);
}
static uint32_t run(uint32_t passes) { uint32_t n = 0; while (passes--) n = pass(33); return n; }
static double low(double a, double b) { return a < b ? a : b; }
static double high(double a, double b) { return a > b ? a : b; }

static void picture_rules(void) {
    uint32_t sum[SNN_W];
    static uint8_t got[SNN_W*SNN_H], flat[2*640*480];
    Crop c;
    /* Each output pixel is the mean of the 1.75 x 2.33 preview pixels it covers, at every place. */
    paint(0);
    for (int i = 0; i < 40; ++i) {
        look_crop(rand() % 1537, rand() % 1537, 640, 480, &c);
        assert(c.w == 448 && c.h == 336 && !(c.x & 1) && c.x + c.w <= 640 && c.y + c.h <= 480);
        look_shrink(s_picture, 640, &c, sum, got);
        for (int k = 0; k < 100; ++k) {
            const int ox = rand() % SNN_W, oy = rand() % SNN_H;
            double t = 0;
            for (int y = oy*7/3; y < oy*7/3 + 4 && y < (int)c.h; ++y) for (int x = ox*7/4; x < ox*7/4 + 3 && x < (int)c.w; ++x) {
                const double across = low(x + 1, (ox + 1)*1.75) - high(x, ox*1.75), down = low(y + 1, (oy + 1)*7/3.) - high(y, oy*7/3.);
                const uint32_t p = c.x + (uint32_t)x;
                if (across > 0 && down > 0) t += across*down*s_picture[(c.y + (uint32_t)y)*1280u + p + (p & ~1u)];
            }
            const double off = got[oy*SNN_W + ox] - t/(1.75*7/3);
            assert(off < .5001 && off > -.5001);
        }
    }
    /* Other preview sizes stay inside, and a flat area stays flat. */
    memset(flat, 137, sizeof flat);
    for (uint32_t w = 256; w <= 640; w += 32) {
        look_crop(1536, 1536, w, w*3/4, &c); assert(c.x + c.w <= w && c.y + c.h <= w*3/4);
        look_shrink(flat, w, &c, sum, got);
        for (unsigned i = 0; i < sizeof got; ++i) assert(got[i] == 137);
    }
    /* A box found in the crop goes back to its place in the picture. */
    look_crop(768, 768, 640, 480, &c);
    SnnBox b = at(768 - 100, 768 - 200, 200, 400);
    look_back(&b, &c, 640, 480);
    assert(abs(b.x - 698) <= 1 && abs(b.y - 628) <= 1 && abs(b.w - 140) <= 1 && abs(b.h - 280) <= 1);
    look_crop(1536, 0, 640, 480, &c); b = at(1520, 0, 16, 16); look_back(&b, &c, 640, 480);
    assert(b.x + b.w <= SNN_UNIT && b.w >= 16 && b.h >= 16 && b.y == 0);
}

static void rules(void) {
    uint32_t n = 0;
    /* Nothing that looks like a subject: the first look alone, as today. */
    again(P_ANIMAL); run(60);
    assert(L->first > 3 && L->low == L->first && !s_crops && L->usable == 1);

    /* A weak subject, 40 under the cutoff of one look. The closer look adds enough: 60 + 130 is above 180. Two in a row are still needed. */
    again(P_ANIMAL); s_whole.score = 60; s_close.score = 130; s_close.box = at(700, 700, 200, 200);
    for (int i = 0; i < 90 && !n; ++i) n = pass(33);
    assert(n == 1 && L->hits[LOOK_AT_GUESS] == 2 && L->sum == 190 && L->cutoff == 180 && L->part == 60 && g_pro_subj_report.best.score == 10);
    run(30);                                       /* from now on it looks at the subject */
    assert(L->looks[LOOK_AT_TARGET] && L->cutoff == 120);

    /* The first look sees the followed subject by itself: nothing more to do. */
    s_whole.score = 150;
    for (int i = 0; i < 12; ++i) { s_whole.box = s_track[s_primary].box; pass(33); }
    const uint32_t c0 = s_crops, e0 = L->enough;
    for (int i = 0; i < 30; ++i) { s_whole.box = s_track[s_primary].box; pass(33); }
    assert(s_crops == c0 && L->enough > e0);

    /* Any one of the extra cutoffs missing: no closer look. */
    for (int i = 1; i < 4; ++i) {
        again(P_ANIMAL); ((SnnHeader *)(void *)s_file)->cutoff[i] = 32767; s_whole.score = 60; s_close.score = 130; run(60);
        assert(!s_crops && !L->usable && g_pro_subj_report.runs > 3);
    }

    /* A sum equal to its cutoff is not enough. */
    again(P_VEHICLE); s_whole.score = 60; s_close.score = 120;
    assert(!run(90) && L->looks[LOOK_AT_GUESS] > 2 && !L->hits[LOOK_AT_GUESS]);

    /* The AF box: place, cutoff, and the modes that have one. */
    static const struct { int mode, x, y; uint32_t place; int cx, cy; } b[] = {
        {2, 0, 0, LOOK_AT_BOX, 96, 72}, {6, 4, 0, LOOK_AT_BOX, 186, 72}, {3, 0, 4, LOOK_AT_BOX, 96, 0}, {0, -12, -8, LOOK_AT_BOX, 0, 144},
        {5, 12, 8, LOOK_AT_BOX, 192, 0}, {7, -2, -2, LOOK_AT_BOX, 50, 116}, {1, 4, 0, LOOK_AT_GUESS, 0, 0}, {4, 4, 0, LOOK_AT_GUESS, 0, 0},
        {8, 4, 0, LOOK_AT_GUESS, 0, 0}, {9, 4, 0, LOOK_AT_GUESS, 0, 0}, {2, 13, 0, LOOK_AT_GUESS, 0, 0}, {2, 0, -9, LOOK_AT_GUESS, 0, 0}};
    for (unsigned i = 0; i < sizeof b/sizeof *b; ++i) {
        again(P_ANIMAL); s_whole.score = 60; s_close.score = -100;
        put8(0x01C97F22u, (uint32_t)b[i].mode); put8(0x01C97F46u, (uint32_t)b[i].x); put8(0x01C97F47u, (uint32_t)b[i].y);
        run(40);
        assert(L->looks[b[i].place] && !L->looks[b[i].place == LOOK_AT_BOX ? LOOK_AT_GUESS : LOOK_AT_BOX]);
        assert(L->af[0] == b[i].mode && (int8_t)L->af[1] == b[i].x && (int8_t)L->af[2] == b[i].y);
        assert(L->cutoff == (b[i].place == LOOK_AT_BOX ? 120 : 180));
        if (b[i].place == LOOK_AT_BOX) assert(abs(L->crop[0] - b[i].cx) <= 2 && abs(L->crop[1] - b[i].cy) <= 2);
    }

    /* What OFF finds, ON must not lose, at any pace. 0: a clear subject far from an AF box in the middle. 1: one both looks see.
     * 2: as 0, and the closer look never ends in time. */
    static const uint32_t pace[] = {33, 66, 99, 198, 231, 264};
    int bad = 0;
    for (int what = 0; what < 3; ++what) for (unsigned i = 0; i < sizeof pace/sizeof *pace; ++i) {
        uint32_t with[2] = {0, 0};
        for (uint32_t on = 0; on < 2; ++on) {
            again(P_ANIMAL); g_pro_af_option[AFOPT_LOOK] = (uint8_t)on;
            s_whole.score = 900; s_close.score = what == 1 ? 900 : -300;
            if (what != 1) { s_whole.box = at(50, 700, 200, 200); put8(0x01C97F22u, 2); }
            for (int k = 0; k < 600; ++k) {
                s_steps = what == 2 && s_busy >= LOOK_WAIT ? 100000 : 200;
                const uint32_t m = pass(pace[i]); with[on] += m && m != AF_TARGET_STOCK;
            }
        }
        if (with[0] < 500 || with[1]*100 < with[0]*95) { printf("case %d, a pass every %u ms: OFF %u, ON %u of 600\n", what, pace[i], with[0], with[1]); bad = 1; }
    }
    if (bad) exit(3);
    /* What the first look finds away from the AF box stays, also when the closer look at the box sees less of it, and when
     * the subject reaches into the crop. */
    static const int left[] = {50, 200, 400};
    for (unsigned i = 0; i < 3; ++i) {
        again(P_ANIMAL); s_whole.score = 150; s_close.score = -300; s_whole.box = at(left[i], 700, 200, 200); put8(0x01C97F22u, 2);
        assert(run(90) == 1 && L->looks[LOOK_AT_BOX] && !L->hits[LOOK_AT_BOX]);
    }
    /* Found at the place itself, box or best guess: the first look is enough, so no time is lost. */
    for (uint32_t mode = 1; mode < 3; ++mode) {
        again(P_ANIMAL); s_whole.score = 150; s_close.score = -300; s_whole.box = at(700, 700, 200, 200); put8(0x01C97F22u, mode);
        assert(run(90) == 1 && !s_crops && L->enough == L->first);
    }
    /* The two looks never share a stock pass, and no pass takes more than the slice and one step. */
    again(P_ANIMAL); s_whole.score = 60; s_close.score = 130; s_step_us = 700;
    for (int i = 0; i < 300; ++i) {
        const uint32_t c = s_crops, f = L->first;
        const uint64_t t = s_us;
        pass(33);
        assert(!(s_crops > c && L->first > f) && s_us - t <= 33000 + SLICE_US + s_step_us);
    }
    assert(s_crops > 5 && L->pass_worst_us <= SLICE_US + s_step_us && L->look_worst_ms <= LOOK_MS && !L->dropped && L->gap_ms >= 30);

    /* Too slow: three given up, then today's behaviour, until it is switched off and on. */
    again(P_ANIMAL); s_whole.score = 60; s_close.score = 130;
    for (int i = 0; i < 400; ++i) { s_steps = s_busy >= LOOK_WAIT ? 100000 : 100; pass(33); }
    assert(L->dropped == 3 && L->usable == 2 && s_crops == 3);
    const uint32_t r0 = g_pro_subj_report.runs;
    s_steps = 100; run(60); assert(g_pro_subj_report.runs > r0 + 3 && s_crops == 3);
    g_pro_af_option[AFOPT_LOOK] = 0; run(5); g_pro_af_option[AFOPT_LOOK] = 1; run(60); assert(s_crops > 3 && L->usable == 1);

    /* Switched off half way, no picture half way, a movie: the closer look ends or never starts. */
    again(P_ANIMAL); s_whole.score = 60; s_steps = 200;
    while (s_busy != LOOK_RUN) pass(33);
    g_pro_af_option[AFOPT_LOOK] = 0; pass(33); assert(!s_busy); run(60); assert(s_crops == 1);
    g_pro_af_option[AFOPT_LOOK] = 1; while (s_busy != LOOK_RUN) pass(33);
    put32(0x03ADE068u, 0); pass(33); assert(!s_busy);
    again(P_ANIMAL); s_whole.score = 60; put16(PRO_SS_FW_LAST_SCR_NO_ADDR, PRO_SS_SCR_MOVIE_REC); run(90);
    assert(!s_crops && !L->first && g_pro_subj_report.runs > 3);
    put16(PRO_SS_FW_LAST_SCR_NO_ADDR, 0);
    again(P_ANIMAL); s_whole.score = 60; s_steps = 200;       /* a movie begins half way */
    while (s_busy != LOOK_RUN) pass(33);
    put16(PRO_SS_FW_LAST_SCR_NO_ADDR, PRO_SS_SCR_MOVIE_REC); pass(33); assert(!s_busy);
    put16(PRO_SS_FW_LAST_SCR_NO_ADDR, 0);
    puts("rules hold");
}
#endif

int main(int n, char **v) {
    if (n > 4 && !strcmp(v[1], "trace")) { trace((uint32_t)atoi(v[2]), (uint32_t)atoi(v[3]), atoi(v[4]), n > 5 ? (uint32_t)atoi(v[5]) : 0u); return 0; }
#ifdef PRO_SECOND_LOOK
    picture_rules(); rules(); return 0;
#else
    return 2;
#endif
}

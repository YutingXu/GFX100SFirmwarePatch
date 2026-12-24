/* SPDX-License-Identifier: GPL-2.0-only
 * The two-shot merge and focus stacking on synthetic series, through the real merge
 * core. Scenes, noise and files are made here. Nothing is known about a camera.
 *   test_stk_modes [refuse|pair16|pair14|shake|clip|focus|breath|full ...] */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "pro_stk_modes.h"

enum { W = STK_FILE_W, PIC = STK_ACTIVE_W, BASE = 0x20000, FIRST = 0x1000 };
#define PI 3.14159265358979323846
typedef struct { uint32_t bits, iso, shutter[2], aperture[2], black; } Shot;

static uint32_t rows = 1605, top;          /* picture rows in the plane, odd like the camera's 8749 */
static float gauss[65536], wave[4096];
static uint16_t *data[STK_MAX];            /* rows of picture per frame, starting at row `top` of the file */
static Shot shot[STK_MAX];
static uint8_t head[STK_MAX][STK_EXIF_BYTES], cfa[STK_MAX][STK_CFA_BYTES];
static uint64_t bytes_read;

static uint64_t rng = 88172645463325252ull;
static inline uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static double clock_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec; }
static uint32_t color(uint32_t x, uint32_t y) { return (y + top) % 2 * 2 + x % 2; }
/* A different black level per color shows a wrong start row at once. */
static uint32_t black(uint32_t f, uint32_t c) {
    static const uint32_t more[4] = { 0, 160, 80, 240 };
    return shot[f].black ? shot[f].black + more[c] / (shot[f].bits == 16 ? 1 : 4) : 0;
}

static void be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
typedef struct { uint8_t *t; uint32_t dir, n, heap; } Ifd;
static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
static void tag(Ifd *d, uint32_t id, uint32_t type, uint32_t count, const void *v, uint32_t bytes) {
    uint8_t *e = d->t + d->dir + 2 + 12 * d->n++;
    w16(d->t + d->dir, d->n); w16(e, id); w16(e + 2, type); w32(e + 4, count);
    if (bytes <= 4) memcpy(e + 8, v, bytes);
    else { w32(e + 8, d->heap); memcpy(d->t + d->heap, v, bytes); d->heap += (bytes + 3u) & ~3u; }
}
static void make_file(uint32_t i) {
    const Shot *s = &shot[i];
    uint8_t *h = head[i], *t = h + 0x100 + 12;
    memset(h, 0, STK_EXIF_BYTES); memset(cfa[i], 0, STK_CFA_BYTES);
    memcpy(h, "FUJIFILMCCD-RAW ", 16);
    be(h + 0x54, 0x100); be(h + 0x64, BASE); be(h + 0x68, FIRST + STK_FILE_H * STK_PITCH);
    w16(t, 0x4949); w16(t + 2, 42); w32(t + 4, 8);
    uint32_t sub = 200, iso = s->iso, focal[2] = { 63, 1 };
    Ifd a = { t, 8, 0, 1000 }, b = { t, 200, 0, 2000 };
    tag(&a, 0x0110, 2, 5, "TEST", 5); tag(&a, 0x8769, 4, 1, &sub, 4);
    tag(&b, 0x829a, 5, 1, s->shutter, 8); tag(&b, 0x829d, 5, 1, s->aperture, 8); tag(&b, 0x8827, 3, 1, &iso, 2);
    tag(&b, 0x9003, 2, 20, "2026:12:22 12:00:00", 20); tag(&b, 0x920a, 5, 1, focal, 8); tag(&b, 0xa434, 2, 5, "LENS", 5);
    t = cfa[i]; w16(t, 0x4949); w16(t + 2, 42); w32(t + 4, 8);
    uint32_t in = 100, v[4] = { STK_FILE_W, STK_FILE_H, s->bits, FIRST }, n = STK_FILE_H * STK_PITCH;
    uint32_t k[4] = { black(i, 0), black(i, 1), black(i, 2), black(i, 3) };
    Ifd c = { t, 8, 0, 60 }, d = { t, 100, 0, 1000 };
    tag(&c, 0xf000, 4, 1, &in, 4);
    for (uint32_t j = 0; j < 3; ++j) tag(&d, 0xf001 + j, 4, 1, &v[j], 4);
    tag(&d, 0xf007, 4, 1, &v[3], 4); tag(&d, 0xf008, 4, 1, &n, 4); tag(&d, 0xf00a, 4, 4, k, 16);
}
static uint32_t on_read(void *u, uint32_t f, uint32_t at, uint32_t bytes, void *to) {
    (void)u;
    bytes_read += bytes;
    if (at < STK_EXIF_BYTES) memcpy(to, head[f] + at, bytes);
    else if (at == BASE) memcpy(to, cfa[f], bytes);
    else {
        at -= BASE + FIRST + top * STK_PITCH;
        assert(at % STK_PITCH == 0 && (uint64_t)at + bytes <= (uint64_t)rows * STK_PITCH);
        memcpy(to, (uint8_t *)data[f] + at, bytes);
    }
    return 1;
}
static uint32_t on_stop(void *u) { (void)u; return 0; }
static void on_clean(void *u, void *at, uint32_t n) { (void)u; (void)at; (void)n; }

static uint16_t *plane;
static uint8_t *work;
static StkReport report;
static uint32_t run(const StkMode *m, uint32_t count, uint32_t *touched, double *seconds) {
    const StkHost host = { 0, on_read, on_stop, on_clean };
    for (uint32_t i = 0; i < count; ++i) make_file(i);
    memcpy(plane, data[0], (size_t)rows * STK_PITCH);
    memset(work + STK_WORK_BYTES, 0xa5, 4096);          /* no byte beyond the work area may change */
    bytes_read = 0;
    double t = clock_s();
    uint32_t r = pro_stk_merge(m, count, 1, plane, rows, top, work, STK_WORK_BYTES, &host, touched);
    *seconds = clock_s() - t;
    for (uint32_t i = 0; i < 4096; ++i) assert(work[STK_WORK_BYTES + i] == 0xa5);
    memcpy(&report, work, sizeof report);
    return r;
}
static void need(uint32_t frames, uint32_t r) {
    rows = r;
    for (uint32_t i = 0; i < STK_MAX; ++i) { free(data[i]); data[i] = 0; }
    for (uint32_t i = 0; i < frames; ++i) assert((data[i] = malloc((size_t)rows * STK_PITCH)));
    free(plane);
    assert((plane = malloc((size_t)rows * STK_PITCH)));
    if (!work) assert((work = aligned_alloc(4096, (STK_WORK_BYTES + 8191u) & ~4095u)));
}

/* ---- two-shot merge ---- */

/* Light in 16-bit steps of the dark frame above black. The sky clips in the bright frame,
 * the ground is textured, its left part is deep shadow. Disks of rising contrast stand
 * `disks` columns further right, none when negative. */
static float scene(uint32_t x, uint32_t y, int disks) {
    static const float contrast[6] = { 1.1f, 1.25f, 1.5f, 2.f, 0.5f, 0.05f };
    float v, ground = (float)rows * 0.45f;
    if ((float)y < ground) v = 30000.f - 28000.f * (float)y / ground;
    else {
        v = 60.f + 7000.f * (float)x / PIC;
        v *= 1.f + 0.35f * wave[(x * 37 + y * 11) & 4095] + 0.25f * wave[(x * 211 + y * 173) & 4095];
    }
    const uint32_t c = color(x, y);
    v *= c == 0 ? 0.6f : c == 3 ? 0.7f : 1.f;           /* color of the light */
    if (disks >= 0) for (uint32_t k = 0; k < 6; ++k) {
        float dx = (float)x - (1500.f + 1700.f * (float)k + (float)disks), dy = (float)y - (float)rows * 0.7f;
        if (dx * dx + dy * dy < 90.f * 90.f) v *= contrast[k];
    }
    return v;
}
/* Something large that is only in the second shot: left column, width, brightness. It must not pass for flicker. */
static uint32_t big_x, big_w;
static float big = 1;
static uint32_t shake;                 /* columns by which the next shot is off, even */
static double full = 1;                /* where the sensor clips, as a part of the scale */
/* Lamps: light of shot f at a place, 1 without flicker. Two kinds of lamps from left to right, and blue flickers more. */
static double flick, flick_rows = 967;
static float lamp(uint32_t f, uint32_t x, uint32_t y) {
    if (flick == 0 || !f) return 1;
    const double side = 1 - .6 * x / PIC, blue = color(x, y) == 3 ? 1.5 : 1;
    return (float)(1 + flick * side * blue * sin(2 * PI * y / flick_rows + 1));
}
static void shoot(uint32_t f, double gain, int disks) {
    const float white = (float)((1u << shot[f].bits) - 1u) * (float)full, unit = shot[f].bits == 16 ? 1.f : 0.25f;
    for (uint32_t y = 0; y < rows; ++y) for (uint32_t x = 0; x < W; ++x) {
        float s = x < PIC ? scene(x + shake, y, disks) * (float)gain * lamp(f, x, y) : 0.f;
        if (f && x - big_x < big_w && y > rows * 6 / 10 && y < rows * 9 / 10) s *= big;
        s += sqrtf(1.25f * (float)shot[f].iso / 100.f * s + 25.f) * gauss[rnd() >> 48];
        s = s * unit + (float)black(f, color(x, y));
        data[f][y * W + x] = (uint16_t)(s < 0 ? 0 : s > white ? white : s + 0.5f);
    }
}
static double truth(uint32_t x, uint32_t y, int disks) {
    return scene(x, y, disks) * (shot[0].bits == 16 ? 1. : 0.25) + black(0, color(x, y));
}

typedef struct { double n, before, after, bias; } Area;
static void area_add(Area *a, uint32_t x, uint32_t y) {
    double t = truth(x, y, 0), d = data[0][y * W + x] - t, o = plane[y * W + x] - t;
    a->n++; a->before += d * d; a->after += o * o; a->bias += o;
}
static double gain_db(const Area *a) { return 10 * log10(a->before / a->after); }

static void pair(uint32_t bits, uint32_t height, uint32_t start) {
    const uint32_t ob = bits == 16 ? 4096 : 1024;
    const double real = 4.08, unit = bits == 16 ? 1 : 0.25;     /* 2 % off the 2 EV in the tags */
    need(3, height);
    top = start;
    shot[0] = (Shot){ bits, 100, { 1, 500 }, { 56, 10 }, ob };
    shot[1] = (Shot){ bits, 100, { 1, 250 }, { 56, 10 }, ob };
    shot[2] = (Shot){ bits, 100, { 1, 125 }, { 56, 10 }, ob };
    shoot(0, 1, 0); shoot(1, 2, 150); shoot(2, real, 300);
    uint32_t touched; double s;
    uint32_t r = run(&pro_stk_pair, 3, &touched, &s);
    printf("pair %u bit, %u rows from %u: result %u code %d, frame %u, ratio %.4f (true %.2f, tags %.2f), %.2f %% of cells kept from the dark frame, noise x%.2f x%.2f, %.2f s, %.0f MB read\n",
           bits, rows, top, r, report.code, report.used, report.gain_q12 / 4096., real, report.nominal_q12 / 4096., 100. * report.moved / report.cells,
           report.noise_q8[0] / 256., report.noise_q8[1] / 256., s, (double)bytes_read / 1e6);
    assert(r == STK_OK && touched);
    assert(report.used == 2);                            /* the largest difference */
    assert(fabs(report.gain_q12 / 4096. / real - 1) < 0.004);

    Area shadow = { 0 }, mid = { 0 }, edge = { 0 }, sky = { 0 }, border = { 0 }, clip[4] = { { 0 } }, last = { 0 };
    const uint32_t ground = (uint32_t)((double)rows * 0.45), calm = (uint32_t)((double)rows * 0.7) - 140;
    for (uint32_t y = 0; y < rows; ++y) for (uint32_t x = 0; x < PIC; ++x) {
        if (y > ground + 20 && y < calm) {
            area_add(x < 800 ? &shadow : &mid, x, y);
            if (y % 160 < 2 || y % 160 > 157) area_add(&border, x, y);
        } else if (y + 40 < ground) {
            /* The brightest color of the square decides whether it clips. */
            const float v = (30000.f - 28000.f * (float)y / ((float)rows * 0.45f)) * 4.08f / 61439.f;
            area_add(v > 0.96f ? &sky : v > 0.70f ? &edge : &mid, x, y);
            if (v > 0.70f && v < 1.05f) area_add(&clip[color(x, y)], x, y);
        }
        if (y + 1 == rows) area_add(&last, x, y);
    }
    printf("  less noise: deep shadow %.2f dB, middle %.2f dB, strip borders %.2f dB, last row %.2f dB, fade to clipping %.2f dB, clipped %.2f dB\n",
           gain_db(&shadow), gain_db(&mid), gain_db(&border), gain_db(&last), gain_db(&edge), gain_db(&sky));
    for (uint32_t c = 0; c < 4; ++c)
        printf("  color %u around the fade: mean error %+.2f 16-bit steps\n", c, clip[c].bias / clip[c].n / unit);
    double worst = 0;
    for (uint32_t k = 0; k < 6; ++k) for (uint32_t f = 0; f < 2; ++f) {
        /* f = 0: only the dark frame has the disk here. f = 1: only the bright one. */
        double sum = 0, n = 0, step = 0, noise = 0;
        const uint32_t cx = 1500 + 1700 * k + 300 * f, cy = (uint32_t)((double)rows * 0.7);
        for (uint32_t y = cy - 45; y < cy + 45; ++y) for (uint32_t x = cx - 45; x < cx + 45; ++x) {
            double t = truth(x, y, 0), d = data[0][y * W + x] - t;
            sum += plane[y * W + x] - t; step += truth(x, y, 300) - t; ++n; noise += d * d;
        }
        const double part = fabs(sum / n) / sqrt(noise / n);
        printf("  disk %u %s: ghost %+5.1f %% of the change, %.2f of the noise of one sample\n", k, f ? "bright" : "dark  ", 100 * sum / step, part);
        if (part > worst) worst = part;
    }
    assert(gain_db(&shadow) > 6 && gain_db(&mid) > 6 && gain_db(&border) > 6 && gain_db(&last) > 6 && gain_db(&edge) > 0.5 && fabs(gain_db(&sky)) < 0.05);
    for (uint32_t c = 0; c < 4; ++c) assert(fabs(clip[c].bias / clip[c].n / unit) < 12);
    assert(worst < 0.8);
    for (uint32_t y = 0; y < rows; ++y) for (uint32_t x = PIC; x < W; ++x) assert(plane[y * W + x] == data[0][y * W + x]);
}

/* Flicker: the result must have the light of the dark shot in every band and color, or there is no merge. */
static void flicker(double part, double period, uint32_t bits, int want) {
    need(2, 3205);
    top = 1;
    shot[0] = (Shot){ bits, 100, { 1, 500 }, { 56, 10 }, bits == 16 ? 4096 : 1024 };
    shot[1] = shot[0]; shot[1].shutter[1] = 125;
    flick = part; flick_rows = period; shoot(0, 1, -1); shoot(1, 4, -1); flick = 0;
    uint32_t touched; double s, worst[2] = { 0, 0 }, before = 0, after = 0;     /* the sky with its clipped part, the ground */
    const uint32_t r = run(&pro_stk_pair, 2, &touched, &s), ground = (uint32_t)(rows * .45);
    printf("flicker %.0f %% every %.0f rows, %u bit: result %u code %d", 100 * part, period, bits, r, report.code);
    if (r) {
        printf("\n");
        assert(want <= 0 && r == STK_REFUSED && report.code == PRO_STK_RATIO && !memcmp(plane, data[0], (size_t)rows * STK_PITCH));
        return;
    }
    assert(want >= 0);
    for (uint32_t y0 = 0; y0 + 32 <= rows; y0 += 32) for (uint32_t x0 = 0; x0 < PIC; x0 += PIC / 6) for (uint32_t k = 0; k < 4; ++k) {
        double off = 0, all = 0;
        for (uint32_t y = y0; y < y0 + 32; ++y) for (uint32_t x = x0; x < x0 + PIC / 6; ++x) {
            if (color(x, y) != k) continue;
            const double light = scene(x, y, -1) * (bits == 16 ? 1 : .25), t = light + black(0, k), d = data[0][y * W + x] - t, o = plane[y * W + x] - t;
            off += o; all += light;
            if (y > ground) { before += d * d; after += o * o; }
        }
        if (fabs(off / all) > worst[y0 > ground]) worst[y0 > ground] = fabs(off / all);
    }
    printf(", light off by at most %.2f %% in the ground, %.2f %% in the sky, %.2f dB less noise, %.2f %% of cells kept from the dark shot\n", 100 * worst[1], 100 * worst[0], 10 * log10(before / after), 100. * report.moved / report.cells);
    assert(worst[1] < .02 && worst[0] < .03 && before > 2.5 * after);
}

/* The tripod moved by two columns between the shots. Nothing may get worse than the dark frame. */
/* The result must show what photo 0 shows, also where something large was in the way in the other one. */
static void large(uint32_t width, uint32_t at, double times) {
    need(2, 3205);
    top = 1;
    shot[0] = (Shot){ 14, 800, { 1, 500 }, { 56, 10 }, 1024 };
    shot[1] = shot[0]; shot[1].shutter[1] = 125;
    big_x = at; big_w = width; big = (float)times; shoot(0, 1, -1); shoot(1, 4, -1); big_w = 0;
    uint32_t touched; double s, worst = 0, sum = 0, n = 0;
    const uint32_t r = run(&pro_stk_pair, 2, &touched, &s);
    printf("%u columns from %u, %.2f times as bright: result %u code %d", width, at, times, r, report.code);
    if (r) { printf("\n"); assert(r == STK_REFUSED && !memcmp(plane, data[0], (size_t)rows * STK_PITCH)); return; }
    for (uint32_t y0 = rows * 6 / 10 - 64; y0 < rows * 9 / 10 + 64; y0 += 32) for (uint32_t x0 = at - 128; x0 < at + width + 128; x0 += 32) {
        double off = 0, light = 0;
        for (uint32_t y = y0; y < y0 + 32; ++y) for (uint32_t x = x0; x < x0 + 32; ++x) { const double t = scene(x, y, -1) * .25; light += t; off += plane[y * W + x] - t - black(0, color(x, y)); }
        const double e = fabs(off) / light; sum += e; ++n;
        if (e > worst) worst = e;
    }
    printf(", light off by %.2f %% on average, %.2f %% at most in 32 x 32 samples\n", 100 * sum / n, 100 * worst);
    assert(sum / n < .02 && worst < .1);
}
static void shaken(void) {
    need(2, 805);
    top = 0;
    shot[0] = (Shot){ 16, 100, { 1, 500 }, { 56, 10 }, 4096 };
    shot[1] = shot[0]; shot[1].shutter[1] = 125;
    shoot(0, 1, -1); shake = 2; shoot(1, 4, -1); shake = 0;
    uint32_t touched; double s, worst = 1e9;
    const uint32_t r = run(&pro_stk_pair, 2, &touched, &s);
    printf("shots two columns apart: result %u code %d, %.0f %% of cells kept from the dark frame\n", r, report.code, 100. * report.moved / report.cells);
    if (r != STK_OK) return;                 /* giving up is fine too */
    for (uint32_t x0 = 0; x0 < PIC; x0 += PIC / 8) {
        double before = 0, after = 0;
        for (uint32_t y = rows / 2; y < rows; ++y) for (uint32_t x = x0; x < x0 + PIC / 8; ++x) {
            const double t = scene(x, y, -1) + black(0, color(x, y)), d = data[0][y * W + x] - t, o = plane[y * W + x] - t;
            before += d * d; after += o * o;
        }
        const double db = 10 * log10(before / after);
        printf("  ground part %u: %+.2f dB\n", x0 / (PIC / 8) + 1, db);
        if (db < worst) worst = db;
    }
    assert(worst > -0.2);
}

/* The sensor clips at 90 % of the scale. Hot pixels stand above that. With one sample in 500 hot the level is not found, which costs 0.08 dB. */
static void clipped(uint32_t bits, uint32_t hot) {
    need(2, 805);
    top = 0;
    shot[0] = (Shot){ bits, 100, { 1, 500 }, { 56, 10 }, bits == 16 ? 4096 : 1024 };
    shot[1] = shot[0]; shot[1].shutter[1] = 125;
    full = 0.9; shoot(0, 1, -1); shoot(1, 4, -1); full = 1;
    const uint32_t white = (1u << bits) - 1u;
    for (uint32_t i = 0; i < hot; ++i)
        data[1][(rnd() >> 20) % rows * W + (rnd() >> 20) % PIC] = (uint16_t)(white - (rnd() >> 20) % (white / 11));
    uint32_t touched; double s, before = 0, after = 0, bias = 0, n = 0;
    assert(run(&pro_stk_pair, 2, &touched, &s) == STK_OK);
    for (uint32_t y = 0; y < rows * 2 / 5; ++y) for (uint32_t x = 0; x < PIC; ++x) {
        const double t = scene(x, y, -1) * (bits == 16 ? 1 : 0.25) + black(0, color(x, y));
        const double green = (30000. - 28000. * y / (rows * 0.45)) * 4 / (65535 * 0.9 - 4096);
        if (green < 0.95) continue;                      /* a color of this square clips, or nearly */
        const double d = data[0][y * W + x] - t, o = plane[y * W + x] - t;
        before += d * d; after += o * o; bias += o; ++n;
    }
    const double db = 10 * log10(before / after), off = bias / n * (bits == 16 ? 1 : 4);
    printf("clips at 90 %%, %u bit, %u hot pixels: clipped area %+.3f dB, mean error %+.2f 16-bit steps\n", bits, hot, db, off);
    assert(n > 100000 && fabs(db) < 0.05 && fabs(off) < 2);
}

/* ---- focus ---- */

typedef struct { double fx, fy, a, ph; } Tone;
static Tone tone[8];
static double blur_step, breath;               /* pixels of blur per frame, growth per frame */
static uint32_t focus_n;
static double depth(uint32_t x, uint32_t y) {  /* a slope with a step in the middle, in frames */
    double d = (double)x / PIC * (focus_n - 1);
    return y > rows / 2 ? focus_n - 1 - d : d;
}
static int flat(uint32_t x, uint32_t y) { return x > 5000 && x < 5600 && y > rows / 5 && y < rows / 5 + 300; }
static double texture(uint32_t x, uint32_t y, int f) {     /* frame -1 is sharp everywhere */
    if (flat(x, y)) return 3000;
    const double blur = f < 0 ? 0 : fabs(depth(x, y) - f) * blur_step, grow = 1 + (f < 0 ? 0 : breath * f);
    const double px = PIC / 2 + ((double)x - PIC / 2) / grow, py = rows / 2 + ((double)y - rows / 2) / grow;
    double v = 3000;
    for (uint32_t i = 0; i < 8; ++i) {
        const double w = 2 * PI * blur;
        const double fade = exp(-0.5 * w * w * (tone[i].fx * tone[i].fx + tone[i].fy * tone[i].fy));
        if (fade < 1e-4) continue;
        const double p = px * tone[i].fx + py * tone[i].fy + tone[i].ph;
        v += tone[i].a * fade * wave[(int64_t)floor(p * 4096) & 4095];
    }
    return v;
}
static void focus(uint32_t frames, uint32_t height, double grow) {
    static const double f[8][3] = { { .11, .02, 500 }, { .03, .15, 500 }, { .21, -.13, 400 }, { -.09, .27, 300 }, { .31, .08, 250 },
                                    { .006, 0, 350 }, { .0023, 0, 300 }, { .0137, 0, 150 } };
    focus_n = frames; blur_step = 1.2; breath = grow; top = 5;
    need(frames, height);
    for (uint32_t i = 0; i < 8; ++i) tone[i] = (Tone){ f[i][0], f[i][1], f[i][2], i * 0.37 };
    for (uint32_t k = 0; k < frames; ++k) {
        shot[k] = (Shot){ 16, 100, { 1, 125 }, { 56, 10 }, 4096 };
        for (uint32_t y = 0; y < rows; ++y) for (uint32_t x = 0; x < W; ++x) {
            float v = x < PIC ? (float)texture(x, y, (int)k) : 0.f;
            v += sqrtf(1.25f * (v > 0 ? v : 0) + 25.f) * gauss[rnd() >> 48] + 4096.f;
            data[k][y * W + x] = (uint16_t)(v < 0 ? 0 : v > 65535 ? 65535 : v + 0.5f);
        }
    }
    uint32_t touched; double s;
    assert(run(&pro_stk_focus, frames, &touched, &s) == STK_OK);
    double one[STK_MAX] = { 0 }, all = 0, ideal = 0, smooth = 0, n = 0, m = 0;
    for (uint32_t y = 0; y < rows; y += 3) for (uint32_t x = 0; x < PIC; x += 5) {
        double t = texture(x, y, -1) + 4096, e = plane[y * W + x] - t;
        if (flat(x, y)) { smooth += e * e; ++m; continue; }
        all += e * e; ++n;
        double d = data[(uint32_t)(depth(x, y) + 0.5)][y * W + x] - t;
        ideal += d * d;
        for (uint32_t k = 0; k < frames; ++k) { d = data[k][y * W + x] - t; one[k] += d * d; }
    }
    uint32_t b = 0;
    for (uint32_t k = 1; k < frames; ++k) if (one[k] < one[b]) b = k;
    const double told = report.breath_q4 / 16., real = (PIC / 2 - 256 - 768) * grow * (frames - 1);
    printf("focus %u frames, %u rows: error %.1f (perfect choice %.1f, best single frame %.1f), smooth area %.1f, %u of %u cells clear, %u frames used, %.2f s, %.0f MB read\n",
           frames, rows, sqrt(all / n), sqrt(ideal / n), sqrt(one[b] / n), sqrt(smooth / m), report.clear, report.cells, report.used, s, (double)bytes_read / 1e6);
    printf("  breathing: told %.1f pixels at the edge (true %.1f), drift %.1f, %u of %u steps measured\n", told, real, report.drift_q4 / 16., report.steps, frames - 1);
    assert(report.used == frames && smooth / m < 90 * 90);
    if (grow == 0) assert(all < 1.35 * ideal && all < 0.1 * one[b]);
    if (report.steps == frames - 1) assert(fabs(told - real) < 1 + 0.15 * fabs(real));
    for (uint32_t y = 0; y < rows; ++y) for (uint32_t x = PIC; x < W; ++x) assert(plane[y * W + x] == data[0][y * W + x]);
}

/* ---- refusals ---- */

static void refused(const StkMode *m, uint32_t count, int32_t code, const char *what) {
    uint32_t touched; double s;
    uint32_t r = run(m, count, &touched, &s);
    if (r != STK_REFUSED || report.code != code) printf("%s: result %u code %d\n", what, r, report.code);
    assert(r == STK_REFUSED && report.code == code);
    assert(!memcmp(plane, data[0], (size_t)rows * STK_PITCH));
    printf("refused, photo unchanged: %s\n", what);
}
static void refuse(void) {
    need(2, 485);
    top = 0;
    shot[0] = (Shot){ 16, 100, { 1, 500 }, { 56, 10 }, 4096 };
    shot[1] = shot[0]; shot[1].shutter[1] = 125;
    shoot(0, 1, -1); shoot(1, 4, -1);
    const Shot a = shot[0], b = shot[1];
    shot[0] = b; shot[1] = a; refused(&pro_stk_pair, 2, PRO_STK_NOT_DARKEST, "the brighter photo was opened");
    shot[0] = a; refused(&pro_stk_pair, 2, PRO_STK_NO_PAIR, "two equal exposures");
    shot[1].shutter[1] = 10; refused(&pro_stk_pair, 2, PRO_STK_NO_PAIR, "more than 4 EV apart");
    shot[1] = b; shot[1].shutter[0] = 0; refused(&pro_stk_pair, 2, PRO_STK_NO_TAGS, "no exposure time in the file");
    shot[1] = b; shot[0].black = shot[1].black = 0; refused(&pro_stk_pair, 2, PRO_STK_BAD_INPUT, "no black level in the file");
    shot[0] = a; shot[1] = b; shot[1].shutter[1] = 60; refused(&pro_stk_pair, 2, PRO_STK_RATIO, "tags and picture disagree by 1 EV");
    shot[1] = b;
    for (uint32_t y = 0; y < rows; ++y) for (uint32_t x = 0; x < PIC; ++x)
        data[1][y * W + x] = (uint16_t)(4096 + (uint32_t)(20000 * (1 + wave[(x * 3 + y * 5) & 4095])));
    refused(&pro_stk_pair, 2, PRO_STK_RATIO, "two different pictures");
    for (uint32_t f = 0; f < 2; ++f) { shot[f] = a; shoot(f, 1, -1); }
    refused(&pro_stk_focus, 2, PRO_STK_NO_FOCUS, "no frame is sharper than the other");
}

static void tables(void) {
    for (uint32_t i = 0; i < 65536; i += 2) {
        double u = ((double)(rnd() >> 12) + 1) / 4503599627370497., v = (double)(rnd() >> 12) / 4503599627370496.;
        gauss[i] = (float)(sqrt(-2 * log(u)) * cos(2 * PI * v)); gauss[i + 1] = (float)(sqrt(-2 * log(u)) * sin(2 * PI * v));
    }
    for (uint32_t i = 0; i < 4096; ++i) wave[i] = (float)sin(2 * PI * i / 4096);
}

int main(int argc, char **argv) {
    tables();
    static char *usual[] = {
        "",
        "refuse",
        "flicker",
        "large",
        "pair16",
        "pair14",
        "shake",
        "clip",
        "focus",
        "breath",
    };
    if (argc < 2) { argv = usual; argc = sizeof usual / sizeof usual[0]; }
    for (int i = 1; i < argc; ++i) {
        const char *t = argv[i];
        if (!strcmp(t, "refuse")) refuse();
        else if (!strcmp(t, "large")) {
            static const double times[] = { 1.05, 1.15, 1.3, 1.45, 2, .85, .7, .4 };
            for (uint32_t i = 0; i < 8; ++i) { large(400, 3008, times[i]); large(3008, 3008, times[i]); }
        }
        else if (!strcmp(t, "flicker")) {
            flicker(.05, 967, 14, 1); flicker(.16, 967, 14, 1); flicker(.16, 967, 16, 1); flicker(.1, 483, 14, 1); flicker(.02, 97, 14, 0);
            flicker(.05, 97, 14, -1); flicker(.16, 97, 14, -1); flicker(.16, 60, 14, -1); flicker(.4, 40, 16, -1); flicker(.3, 240, 16, 0);
        }
        else if (!strcmp(t, "pair16")) pair(16, 1605, 5);
        else if (!strcmp(t, "pair14")) pair(14, 1605, 0);
        else if (!strcmp(t, "shake")) shaken();
        else if (!strcmp(t, "clip")) { clipped(16, 0); clipped(16, 20); clipped(16, 1000); clipped(14, 20); }
        else if (!strcmp(t, "focus")) focus(7, 1605, 0);
        else if (!strcmp(t, "breath")) focus(7, 1605, 0.0004);
        else if (!strcmp(t, "full")) { pair(16, 8749, 5); focus(4, 8749, 0); }
        else { fprintf(stderr, "unknown test %s\n", t); return 2; }
        fflush(stdout);
    }
    puts("PASS stack modes");
    return 0;
}

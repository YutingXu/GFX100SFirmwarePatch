/* SPDX-License-Identifier: GPL-2.0-only
 * Host test of the series merge with made-up RAFs in memory.
 *   cc -std=c11 -O2 -Wall -Wextra -I../src test_stack_merge.c ../src/pro_stack_merge.c -o t && ./t [real.RAF ...] */
#include "pro_stack_merge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WORK
#define WORK 0x10872fc0u      /* the camera's block */
#endif
#ifndef TOP
#define TOP 0
#define ROWS 8754
#endif
enum { CFA = 0x30000, STRIP = CFA + 2048, N = 16 };
#define CHECK(c) do { ++checks; if (!(c)) { printf("line %d: %s\n", __LINE__, #c); ++bad; } } while (0)
static int checks, bad;

/* One header per file. Samples come from a formula, so 64 files need no memory. */
static uint8_t head[STK_MAX][CFA + 4096], first[STK_MAX][CFA + 4096];
static uint32_t seed = 1, white = 65535;
static int32_t moved[STK_MAX][4];         /* black of photo 0 minus black of this one, by raster place */
static uint16_t sample(uint32_t f, uint32_t x, uint32_t y) {
    uint32_t h = (x * 0x9E3779B1u) ^ (y * 0x85EBCA77u) ^ (f * 0xC2B2AE3Du) ^ seed;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
    return (uint16_t)(h % 19u == 0u ? white : h % 23u == 0u ? 0u : h & white);
}
static void be(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void le(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; ++i) p[i] = v >> 8 * i; }
static void tag(uint8_t *p, uint32_t t, uint32_t type, uint32_t n, uint32_t v) { le(p, t, 2); le(p + 2, type, 2); le(p + 4, n, 4); le(p + 8, v, 4); }
static void make(uint32_t f) {
    uint8_t *h = head[f], *e = h + 0x94 + 12, *c = h + CFA;
    memset(h, 0, sizeof head[f]);
    memcpy(h, "FUJIFILMCCD-RAW ", 16);
    be(h + 0x54, 0x94); be(h + 0x58, 0x20000); be(h + 0x64, CFA); be(h + 0x68, 2048u + STK_FILE_H * STK_PITCH);
    memcpy(e, "II*\0\10\0\0\0", 8); le(e + 8, 2, 2);
    tag(e + 10, 0x110, 2, 8, 200); tag(e + 22, 0x8769, 4, 1, 60);
    memcpy(e + 200, "GFX100S", 8);
    le(e + 60, 6, 2);
    tag(e + 62, 0x829a, 5, 1, 220); tag(e + 74, 0x829d, 5, 1, 228); tag(e + 86, 0x8827, 3, 1, 100);
    tag(e + 98, 0x9003, 2, 20, 236); tag(e + 110, 0x920a, 5, 1, 260); tag(e + 122, 0xa434, 2, 16, 270);
    le(e + 220, 1, 4); le(e + 224, 30, 4); le(e + 228, 80, 4); le(e + 232, 10, 4);
    memcpy(e + 236, "2026:12:22 12:00:00", 20); le(e + 260, 80, 4); le(e + 264, 1, 4); memcpy(e + 270, "GF80mmF1.7 R WR", 16);
    memcpy(c, "II*\0\10\0\0\0", 8); le(c + 8, 1, 2); tag(c + 10, 0xf000, 13, 1, 26);
    le(c + 26, 6, 2);
    tag(c + 28, 0xf001, 4, 1, STK_FILE_W); tag(c + 40, 0xf002, 4, 1, STK_FILE_H); tag(c + 52, 0xf003, 4, 1, 16);
    tag(c + 64, 0xf007, 4, 1, 2048); tag(c + 76, 0xf008, 4, 1, STK_FILE_H * STK_PITCH); tag(c + 88, 0xf00a, 4, 4, 120);
    for (int i = 0; i < 4; ++i) le(c + 120 + 4 * i, 4096, 4);
}

typedef struct { uint32_t reads, fail_at, stop_at, cleaned, frames, outside; uint8_t *from, *to; } User;
static uint32_t rd(void *u, uint32_t f, uint32_t at, uint32_t n, void *to) {
    User *s = u;
    uint8_t *p = to;
    if (p < s->from || p + n > s->to) { ++s->outside; return 0; }
    if (f >= s->frames) { ++s->outside; return 0; }
    if (++s->reads == s->fail_at) return 0;
    if (at < STRIP) {
        if (at + n > sizeof head[f]) return 0;
        memcpy(p, head[f] + at, n);
        return 1;
    }
    if ((at - STRIP) % STK_PITCH || n % STK_PITCH || (at - STRIP + n) / STK_PITCH > STK_FILE_H) { ++s->outside; return 0; }
    uint32_t y = (at - STRIP) / STK_PITCH;
    for (uint32_t r = 0; r < n / STK_PITCH; ++r)
        for (uint32_t x = 0; x < STK_FILE_W; ++x) ((uint16_t *)to)[r * STK_FILE_W + x] = sample(f, x, y + r);
    return 1;
}
static uint32_t st(void *u) { User *s = u; return s->stop_at && s->reads >= s->stop_at; }
static void cl(void *u, void *at, uint32_t n) { (void)at; ((User *)u)->cleaned += n; }

static uint16_t *plane;
static uint8_t *work;
static void load(void) { for (uint32_t y = 0; y < ROWS; ++y) for (uint32_t x = 0; x < STK_FILE_W; ++x) plane[y * STK_FILE_W + x] = sample(0, x, y + TOP); }
static uint32_t untouched(void) {
    for (uint32_t y = 0; y < ROWS; ++y) for (uint32_t x = 0; x < STK_FILE_W; ++x)
        if (plane[y * STK_FILE_W + x] != sample(0, x, y + TOP)) return 0;
    return 1;
}
static uint32_t run(const StkMode *m, uint32_t n, User *u, uint32_t *touched) {
    StkHost h = { u, rd, st, cl };
    u->frames = n; u->from = work; u->to = work + WORK;
    uint32_t r = pro_stk_merge(m, n, 0, plane, ROWS, TOP, work, WORK, &h, touched);
    CHECK(!u->outside);
    for (int i = 0; i < 64; ++i) CHECK(work[WORK + i] == 0xA5);
    return r;
}
/* Independent answer: straight from the formula, 64-bit sum, ordinary division. */
static uint32_t right(int bright, uint32_t n) {
    for (uint32_t y = 0; y < ROWS; ++y) for (uint32_t x = 0; x < STK_FILE_W; ++x) {
        const uint32_t place = ((y + TOP) & 1u) * 2u + (x & 1u);
        int64_t sum = 0, shift = 0, top = 0;
        for (uint32_t f = 0; f < n; ++f) {
            int64_t v = sample(f, x, y + TOP), m = v ? v + moved[f][place] : 0;
            sum += v; shift += moved[f][place];
            if (m > white) m = white;
            if (m > top) top = m;
        }
        if (sum) sum += shift;
        if (sum < 0) sum = 0;
        if (sum > (int64_t)white * n) sum = (int64_t)white * n;
        uint32_t want = x >= STK_ACTIVE_W ? sample(0, x, y + TOP) : (uint32_t)(bright ? top : (sum + n / 2) / n);
        if (plane[y * STK_FILE_W + x] != want) { printf("frame count %u at %u,%u: %u, not %u\n", n, x, y, plane[y * STK_FILE_W + x], want); return 0; }
    }
    return 1;
}

int main(int argc, char **argv) {
    uint32_t t;
    plane = malloc((size_t)ROWS * STK_PITCH);
    work = malloc(WORK + 64);
    memset(work + WORK, 0xA5, 64);
    for (uint32_t f = 0; f < STK_MAX; ++f) make(f);
    memcpy(first, head, sizeof head);

    /* the division, every count, at every place where it could turn over */
    for (uint32_t n = 2; n <= 64; ++n) {
        uint32_t scale = 0xffffffffu / n + 1u;
        for (uint32_t v = 0; v <= 65535u; ++v) for (int d = -1; d <= 1; ++d) {
            int64_t a = (int64_t)v * n + d;
            if (a >= 0 && a <= (int64_t)65535 * n + 32) if ((uint64_t)a * scale >> 32 != (uint64_t)a / n) { CHECK(!"division"); n = 65; v = 65535; break; }
        }
    }
    static const uint32_t counts[] = { 2, 3, 8, 16 };
    for (uint32_t i = 0; i < 4; ++i) for (int b = 0; b < 2; ++b) {
        User u = { 0 }; seed = i * 2 + b + 1; load();
        CHECK(run(b ? &pro_stk_bright : &pro_stk_mean, counts[i], &u, &t) == STK_OK && t == 1);
        CHECK(right(b, counts[i])); CHECK(u.cleaned == (uint32_t)ROWS * STK_PITCH);
        printf("%s %u frames ok\n", b ? "bright" : "mean", counts[i]); fflush(stdout);
    }
    /* each photo has a black level of its own, as from the camera. 16 bit, then 14, up and down, at the limit too */
    for (int bits = 16; bits >= 14; bits -= 2) for (int way = -1; way <= 1; way += 2) for (int b = 0; b < 2; ++b) for (uint32_t n = 2; n <= 8; n += 6) {
        const int32_t base = bits == 16 ? 4096 : 1026, far = bits == 16 ? 64 : 16;
        User u = { 0 }; white = (1u << bits) - 1u; seed = 40u + n + (uint32_t)b;
        for (uint32_t f = 0; f < n; ++f) {
            le(head[f] + CFA + 60, (uint32_t)bits, 4);
            for (int i = 0; i < 4; ++i) { moved[f][i] = way * (int32_t)(f ? f == 1 ? far - i : (f * 5 + (uint32_t)i) % 7 : 0); le(head[f] + CFA + 120 + 4 * i, (uint32_t)(base - moved[f][i]), 4); }
        }
        load(); CHECK(run(b ? &pro_stk_bright : &pro_stk_mean, n, &u, &t) == STK_OK && t == 1 && right(b, n));
        printf("%s %u frames, %d bit, black moved %s ok\n", b ? "bright" : "mean", n, bits, way < 0 ? "up" : "down"); fflush(stdout);
        for (uint32_t f = 0; f < n; ++f) make(f);
        memset(moved, 0, sizeof moved);
    }
    white = 65535;
    { static const struct { uint32_t bits, first, v, want; } black[] = { { 16, 4096, 4160, STK_OK }, { 16, 4096, 4032, STK_OK }, { 16, 4096, 4161, STK_MISMATCH }, { 16, 4096, 4031, STK_MISMATCH },
          { 16, 4096, 0, STK_MISMATCH }, { 14, 1026, 1042, STK_OK }, { 14, 1026, 1010, STK_OK }, { 14, 1026, 1043, STK_MISMATCH }, { 14, 1026, 1009, STK_MISMATCH } };
      for (uint32_t i = 0; i < sizeof black / sizeof *black; ++i) {
          User u = { 0 };
          for (int f = 0; f < 2; ++f) { le(head[f] + CFA + 60, black[i].bits, 4); for (int k = 0; k < 4; ++k) le(head[f] + CFA + 120 + 4 * k, black[i].first, 4); }
          le(head[1] + CFA + 120, black[i].v, 4); white = (1u << black[i].bits) - 1u; load();
          CHECK(run(&pro_stk_mean, 2, &u, &t) == black[i].want && t == (black[i].want == STK_OK));
          make(0); make(1);
      }
      white = 65535; }
    /* counts */
    { User u = { 0 }; load(); CHECK(run(&pro_stk_mean, 1, &u, &t) == STK_BAD_COUNT && !t); CHECK(run(&pro_stk_mean, 65, &u, &t) == STK_BAD_COUNT && !t); CHECK(!u.reads); }
    /* a wrong file in the series: refused before any sample changes */
    struct { uint32_t at, v; int n; uint32_t want; const char *what; } wrong[] = {
        { 0, 0, 1, STK_BAD_FILE, "magic" }, { 0x67, 1, 1, STK_IO, "RAW place" },
        { CFA, 0, 2, STK_BAD_FILE, "RAW block" }, { CFA + 36, 9000, 4, STK_BAD_FILE, "width" }, { CFA + 60, 12, 4, STK_BAD_FILE, "bits" },
        { CFA + 60, 14, 4, STK_MISMATCH, "14 bit" }, { CFA + 84, 134517136, 4, STK_COMPRESSED, "compressed" },
        { CFA + 84, 0xffffffff, 4, STK_BAD_FILE, "size" }, { CFA + 120, 1024, 4, STK_MISMATCH, "black" },
        { 0xA0 + 94, 200, 2, STK_MISMATCH, "iso" }, { 0xA0 + 224, 60, 4, STK_MISMATCH, "time" }, { 0xA0 + 228, 56, 4, STK_MISMATCH, "aperture" },
        { 0xA0 + 270, 'X', 1, STK_MISMATCH, "lens" }, { 0xA0 + 260, 45, 4, STK_MISMATCH, "focal" }, { 0xA0 + 205, 'X', 1, STK_MISMATCH, "model" } };
    for (uint32_t i = 0; i < sizeof wrong / sizeof *wrong; ++i) {
        User u = { 0 };
        le(head[2] + wrong[i].at, wrong[i].v, wrong[i].n);
        uint32_t r = run(&pro_stk_mean, 3, &u, &t);
        if (r != wrong[i].want) printf("%s: %u\n", wrong[i].what, r);
        CHECK(r == wrong[i].want && !t);
        make(2);
    }
    { StkMode m = pro_stk_mean; User u = { 0 }; m.flags = STK_MIXED_EXPOSURE; le(head[1] + 0xA0 + 224, 60, 4); load(); CHECK(run(&m, 2, &u, &t) == STK_OK && t); make(1); }
    load(); CHECK(untouched());
    /* the opened photo is another one: found in the first strip, or in the first row of a later one */
    { User u = { 0 }; plane[5000] ^= 1; CHECK(run(&pro_stk_mean, 2, &u, &t) == STK_BAD_PLANE && !t); plane[5000] ^= 1; CHECK(untouched()); }
    const uint32_t fit = (WORK - STK_FIXED_BYTES) / (3 * STK_PITCH) / 32 * 32, tall = fit < STK_ROWS_MAX ? fit : STK_ROWS_MAX;
    { User u = { 0 }; plane[tall * STK_FILE_W + 7] ^= 1; CHECK(run(&pro_stk_mean, 2, &u, &t) == STK_BAD_PLANE && t); load(); }
    /* a card error and a stop at every read of a two-photo merge */
    const uint32_t strips = (ROWS + tall - 1) / tall, reads = 4 + 2 * strips;
    printf("%u strips\n", strips);
    { User u = { 0 }; CHECK(run(&pro_stk_mean, 2, &u, &t) == STK_OK && u.reads == reads); load(); }
    for (uint32_t k = 1; k <= reads; k += k < 12 ? 1 : 13) for (int s = 0; s < 2; ++s) {
        User u = { 0 };
        *(s ? &u.stop_at : &u.fail_at) = k;
        uint32_t r = run(&pro_stk_mean, 2, &u, &t);
        CHECK(r == (s ? STK_STOPPED : STK_IO) && u.reads == k);       /* not one more read */
        CHECK(t == (k > 5 ? 1u : 0u));                               /* 4 headers and the own strip come first */
        if (!t) CHECK(untouched()); else load();
    }
    /* damaged headers never read outside the header (run with -fsanitize=address) */
    srand(7);
    for (int i = 0; i < 200000; ++i) {
        StkInfo info;
        uint8_t *e = malloc(STK_EXIF_BYTES), *c = malloc(STK_CFA_BYTES);
        memcpy(e, head[0], STK_EXIF_BYTES); memcpy(c, head[0] + CFA, STK_CFA_BYTES);
        for (int k = rand() % 6; k >= 0; --k) { e[rand() % 0x200] = (uint8_t)rand(); c[rand() % 140] = (uint8_t)rand(); }
        (void)pro_stk_header(e, STK_EXIF_BYTES, c, STK_CFA_BYTES, &info);
        free(e); free(c);
    }
    CHECK(!memcmp(first, head, sizeof head));
    /* real files, if given: header only, nothing of the picture is printed */
    for (int i = 1; i < argc; ++i) {
        FILE *f = fopen(argv[i], "rb"); static uint8_t e[STK_EXIF_BYTES], c[STK_CFA_BYTES]; StkInfo info = { 0 };
        CHECK(f && fread(e, 1, sizeof e, f) == sizeof e && pro_stk_cfa_at(e));
        if (f) { fseek(f, pro_stk_cfa_at(e), SEEK_SET); CHECK(fread(c, 1, sizeof c, f) == sizeof c); fclose(f); }
        CHECK(pro_stk_header(e, sizeof e, c, sizeof c, &info) == STK_OK && info.packed && info.iso && info.shutter[1] && info.model[0] && info.lens[0]);
        printf("real file %d: %ux%u, %u bit, %u bytes, black %u\n", i, info.width, info.height, info.bits, info.strip_bytes, info.black[0]);
    }
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}

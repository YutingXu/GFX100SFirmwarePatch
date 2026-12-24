/* SPDX-License-Identifier: GPL-2.0-only
 * Host test of pro_real_log.c. The F-Log points are made here from the published formula, not taken from a camera.
 * cc -DPRO_REAL_LOG_SIM -Ipayload/src tests/test_real_log.c payload/src/pro_cinema_log_luts.c -lm -o /tmp/t && /tmp/t */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
static uint32_t open_clip, movie = 1, f_log = 1, menu, service;
#define CLIP open_clip
#define IN_MOVIE movie
#define F_LOG f_log
#define SERVICE service
#include "../payload/src/pro_real_log.c"
static ProSdLogProfile file;
static const ProSdLogProfile *user;
const ProSdLogProfile *gfx_pro_hwlut_user_log(void) { return user; }
uint32_t gfx_pro_native_menus_get_val(uint32_t id) { return id == PRO_MENU_FLOG2_GAMUT ? menu : 0; }

static double flog(double x) { return x >= .00089 ? .344676 * log10(.555556 * x + .009468) + .790453 : 8.735631 * x + .092864; }
static double bezier(const uint16_t *k, const uint8_t *size, double x) {
    double from = 0; int s = 0;
    for (; s < 9 && x > from + (16 << size[s]); s++) from += 16 << size[s];
    double u = (x - from) / (16 << size[s]), v = 1 - u; k += 3 * s;
    return v*v*v*k[0] + 3*u*v*v*k[1] + 3*u*u*v*k[2] + u*u*u*k[3];
}
/* A camera-like F-Log curve: light for each input step, with a gain curve in front that gives the shadows more steps. */
static double light(double x, double top) { double t = x / 8192; return top * t * (.26 + .74 * pow(t, .6)); }
static void camera(uint16_t *k, uint8_t *size, double top) {
    static const uint8_t w[10] = { 3, 3, 4, 5, 6, 6, 6, 7, 6, 6 };
    double at = 0;
    memcpy(size, w, 10);
    for (int s = 0; s < 10; s++) {
        double h = 16 << w[s];                              /* through the curve at 0, 1/3, 2/3 and 1 */
#define Y(x) (flog(light(x, top)) * 16383)
        double a = Y(at), b = Y(at + h), p = Y(at + h / 3), q = Y(at + 2 * h / 3);
        k[3*s] = (uint16_t)lround(a);
        k[3*s+1] = (uint16_t)lround((18 * p - 9 * q - 5 * a + 2 * b) / 6);
        k[3*s+2] = (uint16_t)lround((18 * q - 9 * p + 2 * a - 5 * b) / 6);
        k[3*s+3] = (uint16_t)lround(b);
        at += h;
    }
}
static double par(double x, int base, double a, double b, double c, double d, double cut, double g, double o) {
    return x < cut ? g * x + o : c * log(a * x + b) / log(base == 0 ? 10 : base == 1 ? 2 : M_E) + d;
}
static double truth(uintptr_t p, double x) {             /* the handed-over formulas, written out again */
    switch (p) {
    case PRO_LOG_ACESCCT: return x > .0078125 ? (log2(x) + 9.72) / 17.52 : 10.5402377416545 * x + .0729055341958355;
    case PRO_LOG_OPENLOG_14: return par(x, 0, 5.5, .06, .245, .391, .01, 5.088798, .109983);
    case PRO_LOG_OPENLOG_15: return par(x, 1, 16, .25, .088, .2, .005, 6.155499, .02847);
    case PRO_LOG_OPENLOG_12: return par(x, 0, 8, .125, .255, .405, .01, 4.32176, .18628);
    case PRO_LOG_PARAMETRIC: return par(x, 0, 6, .08, .24, .392, .01, 4.467029, .1424);
    default: return par(x, 1, 10, .1, .1, .35, .01, 5, 0);
    }
}
static void put_file(int base, float a, float b, float c, float d, float cut, float g, float o) {
    file = (ProSdLogProfile){ .valid = 1, .kind = PRO_LOG_SD_KIND_PARAM, .log_base = (uint8_t)base, .a = a, .b = b, .c = c, .d = d, .cut = cut, .gain = g, .offset = o };
    double k = par(0, base, a, b, c, d, cut, g, o) * 1023, m = par(.18, base, a, b, c, d, cut, g, o) * 1023;
    file.black_code_10b = k > 0 && k < 1023 ? (uint16_t)lround(k) : 0; file.mid_grey_10b = m > 0 && m < 1023 ? (uint16_t)lround(m) : 0;
}

/* As pro_natcolor_convert.c calls them, with stock's own block of the other stage. */
static uint8_t stock_ccm[32] = { 1 }, stock_tone[240];
static void TONE(const uint8_t *cfg, uint8_t *out) { pro_real_log_tone(pro_real_log_now(cfg), stock_ccm, out); }
static void CCM(uint8_t *out, const uint8_t *cfg) { pro_real_log_ccm(pro_real_log_now(cfg), out, stock_tone); }

int main(void) {
    static const struct { uint32_t menu; uintptr_t p; double most; } T[] = {
        { 1, PRO_LOG_ACESCCT, 4.6 }, { 2, PRO_LOG_OPENLOG_14, .6 }, { 3, PRO_LOG_OPENLOG_15, 1.6 }, { 5, PRO_LOG_OPENLOG_12, .5 }, { 6, PRO_LOG_PARAMETRIC, .5 } };
    static const int16_t stock_m[9] = { 974, -85, 135, 28, 971, 25, 69, -26, 981 };
    _Alignas(4) uint8_t out[240], was[240], cfg[0x200] = { 0 };
    uint16_t k[31]; uint8_t size[10];
    double tops[2] = { 7.28, 3.76 };
    cfg[0x142] = cfg[0x59] = 1;
#define FILL(top) do { camera(k, size, top); memset(out, 0xA5, sizeof out); for (int c = 0; c < 3; c++) memcpy(out + 62*c, k, 62); memcpy(out + 186, size, 10); memcpy(was, out, sizeof out); memcpy(stock_tone, out, 240); } while (0)
#define SAME() (!memcmp(was, out, sizeof out))
    for (int v = 0; v < 2; v++) for (unsigned i = 0; i < 6; i++) {
        uintptr_t p = i < 5 ? T[i].p : 0; double most = i < 5 ? T[i].most : 1;
        FILL(tops[v]);
        if (i == 5) { put_file(1, 10, .1f, .1f, .35f, .01f, 7.2f, 0); /* made to fit below */
            file.offset = (float)(truth(99, .01) - .072); file.black_code_10b = (uint16_t)lround(file.offset * 1023); assert(pro_real_log_fits(&file)); user = &file; menu = 7; }
        else menu = T[i].menu;
        TONE(cfg, out);
        assert(!memcmp(out + 186, k_pro_real_log_size, 10) && !memcmp(out + 196, was + 196, sizeof out - 196));
        assert(!memcmp(out, out + 62, 62) && !memcmp(out, out + 124, 62));
        double worst = 0, last = -1; const uint16_t *n = (const uint16_t *)out;
        for (int x = 0; x <= 8192; x++) {
            double lx = (pow(10, (bezier(k, size, x) / 16383 - .790453) / .344676) - .009468) / .555556, y = bezier(n, k_pro_real_log_size, x), fy = bezier(k, size, x) / 16383;
            if (fy < .100537775) lx = (fy - .092864) / 8.735631;
            if (lx < 0) lx = 0;
            double t = i < 5 ? truth(p, lx) : lx < .01 ? 7.2 * lx + truth(99, .01) - .072 : truth(99, lx);
            double e = fabs(y / 16383 - (t > 1 ? 1 : t)) * 1023;
            if (e > worst) worst = e;
            assert(y >= last); last = y;
        }
        printf("%s, F-Log top %.2f: at most %.2f of 1023 off\n", i < 5 ? pro_log_get_spec((ProCinemaLogProfile)p)->name : "a .flog file", tops[v], worst);
        assert(worst < most);
        /* The matrix: the profile's own after F-Log's. A file and the plain profiles leave F-Log's. */
        out[0] = 1; memcpy(out + 2, stock_m, 18); CCM(out, cfg);
        const int16_t *m = (const int16_t *)(out + 2), *own = i < 5 ? pro_log_get_spec((ProCinemaLogProfile)p)->ccm_q10 : NULL;
        for (int r = 0; r < 3; r++) {
            assert(m[3*r] + m[3*r+1] + m[3*r+2] == 1024);
            for (int c = 0; c < 3; c++) {
                double w = own ? (own[3*r] * stock_m[c] + own[3*r+1] * stock_m[3+c] + own[3*r+2] * stock_m[6+c]) / 1024. : stock_m[3*r+c];
                assert(fabs(m[3*r+c] - w) < 1.6);
            }
        }
        if (!own || p == PRO_LOG_OPENLOG_14) assert(!memcmp(m, stock_m, 18));
        assert(fabs(pro_real_log_grey() / 16383. - (i < 5 ? truth(p, .18) : truth(99, .18))) < 1e-3);
    }
    /* Everything else stays stock's. */
    menu = 2;
    for (int i = 0; i < 11; i++) {
        FILL(7.28);
        if (i == 0) menu = 0;
        if (i == 1) menu = 4;
        if (i == 2) f_log = 0;
        if (i == 3) f_log = 0, menu = 7;
        if (i == 4) movie = 0;
        if (i == 5) cfg[0x142] = 2;
        if (i == 6) cfg[0x142] = 0;
        if (i == 7) cfg[0x142] = 0x81;
        if (i == 8) menu = 7, user = NULL;
        if (i == 9) cfg[0x59] = 0;
        if (i == 10) service = 1;
        TONE(cfg, out); assert(SAME()); CCM(out, cfg); assert(SAME()); if (i < 5 || i == 8) assert(pro_real_log_grey() == 7520);
        menu = 2; f_log = movie = 1; cfg[0x142] = cfg[0x59] = 1; user = &file; service = 0;
    }
    /* Settings that are not F-Log's: nothing is written. */
    for (int i = 0; i < 5; i++) {
        FILL(7.28); uint16_t *g = (uint16_t *)(out + 62);
        if (i == 0) out[190] = 5;
        if (i == 1) out[186] = 200;
        if (i == 2) g[7] = 20000;
        if (i == 3) g[7] = 0;
        if (i == 4) for (int j = 0; j < 31; j++) g[j] = 300;
        memcpy(was, out, sizeof out); memcpy(stock_tone, out, 240); TONE(cfg, out); assert(SAME());
        /* and the matrix stays stock's too */
        uint8_t m[32] = { 1 }; memcpy(m + 2, stock_m, 18); menu = 1; CCM(m, cfg); assert(!memcmp(m + 2, stock_m, 18)); menu = 2;
    }
    {   /* Stock's matrix is off: neither of the two. */
        FILL(7.28); stock_ccm[0] = 0; menu = 1; TONE(cfg, out); assert(SAME()); stock_ccm[0] = 1;
        uint8_t m[32] = { 0 }; memcpy(m + 2, stock_m, 18); CCM(m, cfg); assert(!memcmp(m + 2, stock_m, 18));
        m[0] = 1; CCM(m, cfg); assert(memcmp(m + 2, stock_m, 18)); menu = 2;
    }
    /* A clip keeps what it started with, also OFF. */
    menu = 2; FILL(7.28); TONE(cfg, out); uint8_t log14[240]; memcpy(log14, out, 240);
    open_clip = 0x1000; FILL(7.28); TONE(cfg, out); assert(!memcmp(out, log14, 240));
    menu = 5; FILL(7.28); TONE(cfg, out); assert(!memcmp(out, log14, 240));
    menu = 0; FILL(7.28); TONE(cfg, out); assert(!memcmp(out, log14, 240));
    open_clip = 0xffffffff; FILL(7.28); TONE(cfg, out); assert(SAME());
    /* Chosen before the clip, but no picture showed it yet: the clip keeps what the last picture had, and asking for grey changes nothing. */
    open_clip = 0; menu = 2; FILL(7.28); TONE(cfg, out); double grey = pro_real_log_grey();
    menu = 5; assert(pro_real_log_grey() == grey); open_clip = 0x1000; assert(pro_real_log_grey() == grey);
    FILL(7.28); TONE(cfg, out); assert(!memcmp(out, log14, 240)); assert(pro_real_log_grey() == grey);
    open_clip = 0; TONE(cfg, out); assert(pro_real_log_grey() != grey && pro_real_log_grey() != 7520);
    menu = 0; FILL(7.28); TONE(cfg, out); open_clip = 0x1000; menu = 2; TONE(cfg, out); assert(SAME()); assert(pro_real_log_grey() == 7520);
    /* A picture of another kind, before the clip, counts too. */
    open_clip = 0; menu = 5; cfg[0x142] = 0; TONE(cfg, out); cfg[0x142] = 1; open_clip = 0x1000; menu = 2; FILL(7.28); TONE(cfg, out); assert(!SAME() && memcmp(out, log14, 240));
    open_clip = 0;
    /* Files: the handed-over formulas fit, and nonsense does not. */
    put_file(1, 1, 0, 1/17.52f, 9.72f/17.52f, .0078125f, 10.54023774f, .072905534f); assert(pro_real_log_fits(&file));
    put_file(0, 5.5f, .06f, .245f, .391f, .01f, 5.088798f, .109983f); assert(pro_real_log_fits(&file)); ProSdLogProfile good = file;
    put_file(1, 16, .25f, .088f, .2f, .005f, 6.155499f, .02847f); assert(pro_real_log_fits(&file));
    put_file(0, 8, .125f, .255f, .405f, .01f, 4.32176f, .18628f); assert(pro_real_log_fits(&file));
    put_file(2, 6, .08f, .24f/2.302585f, .392f, .01f, 4.467029f, .1424f); assert(pro_real_log_fits(&file));
    assert(!pro_real_log_fits(NULL));
#define BAD(edit) do { file = good; edit; assert(!pro_real_log_fits(&file)); } while (0)
    BAD(file.valid = 0); BAD(file.kind = 2); BAD(file.log_base = 3); BAD(file.a = -5.5f); BAD(file.a = 0); BAD(file.c = -.245f); BAD(file.b = -1);
    BAD(file.cut = -1); BAD(file.cut = 1); BAD(file.gain = 0); BAD(file.gain = -5); BAD(file.offset = .2f); BAD(file.offset = .05f);
    BAD(file.d = 1.5f); BAD(file.d = -1); BAD(file.mid_grey_10b = 500); BAD(file.black_code_10b = 0); BAD(file.a = 2e6f); BAD(file.c = 1e-9f);
    BAD(file.a = NAN); BAD(file.d = INFINITY); BAD(file.offset = NAN);
    /* Whatever file fits, its 31 points rise. Random formulas, most with a corner where the straight part ends. */
    unsigned fit = 0, seed = 1; file = good;
#define R() ((seed = seed * 1103515245u + 12345u) >> 8 & 0xffff) / 65535.f
    for (int n = 0; n < 400000; n++) {
        file.log_base = (uint8_t)(n % 3); file.a = .5f + 40 * R() * R(); file.b = 1.5f * R() * R(); file.c = .02f + .4f * R(); file.d = .1f + .7f * R();
        file.cut = .18f * R() * R(); file.gain = .2f + 30 * R() * R();
        file.offset = file_curve(&(ProSdLogProfile){ .cut = -1, .log_base = file.log_base, .a = file.a, .b = file.b, .c = file.c, .d = file.d }, file.cut) - file.gain * file.cut - .0035f * R() + .0009f;
        float k0 = file_curve(&file, 0) * 1023, k1 = file_curve(&file, .18f) * 1023;
        if (!(k0 > 0 && k0 < 1023 && k1 > 0 && k1 < 1023)) continue;
        file.black_code_10b = (uint16_t)lroundf(k0); file.mid_grey_10b = (uint16_t)lroundf(k1);
        if (!pro_real_log_fits(&file)) continue;
        uint16_t o[31]; camera(k, size, tops[n & 1]); pro_real_log_points((uintptr_t)&file, k, size, o); fit++;
        for (int i = 1; i < 31; i++) assert(o[i] >= o[i - 1] && o[i] <= 16383);
    }
    printf("%u random files that fit: all points rise\n", fit); assert(fit > 2000);
    puts("test_real_log passed");
    return 0;
}

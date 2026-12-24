/* SPDX-License-Identifier: GPL-2.0-only */
/* Host test. Link pro_hdr_heif_neon.c and -lm. */
#include "pro_hdr_heif_neon.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
/* Host Mach-O also requires a definition for the unrelated weak menu getter. */
u32 gfx_pro_native_menus_get_jpeg_hdr(void) { return 0; }


/* ITU-R BT.2100 Tables 4 and 5. Peak zero here selects PQ. */
static double transfer(double linear, int peak) {
    if (peak) {
        double e = fmin(linear / peak, 1.0);
        return e <= 1.0/12 ? sqrt(3*e) :
               0.17883277*log(12*e - 0.28466892) + 0.55991073;
    }
    double m = pow(linear / 65535.0, 2610.0 / 16384);
    return pow((0.8359375 + 18.8515625*m) / (1 + 18.6875*m), 78.84375);
}

static double worst;
static void check(u16 packed, double expected) {
    assert(!(packed & 63));
    double err = fabs((packed >> 6) - expected);
    if (err > worst) worst = err;
    assert(err < 0.75);
}

static void compare(const u16 *rgb, int w, int h, u16 peak) {
    u16 y[256], uv[128];
    u32 n = peak ? gfx_neon_linear16_to_hlg10_p010(rgb,w,h,peak,y,uv) :
                   gfx_linear16_to_pq10_p010(rgb,w,h,y,uv);
    assert(n == (u32)(w*h));
    for (int j = 0; j < h; j += 2) {
        for (int i = 0; i < w; i += 2) {
            double cb = 0, cr = 0;
            for (int k = 0; k < 4; ++k) {
                int p = (j + k/2)*w + i + k%2;
                double r = rgb[3*p], g = rgb[3*p+1], b = rgb[3*p+2];
                double rp = transfer(0.627403896*r + 0.329283038*g + 0.043313066*b, peak);
                double gp = transfer(0.069097289*r + 0.919540395*g + 0.011362316*b, peak);
                double bp = transfer(0.016391439*r + 0.088013308*g + 0.895595253*b, peak);
                double yp = 0.2627*rp + 0.678*gp + 0.0593*bp;
                check(y[p], 1023*yp);
                cb += (bp - yp) / 1.8814;
                cr += (rp - yp) / 1.4746;
            }
            check(uv[j/2*w+i],   512 + cb*1023/4);
            check(uv[j/2*w+i+1], 512 + cr*1023/4);
        }
    }
}

static void ramps(u16 peak) {
    u16 rgb[256*3], y[256], uv[128];
    worst = 0;
    for (int base = 0; base < 65536; base += 256) {
        /* Gray, primaries and secondaries at every 16-bit intensity. */
        for (int mask = 1; mask <= 7; ++mask) {
            for (int i = 0; i < 256; ++i)
                for (int c = 0; c < 3; ++c)
                    rgb[3*i+c] = (mask & (1 << c)) ? (u16)(base+i) : 0;
            compare(rgb,16,16,peak);
        }
        if (peak) gfx_neon_linear16_to_hlg10_p010(rgb,16,16,peak,y,uv);
        else gfx_linear16_to_pq10_p010(rgb,16,16,y,uv);
        for (int i = 0; i < 128; ++i) assert(uv[i] == 512*64);
        for (int i = 1; i < 256; ++i) assert(y[i] >= y[i-1]);
        if (!base) assert(!y[0]);
        if (base == 65280) assert(y[255] == 1023*64);
    }
    /* Distinct chroma at all four positions, including opposite colors. */
    for (int i = 0; i < 256*3; ++i) rgb[i] = (i*17 % 31 < 15) ? 65535 : 0;
    compare(rgb,32,8,peak);
    printf("%s peak %u, worst absolute error %.5f codes\n",
           peak ? "HLG" : "PQ", (unsigned)peak, worst);
}

int main(void) {
    u16 rgb[12] = {1,2,3, 65535,0,0, 0,32768,0, 0,0,65535};
    u16 y[4], uv[2], def[4], def_uv[2];
    assert(!gfx_linear16_to_pq10_p010(rgb,3,2,y,uv));
    assert(!gfx_linear16_to_pq10_p010(rgb,2,0,y,uv));
    assert(!gfx_linear16_to_pq10_p010(rgb,16386,2,y,uv));
    assert(!gfx_linear16_to_pq10_p010(NULL,2,2,y,uv));
    assert(!gfx_neon_linear16_to_hlg10_p010(rgb,2,2,1,NULL,uv));
    assert(!gfx_neon_linear16_to_hlg10_p010(rgb,2,2,1,y,NULL));
    assert(gfx_neon_linear16_to_hlg10_p010(rgb,2,2,0,def,def_uv) == 4);
    assert(gfx_neon_linear16_to_hlg10_p010(rgb,2,2,32768,y,uv) == 4);
    for (int i = 0; i < 4; ++i) assert(def[i] == y[i]);
    for (int i = 0; i < 2; ++i) assert(def_uv[i] == uv[i]);
    compare(rgb,2,2,1);
    compare(rgb,2,2,13);
    ramps(65535);
    ramps(32768);
    ramps(0);
    return 0;
}

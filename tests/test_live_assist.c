/* SPDX-License-Identifier: GPL-2.0-only
 * Frame sizes behind the Surround View menu values. The drawing itself runs in
 * tests/trace_live_assist.py. */
#define PRO_HOST_TEST 1
#include "pro_live_assist.c"
#include <assert.h>

int main(void) {
    /* menu value, aspect ABI, framebuffer width/height, sensor width/height, stock enum */
    static const unsigned cases[][7] = {
        {3, 8, 576, 768, 6552, 8736, 255},
        {4, 9, 896, 768, 10192, 8736, 6},
        {7, 10, 1024, 428, 11648, 4872, 255}
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const unsigned *v = cases[i];
        ProSurroundCropRect r;
        assert(k_surround[v[0]] == v[1]);
        assert(pro_surround_calc_rect(1024, 768, v[1], PRO_CROP_1_00X, &r));
        unsigned w = r.fb_x1 - r.fb_x0, h = r.fb_y1 - r.fb_y0;
        assert(w == v[2] && h == v[3] && r.sensor_w == v[4] && r.sensor_h == v[5]);
        assert(r.stock_easpect == v[6] && r.fb_x0 * 2u + w == 1024 && r.fb_y0 * 2u + h == 768);
    }
    return 0;
}

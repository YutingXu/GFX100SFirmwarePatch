/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pro_format_hooks.h"

uint32_t pro_trial_cinema(uint32_t option, uint32_t detail[8]);

/* Any entry into the live configuration path must fail the regression. */
uint32_t gfx_pro_native_menus_get_val(uint32_t id) {
    (void)id;
    assert(0);
    return 0;
}

int main(void) {
    const uint32_t dims[][4] = {
        {3840,2880,3882,2912}, {2880,2160,3882,2912}, {3840,2160,11776,2208},
        {1920,1080,3882,1092}, {1280,720,3882,582}
    };
    const uint32_t ids[] = {161, 161, 61, 111, 204};
    uint32_t d[10];
    pro_format_hooks_init();
    assert(!pro_trial_cinema(1, NULL));
    assert(!pro_trial_cinema(0, d) && !pro_trial_cinema(6, d) && !pro_trial_cinema(UINT32_MAX, d));
    for (unsigned state = 0; state < 2; ++state) {
        ProFmtMovieExtManualCfg cfg = {state,3,2,state};
        if (state) {
            pro_format_hooks_set_movie_ext_cfg(&cfg);
            assert(pro_format_movie_check_request(0,1));
        }
        const ProFmtMovieDiagnostics before = *pro_format_movie_diagnostics();
        const ProFmtMovieExtTelem counts = *pro_format_hooks_movie_ext_telemetry();
        for (unsigned i = 0; i < 5; ++i) {
            memset(d, 0xa5, sizeof d);
            assert(pro_trial_cinema(i+1, d+1) == 1u);
            assert(d[0] == 0xa5a5a5a5 && d[9] == d[0]);
            unsigned w = dims[i][0], h = dims[i][1], sw = dims[i][2], sh = dims[i][3];
            unsigned rate = i < 3 ? 30 : i == 3 ? 75 : 120;
            assert(d[1] == (w | h<<16) && d[2] == (sw | sh<<16));
            assert((d[3]&65535) == ids[i] && d[3]>>16 == (i < 2 ? 38u : i == 2 ? 1u : i == 3 ? 20u : 30u));
            assert(d[4] == (i < 3 ? 2997u : 100u*rate));
            assert(d[5] == 1000u*rate && d[6] == d[5]);
            assert((d[7]&65535) == (i < 3 ? 1001u : 1000u) && d[7]>>16 == rate);
            if (i < 2) {
                assert((d[8]&65535) == 4096*(sw-1)/(w-1));
                assert(d[8]>>16 == 4096*(sh-1)/(h-1));
            } else if (i == 2) {
                assert((d[8]&65535)*2+w == sw && (d[8]>>16)*2+sh == 1273*2+6364);
            } else {
                assert((d[8]&65535) == (w > sw ? w-sw : 0) && d[8]>>16 == (h > sh ? h-sh : 0));
            }
            if (!state) {
                printf("cinema %u", i+1);
                for (unsigned k = 1; k <= 8; ++k) printf(" %08x", d[k]);
                puts("");
            }
        }
        assert(!memcmp(&before, pro_format_movie_diagnostics(), sizeof before));
        assert(!memcmp(&counts, pro_format_hooks_movie_ext_telemetry(), sizeof counts));
        assert(pro_format_crop4k_get_sensor_cfg(NULL, NULL, NULL) == state);
    }
}

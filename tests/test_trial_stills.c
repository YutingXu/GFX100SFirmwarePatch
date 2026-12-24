/* SPDX-License-Identifier: GPL-2.0-only
 * cc -std=c11 -O2 -Ipayload/src tests/test_trial_stills.c \
 *   payload/src/pro_trial_stills.c payload/src/pro_hdr_heif_neon.c \
 *   payload/src/pro_still_export.c payload/src/pro_extended_iq.c \
 *   payload/src/pro_clarity_async.c payload/src/pro_control_ops.c -o /tmp/test_trial_stills
 */
#include "pro_clarity_async.h"
#include "pro_hdr_heif_neon.h"
#include "pro_trial.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* No menu state is needed. The host linker resolves these weak callbacks. */
uint32_t gfx_pro_native_menus_get_jpeg_hdr(void) {
    assert(0);
    return 0;
}
uint32_t gfx_pro_native_menus_get_val(uint32_t id) {
    (void)id;
    assert(0);
    return 0;
}

int main(void) {
    static const uint32_t answers[][8] = {
        {4, 8192, 3, 255, 320, 350, 2033, 0xbed04cf7u},
        {177, 520, 656, 597, 457, 482, 626, 650},
        {1011, 506, 253, 34, 50, 53, 52, 576}
    };
    static const uint32_t options[] = {1, 2, 3, 3, 2, 1};
    const ProUhdrRuntimeCtx jpeg = g_pro_uhdr_ctx;
    const ProClarityAsyncState clarity = g_pro_clarity_state;
    uint32_t untouched[8] = {0};
    assert(!pro_trial_stills(1, NULL));
    assert(!pro_trial_stills(0, untouched) && !pro_trial_stills(4, untouched));
    assert(!pro_trial_stills(UINT32_MAX, untouched));
    for (unsigned i = 0; i < 8; ++i) assert(!untouched[i]);
    assert(!pro_trial_image_extra(0,untouched) && !pro_trial_image_extra(4,untouched));
    for (unsigned i=1;i<=3;++i) assert(pro_trial_image_extra(i,untouched)==1);
    assert(untouched[0]==0xbed04cf7u && untouched[0]==untouched[2] &&
           untouched[1]==untouched[3] && untouched[4]==2353 && untouched[5]==2353);
    for (unsigned i = 0; i < sizeof options / sizeof options[0]; ++i) {
        uint32_t words[10] = {0x12345678, [9]=0xabcdef01};
        uint32_t option = options[i];
        uint32_t passed = pro_trial_stills(option, words+1);
        fprintf(stderr, "stills option %u result %u", option, passed);
        for (unsigned j = 1; j <= 8; ++j) fprintf(stderr, " %u", words[j]);
        fputc('\n', stderr);
        assert(passed == 1 && words[0] == 0x12345678 && words[9] == 0xabcdef01);
        assert(!memcmp(words+1, answers[option-1], sizeof answers[0]));
        assert(!memcmp(&jpeg, &g_pro_uhdr_ctx, sizeof jpeg));
        assert(!memcmp(&clarity, &g_pro_clarity_state, sizeof clarity));
    }
}

/* SPDX-License-Identifier: GPL-2.0-only
 * cc -ffunction-sections -Wl,-dead_strip -Ipayload/src tests/test_surround_crop.c -o /tmp/test_surround && /tmp/test_surround
 */
#include <stdio.h>
/* Exercise the focus box rules. Dead-strip uncalled camera routines.
 * On ELF hosts use -Wl,--gc-sections in place of -Wl,-dead_strip. */
#include "pro_osd_abgr_hook.c"

#include <assert.h>

static GfxProEyeAfTelemetry sample;
const GfxProEyeAfTelemetry *gfx_pro_eye_af_get_telemetry(void) { return &sample; }

int main(void) {
    /* 2.13 raw INPUT eFocusMode. The GF50 AF-S survey showed 2, not MF. */
    assert(GFX_FOCUS_MODE_ADDR == 0x01C97F22u);
    assert(!show_focus_box(0, 0, 2));
    assert(show_focus_box(1, 0, 0));
    sample.valid = 1;
    for (unsigned raw = 1; raw <= 255; ++raw) {
        assert(!show_focus_box(1, raw, 2));
        assert(!show_focus_box(2, raw, 2));
        sample.seq += 2;
        assert(!show_focus_box(2, raw, 2));
    }
    assert(!show_focus_box(2, 0, 2)); /* stale on entry */
    sample.seq += 2;
    assert(show_focus_box(2, 0, 2));
    assert(!show_focus_box(2, 2, 2)); /* switch to AF-S */
    assert(!show_focus_box(2, 0, 2)); /* switch back to MF with old eye */
    sample.seq += 2;
    assert(show_focus_box(2, 0, 2));
    g_pro_live_hook_hits += 6;
    assert(!show_focus_box(2, 0, 2));
    sample.seq += 2;
    sample.valid = 0;
    assert(!show_focus_box(2, 0, 2));
    assert(!show_focus_box(3, 2, 0));
    assert(show_focus_box(3, 2, 1));
    assert(show_focus_box(3, 6, 2));
    return 0;
}

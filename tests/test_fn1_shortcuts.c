/* SPDX-License-Identifier: GPL-2.0-only
 * cc -Ipayload/src tests/test_fn1_shortcuts.c -o /tmp/test_fn1 && /tmp/test_fn1
 */
#include <assert.h>
#define PRO_FN_HOST_TEST 1
#include "pro_fn_bulb_snap.c"

static u32 selections[PRO_DGRP_COUNT], commits, shots, reads;
static u32 screenshot(void) {
    ++shots;
    return 0; /* Capture failure must not also fire the original action. */
}

u32 gfx_pro_native_menus_get_val(u32 id) {
    assert(id < PRO_DGRP_COUNT);
    ++reads;
    return selections[id];
}

u32 gfx_pro_hook_menu_commit(u16 group, u32 value) {
    assert(group >= PRO_DGRP_BASE && group <= PRO_DGRP_LAST);
    selections[group - PRO_DGRP_BASE] = value;
    ++commits;
    return 1;
}

int main(void) {
    ProFnState st;
    ProFnDispatchResult result;
    gfx_pro_fn_init(&st);
    assert(gfx_pro_fn_bind(&st, 2, PRO_FN_ID_SCREENSHOT));
    for (u32 choice = 0; choice <= 5; ++choice) {
        selections[PRO_MENU_PRO_FN_SHORTCUTS] = choice;
        for (u32 slot = 0; slot <= GFX_FN_MAX_BUTTONS + 1; ++slot) {
            if (slot == 1) continue;
            assert(!fn1_handle(slot, screenshot));
            for (u32 id = 0; id <= PRO_FN_ID_SCREENSHOT; ++id) {
                assert(!gfx_pro_fn_tramp_eval_state(&st, choice, slot, id, &result));
                assert(!result.handled);
            }
        }
    }
    assert(!reads && !shots && !commits);
    assert(!fn1_handle(1, screenshot)); /* invalid option */
    selections[PRO_MENU_PRO_FN_SHORTCUTS] = 0;
    assert(!fn1_handle(1, screenshot));
    selections[PRO_MENU_PRO_FN_SHORTCUTS] = 1;
    assert(fn1_handle(1, screenshot));
    assert(shots == 1 && !commits);

    const u32 targets[] = {PRO_MENU_GLASS_EFFECT, PRO_MENU_STARLIGHT_MODE, PRO_MENU_SURROUND_VIEW};
    for (u32 i = 0; i < 3; ++i) {
        selections[PRO_MENU_PRO_FN_SHORTCUTS] = i + 2;
        u32 id = targets[i], count = i == 2 ? 9 : 2;
        for (u32 j = 0; j < count; ++j) {
            assert(fn1_handle(1, screenshot));
            assert(gfx_pro_fn_tramp_eval_state(&st, i+2, 1, 102, &result));
            assert(selections[id] == (j + 1) % count);
            assert(result.new_value == selections[id]);
        }
        selections[id] = 1; /* Changed in menu since previous press. */
        assert(fn1_handle(1, screenshot) && selections[id] == 2 % count);
    }
    assert(shots == 1 && commits == 16);
    return 0;
}

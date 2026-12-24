/* SPDX-License-Identifier: GPL-2.0-only
 * Regression coverage for the offline model. No hardware adapters. */
#include <assert.h>
#include "pro_shutter_lag_accel.h"

typedef struct {
    uint32_t time, writes, level;
} Fake;

static uint32_t now(void *ctx) { return ((Fake *)ctx)->time; }
static void wait_us(uint32_t us, void *ctx) { ((Fake *)ctx)->time += us; }
static void write_level(uint32_t pin, uint32_t level, void *ctx) {
    Fake *f = ctx;
    assert(pin == GFX_PRO_SHUTTER_RAIL_GPIO);
    f->writes++;
    f->level = level;
}

int main(void) {
    const uint32_t modes[] = {GFX_PRO_SHUTTER_MS, GFX_PRO_SHUTTER_EFCS,
                              GFX_PRO_SHUTTER_ES, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(modes) / sizeof(*modes); ++i) {
        GfxProShutterRailState st;
        Fake f = {.time = UINT32_MAX - 100000u};
        GfxProRailOps ops = {write_level, wait_us, now, &f};
        gfx_pro_rail_init(&st);
        if (i >= 2) {
            assert(!gfx_pro_rail_on_s1_press(&st, &ops, modes[i]));
            assert(!gfx_pro_rail_ensure_ready(&st, &ops, modes[i]));
            assert(!st.energized && !st.s1_held && !f.writes);
            continue;
        }
        assert(gfx_pro_rail_on_s1_press(&st, &ops, modes[i]));
        gfx_pro_rail_on_s1_release(&st, &ops);
        f.time += 249999u;  /* Wrap through zero. */
        assert(!gfx_pro_rail_tick(&st, &ops));
        assert(gfx_pro_rail_on_s1_press(&st, &ops, modes[i]));
        f.time++;
        assert(!gfx_pro_rail_tick(&st, &ops));
        assert(st.s1_held && f.level && f.writes == 1);
        gfx_pro_rail_on_s1_release(&st, &ops);
        f.time += 249999u;
        assert(!gfx_pro_rail_tick(&st, &ops));
        f.time++;
        assert(gfx_pro_rail_tick(&st, &ops));
        assert(!gfx_pro_rail_tick(&st, &ops));
        assert(!st.energized && !f.level && f.writes == 2);
    }
    return 0;
}

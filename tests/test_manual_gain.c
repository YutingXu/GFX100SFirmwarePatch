/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include "pro_live_nd_dgo_hook.h"

static uint32_t menu, queries, expected_pair;
uint32_t gfx_pro_native_menus_get_dual_gain(void) { return menu; }
uint32_t gfx_pro_native_menus_get_sw_dgo(void) { return 0; }
uint32_t gfx_pro_native_menus_get_val(uint32_t id) { (void)id; return 0; }

static int32_t calibrated(uint32_t pair, void *user) {
    assert(pair == expected_pair && user == &queries);
    ++queries;
    return pair ? 865 : 730;
}

int main(void) {
    gfx_pro_lnd_dgo_init();
    ProLndDgoOps ops = {.stock_hcg_switch_sv10=calibrated,.user=&queries};
    assert(gfx_pro_lnd_dgo_try_set_ops(&ops));
    unsigned clamped = 0, high = 0, low = 0, checks = 0;
    for (unsigned a = 0; a < 3; ++a) for (unsigned b = 0; b < 3; ++b) {
        expected_pair = a == 1 || b == 1;
        int t = expected_pair ? 865 : 730;
        for (menu = 0; menu <= 3; ++menu) {
            assert(!gfx_pro_hook_imx461_hcg(t,a,b,NULL));
            for (int delta = -102; delta <= 102; ++delta) {
                unsigned before = queries, out = 0xa5;
                unsigned force_h = menu == PRO_DUAL_GAIN_FORCE_HCG;
                unsigned force_l = menu == PRO_DUAL_GAIN_FORCE_LCG;
                unsigned allowed = (force_h && delta >= -100) || (force_l && delta <= 100);
                assert(gfx_pro_hook_imx461_hcg(t+delta,a,b,&out) == allowed);
                assert(queries == before + force_l + force_h);
                assert(out == (allowed ? force_h : 0xa5));
                high += allowed && force_h;
                low += allowed && force_l;
                clamped += !allowed && (force_h || force_l);
                ++checks;
            }
        }
    }
    assert(g_pro_lnd_dgo_state.hcg_clamped == clamped && clamped == 36);
    assert(g_pro_lnd_dgo_state.hcg_forced_hcg == high && high == 1827);
    assert(g_pro_lnd_dgo_state.hcg_forced_lcg == low && low == 1827);
    printf("%u manual conversion gain checks, %u high, %u low, %u clamped\n",
           checks,high,low,clamped);
}

/* SPDX-License-Identifier: GPL-2.0-only
 * ARM movie Film Simulation tests for arm_wiring.c. */
#include <stddef.h>
#include "../payload/src/pro_native_menus.h"

static void test_movie_films(uint32_t ee, const uint16_t *original, const uint16_t looks[][16384]) {
    enum { STILL = 0x451, MOVIE = 0x454, BASES = 0x460000 };
    static uint16_t actual[16384];
    uint16_t fields[3];
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t id = 32 + i;
        assert(call(addr(gfx_pro_hook_menu_pred), MOVIE, id, buf, 0) && !read_word(buf));
        for (unsigned mode = 1; mode <= 3; ++mode) {
            assert(call(addr(gfx_pro_hook_menu_gate), mode, MOVIE, id, buf));
            assert(read_word(buf) == (mode == 1));
        }
        assert(commit(MOVIE, id) >= 2);
        assert(call(addr(gfx_pro_hook_menu_get), MOVIE, buf, 0, 0) && read_word(buf) == id);
        assert(!value(27) && !value(4));
        assert(!clip_tags(ee, original, fields));
        for (unsigned live = 0; live <= 1; ++live) {
            lut(live, actual);
            assert(!memcmp(actual, looks[i], sizeof actual));
        }
        /* Film -> OpenLog-14 / HLG -> film. The shared stage must release both cursors. */
        commit(0x7f0, i == 1 ? 4 : 2);
        assert(!call(addr(gfx_pro_hook_menu_get), MOVIE, buf, 0, 0));
        assert(!call(addr(gfx_pro_hook_menu_get), STILL, buf, 0, 0));
        assert(clip_tags(ee, original, fields) == (i == 1));       /* OpenLog-14 works on F-Log and keeps stock's label */
        if (i == 1) assert(fields[0] == 9 && fields[1] == 18 && fields[2] == 9);
    }

    unsigned embedded = read_word(addr(g_pro_user_cube_present)), supported = embedded;
#if defined(TEST_SD_a) && defined(TEST_SD_b)
    supported = 1; /* A card may hold one. It is read later, in another task. */
#endif
    assert(call(addr(gfx_pro_hook_menu_pred), MOVIE, 35, buf, 0));
    assert(read_word(buf) == (supported ? 0 : 3));
    assert(call(addr(gfx_pro_hook_menu_gate), 1, MOVIE, 35, buf) && read_word(buf) == supported);
    if (embedded) {
        assert(commit(MOVIE, 35) >= 2 && !value(27));
        check(uc_mem_read(cpu, addr(g_pro_user_cube), image, sizeof actual));
        for (unsigned live = 0; live <= 1; ++live) {
            lut(live, actual);
            assert(!memcmp(image, actual, sizeof actual));
        }
    } else {
        assert(commit(MOVIE, 35) == 1 && value(27) == 2);
        if (!supported) {
            /* An older slot may have left USER selected in shared RAM. */
            uint8_t stale = 35;
            uint32_t field = addr(g_pro_menu_state) + offsetof(ProNativeMenuState, pro_film_sim_mode);
            check(uc_mem_write(cpu, field, &stale, 1));
            assert(!call(addr(gfx_pro_hook_menu_get), MOVIE, buf, 0, 0));
            assert(!call(addr(gfx_pro_hook_menu_get), STILL, buf, 0, 0));
            assert(!call(addr(gfx_pro_native_menus_get_film_sim_pro), 0, 0, 0, 0));
        }
    }

    /* Real ARM commit trampoline, with stock getter/commit continuations
     * reading and writing bases[group] in guest RAM after their prologues. */
    const uint32_t get[] = {0xe59f1008, 0xe7910100, 0xe28dd09c, 0xe8bd8ff0, BASES};
    const uint32_t set[] = {0xe59f200c, 0xe7821100, 0xe1a00001, 0xe28dd024, 0xe8bd8ff0, BASES};
    const uint32_t one = 1;
    check(uc_mem_write(cpu, 0x21697f4, get, sizeof get));
    check(uc_mem_write(cpu, 0x215decc, set, sizeof set));
    check(uc_mem_write(cpu, BASES + MOVIE*4, &one, 4));
    check(uc_mem_write(cpu, BASES + STILL*4, &one, 4));
    const unsigned groups[] = {MOVIE, STILL, STILL, MOVIE};
    for (unsigned i = 0; i < 4; ++i) {
        unsigned group = groups[i], next = read_word(BASES + group*4) ^ 1;
        assert(call(addr(gfx_pro_tramp_menu_commit), group, 32 + i%3, 0, 0) == next);
        assert(read_word(BASES + group*4) == next);
    }
    assert(!value(27) && commit(MOVIE, 36) == 1);
    assert(!commit(0x455, 0) && call(addr(gfx_pro_hook_menu_get), MOVIE, buf, 0, 0));
    const unsigned stock[][2] = {{MOVIE, 3}, {0x456, 0x14}, {0x457, 8}};
    for (unsigned i = 0; i < 3; ++i) {
        commit(0x7d9, 3);
        assert(!value(4) && commit(MOVIE, 32) >= 2 && !value(4));
        assert(!commit(stock[i][0], stock[i][1]));
        assert(!call(addr(gfx_pro_native_menus_get_film_sim_pro), 0, 0, 0, 0));
        commit(0x7f0, 4);
        assert(!commit(stock[i][0], stock[i][1]) && !value(27));
        assert(!clip_tags(ee, original, fields));
    }
    puts("L16/L19 movie film, independent stock refresh, USER gating and log restore passed");
}

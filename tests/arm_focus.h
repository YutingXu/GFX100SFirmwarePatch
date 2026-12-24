/* SPDX-License-Identifier: GPL-2.0-only
 * Included by arm_wiring.c. Stack arguments start at call()'s initial SP. */
static void focus_eye(void) {
    const uint32_t p = 0x460000, cfg = p + 512, out = p + 640;
    uint8_t ramp[256];
    uint16_t params[32] = {0, 16, 16, 16, 16};
    for (unsigned i = 0; i < 256; ++i) ramp[i] = i;
    check(uc_mem_write(cpu, p, ramp, sizeof ramp));
    check(uc_mem_write(cpu, cfg, params, sizeof params));
    call(addr(gfx_eye_threshold_fast), p, cfg, out, 0);
    /* One sample per bin, so no spike. The 10% and 90% ranks are 25 and 230. */
    assert(read_word(out) == (24 | 24 << 16));
    assert(read_word(out + 4) == (229 | 11 << 16));

    /* Subject routing only. Selecting a mode never reads a card. */
    for (unsigned group = 0x3fa; group <= 0x3fb; ++group) {
        for (unsigned i = 1; i <= 5; ++i) {
            commit(group, 32 + i);
            assert(call(addr(gfx_pro_native_menus_get_ai_subject_af), 0, 0, 0, 0) == (i == 1 ? 0 : i)); /* 1 was AUTO */
        }
        commit(group, 0);
        assert(!call(addr(gfx_pro_native_menus_get_ai_subject_af), 0, 0, 0, 0));
    }

    /* Stock selection is absent. Both fallback stubs report no candidate. */
    const uint32_t miss[] = {0xe3a00000, 0xe12fff1e};
    check(uc_mem_write(cpu, 0x025a5ef0, miss, sizeof miss));
    check(uc_mem_write(cpu, 0x025a72e4, miss, sizeof miss));
    uint8_t flat[64 * 64 * 2];
    memset(flat, 128, sizeof flat);
    check(uc_mem_write(cpu, p + 1024, flat, sizeof flat));
    uint32_t args[] = {16, cfg, 0, 9}, center = 32 | 32 << 16;
    uint32_t telemetry = addr(g_gfx_pro_eye_af_telem);
    uint32_t hits = read_word(telemetry + 4);
    check(uc_mem_write(cpu, out, &center, 4));
    check(uc_mem_write(cpu, 0x4fe0000, args, sizeof args));
    assert(!call(addr(gfx_single_eye_search_fast), out, p + 1024, 64, 64));
    assert(!(read_word(telemetry) & 1) && read_word(telemetry + 4) == hits + 1);
    assert(read_word(telemetry + 16) == (64 | 64 << 16));
    assert((read_word(telemetry + 20) & 65535) == 9);
    puts("L20 Eye AF histogram and flat-frame no-lock telemetry passed");

    puts("L21 Subject AF still/movie menus passed");
}

static void focus_assist(void) {
    for (unsigned group = 0x55a; group <= 0x55b; ++group) {
        for (unsigned i = 1; i <= 3; ++i) {
            commit(group, 31 + i);
            assert(call(addr(gfx_pro_native_menus_get_mf_green), 0, 0, 0, 0) == i);
        }
        commit(group, 0);
        assert(!call(addr(gfx_pro_native_menus_get_mf_green), 0, 0, 0, 0));
    }
    const uint32_t cfg = 0x460000;
    for (unsigned mode = 0; mode <= 1; ++mode) {
        check(uc_mem_write(cpu, cfg, &mode, 4));
        uint32_t last = 0x80000000u - (mode ? 728 * 4 + 8 : 729 * 4 + 16);
        assert(!call(addr(gfx_pro_pdaf_curve_check), cfg, last, 729, cfg + 4));
        assert(call(addr(gfx_pro_pdaf_curve_check), cfg, last + 4, 729, cfg + 4));
        assert(call(addr(gfx_pro_pdaf_curve_check), cfg, cfg + 64, 730, cfg + 4));
    }
    puts("L22 MF assist menus and PDAF sample bounds passed");
}

static void focus_chase(void) {
    enum { IN = 0x460000, SPEC = IN + 4096, WORK = SPEC + 4096, OUT = WORK + 8192 };
    int16_t input[1024] = {[16 * 32 + 8] = 1024}, output[1024];
    /* Impulse at (8,16). The transposed spectrum advances a quarter turn
     * per horizontal bin and half a turn per vertical bin, exactly in Q8. */
    const uint32_t phases[] = {32, 0xffe00000, 0x0000ffe0, 0x00200000};
    check(uc_mem_write(cpu, IN, input, sizeof input));
    call(addr(gfx_chase_fft2d_32_fwd_neon), IN, SPEC, WORK, 32);
    for (unsigned u = 0; u < 32; ++u)
        for (unsigned v = 0; v < 17; ++v)
            assert(read_word(SPEC + (u * 17 + v) * 4) == phases[(u + 2 * v) % 4]);
    call(addr(gfx_chase_ifft2d_32_neon), SPEC, OUT, WORK, 32);
    check(uc_mem_read(cpu, OUT, output, sizeof output));
    assert(!memcmp(input, output, sizeof input));
    puts("L45 AF-C 32x32 forward spectrum and inverse FFT passed");
}

static void focus_movie(void) {
    const uint32_t out = 0x460000;
    const uint32_t untouched = 0xa5a55a5a;
    check(uc_mem_write(cpu, out, &untouched, sizeof untouched));
    /* A rate both 4:3 rows have, so neither needs a stock rate change. */
    const uint8_t rate = 1; /* 23.98p. Stock stores the list value + 1 */
    uint8_t old;
    check(uc_mem_read(cpu, 0x1c97eb8 + 0x6e, &old, 1));
    check(uc_mem_write(cpu, 0x1c97eb8 + 0x6e, &rate, 1));
    for (unsigned i = 0; i < 4; ++i) {
        assert(commit(i < 2 ? 0x406 : 0x408, 32 + (i & 1)));
        for (unsigned res = 7; res <= 8; ++res) {
            for (unsigned axis = 0; axis <= 1; ++axis) {
                assert(!call(addr(gfx_pro_mov_wh_hook), axis, res, 2, out));
                assert(read_word(out) == untouched);
                assert(!call(addr(gfx_pro_mov_wh_hook), axis, res, 7, out));
                assert(read_word(out) == untouched);
            }
        }
    }
    assert(!commit(0x406, 0));
    check(uc_mem_write(cpu, 0x1c97eb8 + 0x6e, &old, 1));
    puts("L25 Both Open Gate sizes, 1080p75 and 720p120 keep stock resolution on 2.13");

    /* 600 and 720 need one-second buffers that hold them. This emulator has no
     * stock memory, so write the pool table entries: 4K, then Full HD with the
     * stock buffers and with the larger ones. No table at all means 500. */
    const uint8_t uhd = 8, fhd = 7;
    const uint32_t rows = 0x27288f0, entry = 0x2734da0 + 8 * 22;
    uint8_t size;
    check(uc_mem_read(cpu, 0x2d64ec0 + 0x6c, &size, 1));
    const uint32_t rates[] = {500, 600, 720, 50, 75}, room[] = {0, 71360512, 135557120};
    for (unsigned k = 0; k < 3; ++k) {
        check(uc_mem_write(cpu, entry, (uint32_t[]){k ? 1 : 0, rows}, 8));
        check(uc_mem_write(cpu, entry + 3 * 0x108, (uint32_t[]){1, rows + 48}, 8));
        check(uc_mem_write(cpu, rows + 24, &room[k], 4));
        check(uc_mem_write(cpu, rows + 48 + 24, &room[2], 4));
        for (unsigned i = 0; i < 5; ++i) {
            commit(0x40b, 32 + i);
            uint32_t target = rates[i] * 1000000;
            check(uc_mem_write(cpu, 0x2d64ec0 + 0x6c, &uhd, 1));
            assert(call(addr(gfx_pro_vid_bitrate_bps_hook), 400000, 0, 0, 0) == target);
            check(uc_mem_write(cpu, 0x2d64ec0 + 0x6c, &fhd, 1));
            assert(call(addr(gfx_pro_vid_bitrate_bps_hook), 400000, 0, 0, 0) ==
                   (target > 500000000 && k < 2 ? 500000000 : target));
            assert(call(addr(gfx_pro_vid_bitrate_bps_hook), 400000, 1, 0, 0) == 409600000);
        }
    }
    check(uc_mem_write(cpu, entry, (uint32_t[]){0, 0}, 8));
    check(uc_mem_write(cpu, entry + 3 * 0x108, (uint32_t[]){0, 0}, 8));
    commit(0x40b, 0);
    assert(call(addr(gfx_pro_vid_bitrate_bps_hook), 400000, 0, 0, 0) == 409600000);
    check(uc_mem_write(cpu, 0x2d64ec0 + 0x6c, &size, 1));
    puts("L56 Five bitrate tiers, 500 at most in stock Full HD buffers, stock rate in high speed and stock fallback passed");
}

static void test_focus(void) {
    focus_eye();
    focus_assist();
    focus_movie();
    focus_chase();
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Exercise linked slot entry points with private guest memory fixtures. */
enum { SYS_RAM = 0x460000, SYS_SP = 0x4fe0000 };

static void system_thermal(void) {
    /* The old display flags were both 1 while all five stock events were
     * zero. Changes to either flag must leave the HUD severity alone. */
    const uint32_t legacy = 0x01a3d230, ui = 0x01cb6b70, zero = 0;
    const uint8_t one = 1;
    check(uc_mem_write(cpu, 0x01a45f60, &legacy, 4));
    check(uc_mem_write(cpu, legacy + 0x6a7, &one, 1));
    check(uc_mem_write(cpu, legacy + 0x6b1, &one, 1));
    /* UI bound, board, battery, pack, effective board and battery */
    const uint8_t cases[][6] = {
        {1,0,0,0,0,0}, {1,1,0,0,1,0}, {1,0,2,1,0,2}, {1,2,1,2,2,2},
        {1,3,3,0,3,3}, {0,2,2,1,0,1}
    };
    for (unsigned i=0; i<sizeof cases/sizeof *cases; ++i) {
        const uint8_t *v = cases[i];
        const uint8_t events[5] = {0,0,v[2],0,v[1]};
        uint8_t out[16], after[5];
        check(uc_mem_write(cpu, 0x01c66078, v[0] ? &ui : &zero, 4));
        check(uc_mem_write(cpu, 0x01cc5da6, events, sizeof events));
        check(uc_mem_write(cpu, 0x01c5f13d, v+3, 1));
        call(addr(pro_telem_read_fw_power_thermal), SYS_RAM, 0, 0, 0);
        check(uc_mem_read(cpu, SYS_RAM, out, sizeof out));
        check(uc_mem_read(cpu, 0x01cc5da6, after, sizeof after));
        assert(!memcmp(after, events, sizeof events));
        assert(out[6]==v[4] && out[7]==v[5] && out[12]==0);
    }
    check(uc_mem_write(cpu, 0x01a45f60, &zero, 4));
    check(uc_mem_write(cpu, 0x01c5f13d, &zero, 1));
    const uint8_t clear[5] = {0};
    check(uc_mem_write(cpu, 0x01cc5da6, clear, sizeof clear));
    check(uc_mem_write(cpu, legacy + 0x6a7, clear, 1));
    check(uc_mem_write(cpu, legacy + 0x6b1, clear, 1));
    puts("HUD battery and board event routing, pack fallback and legacy flag isolation passed");
}

static void system_display(void) {
    /* Index, rate, clock row and spare byte, for the indexes this uses. */
    uint8_t rows[52] = {0};
    memcpy(rows + 4, (uint8_t[]){1, 1, 1, 1}, 4);
    memcpy(rows + 8, (uint8_t[]){2, 2, 2, 2}, 4);
    memcpy(rows + 44, (uint8_t[]){11, 10, 11, 12}, 4);
    check(uc_mem_write(cpu, SYS_RAM, rows, sizeof rows));
    /* mode, screen, stock's index, result */
    static const uint8_t rate[][4] = {
        {0,0xaa,2,2}, {1,0xaa,2,11}, {2,0xaa,2,1}, {3,0xaa,2,2}, {1,0x84,1,11}, {2,0x9c,11,1},
        {1,0x85,3,3}, {2,0x9d,4,4}, {1,0xaa,3,3}, {1,0xab,2,2}, {2,0,11,11}, {1,0xaa,10,10}
    };
    for (unsigned i = 0; i < sizeof rate / sizeof *rate; ++i)
        assert(call(addr(pro_lcd_rate_index), rate[i][0], rate[i][1], rate[i][2], SYS_RAM) == rate[i][3]);
    for (unsigned bank = 0; bank < 2; ++bank) {
        for (unsigned profile = 0; profile < 6; ++profile) {
            /* A made-up table with stock's segment widths. */
            uint32_t table[18] = {bank ? 0x66665555 : 0x44556677, bank ? 0x66 : 0x44};
            uint16_t knots[32];
            for (unsigned k = 0; k < 32; ++k) knots[k] = k * 33;
            memcpy(table+2, knots, sizeof knots);
            check(uc_mem_write(cpu, SYS_RAM+256, table, sizeof table));
            call(addr(pro_color_build_lut_bank), SYS_RAM+256, profile, bank, SYS_RAM);
            assert(read_word(SYS_RAM) == table[0] && read_word(SYS_RAM+4) == table[1]);
            check(uc_mem_read(cpu, SYS_RAM+8, knots, sizeof knots));
            assert(!memcmp(knots, table+2, sizeof knots) == !profile);
            for (unsigned k = 1; k < 32; ++k)
                assert(knots[k] >= knots[k-1] && knots[k] <= 1023);
            assert(knots[31] > knots[0]);
        }
    }
    /* A tap on the printed BACK is BACK on a page of rows, and nothing where only the keys work. */
    for (unsigned page = 0; page <= 1; ++page) {
        uint32_t ctx[] = {1, 0, page, 1, 0x1d, 0, 0, 8, 8, 8, 0, 6, 4, 1, SYS_RAM+192, 0};
        uint32_t touch[8] = {0}, event[] = {123, 834, 740, 0, 0, 0}, args[] = {0, 0}, rows[2] = {0};
        check(uc_mem_write(cpu, SYS_RAM, touch, sizeof touch));
        check(uc_mem_write(cpu, SYS_RAM+64, ctx, sizeof ctx));
        check(uc_mem_write(cpu, SYS_RAM+128, event, sizeof event));
        check(uc_mem_write(cpu, SYS_RAM+192, rows, sizeof rows));
        check(uc_mem_write(cpu, SYS_SP, args, sizeof args));
        assert(call(addr(gfx_pro_touch_ui_dispatch_event), SYS_RAM, 0xb00f, SYS_RAM+128, SYS_RAM+64) == (page ? 9 : 0));
    }
    puts("L40 LCD 60/59.94 Hz choice, six LUT profiles and touch routing passed");

    uint32_t meta[] = {0x10001, 4000u << 16, 3000};
    uint32_t viewport[] = {1000, 750, 1024, 0, 0, 1000, 750, 0, 0, 0, 0, 1};
    uint32_t rect[] = {2400, 1800, SYS_RAM+128};
    check(uc_mem_write(cpu, SYS_RAM, meta, sizeof meta));
    check(uc_mem_write(cpu, SYS_RAM+32, viewport, sizeof viewport));
    check(uc_mem_write(cpu, SYS_SP, rect, sizeof rect));
    assert(call(addr(gfx_pro_play_project_rect), SYS_RAM, SYS_RAM+32, 1600, 1200));
    assert(read_word(SYS_RAM+128) == 400 && read_word(SYS_RAM+132) == 300);
    rect[0] = 5000;
    check(uc_mem_write(cpu, SYS_SP, rect, sizeof rect));
    assert(!call(addr(gfx_pro_play_project_rect), SYS_RAM, SYS_RAM+32, 4100, 1200));
    puts("L42 playback focus box projection and clipping passed");

    uint32_t last = 0x80000000u - 320*240*4;
    assert(call(addr(gfx_pro_valid_osd_fb_span), last, 320, 320, 240));
    assert(!call(addr(gfx_pro_valid_osd_fb_span), last+4, 320, 320, 240));
    assert(!call(addr(gfx_pro_valid_osd_fb_span), last, 319, 320, 240));
    assert(!call(addr(gfx_pro_valid_osd_fb_span), SYS_RAM, 320, 320, 240));
    puts("L43 OSD memory guard boundaries passed");
}

static void system_turbo(void) {
    enum { src = SYS_RAM+128, dst = SYS_RAM+2048 };
    uint32_t desc[] = {src, dst, 18, 2, 20, 127};
    uint32_t pixel[20];
    for (unsigned i = 0; i < 20; i++) pixel[i] = 0x8080ff00;
    check(uc_mem_write(cpu, SYS_RAM, desc, sizeof desc));
    check(uc_mem_write(cpu, src, pixel, sizeof pixel));
    assert(call(addr(gfx_turbo_memset), dst, 0x55, 160, 0) == dst);
    assert(!call(addr(gfx_turbo_yycbcr422_to_abgr8888), SYS_RAM, 0, 0, 0));
    assert(call(addr(gfx_turbo_memcpy), src, dst, 145, 0) == src);
    for (unsigned i = 0; i < 36; ++i)
        assert(read_word(src + 4*i) == (i%2 ? 0xffffff7f : 127));
    assert((read_word(src+144) & 255) == 0x55);
    puts("L44 memset, memcpy and YUV422 to ABGR with row padding passed");

    int32_t fft[64] = {1024};
    check(uc_mem_write(cpu, src, fft, sizeof fft));
    call(addr(gfx_chase_fft1d_32_neon), src, 1, 32, 0);
    for (unsigned i = 0; i < 64; ++i)
        assert(read_word(src + i*4) == (i%2 ? 0 : 1024));
    puts("L45 AF chase 32-point impulse FFT passed");

    uint32_t params[] = {src, dst, 0, 1024, 64, 512, 1, 0, 0, 511, 0, 0, 0, 0, 0, 1};
    uint8_t mask[64] = {0x80, [31]=1, [63]=1};
    uint16_t raw[512] = {0};
    check(uc_mem_write(cpu, SYS_RAM, params, sizeof params));
    check(uc_mem_write(cpu, src, raw, sizeof raw));
    check(uc_mem_write(cpu, dst, mask, sizeof mask));
    assert(call(addr(gfx_pro_cpukiz_scan_neon), SYS_RAM, 0, 0, 0) == 3);
    check(uc_mem_read(cpu, src, raw, sizeof raw));
    for (unsigned i = 0; i < 512; i++)
        assert(raw[i] == (i == 0 || i == 255 || i == 511 ? 65535 : 0));
    puts("L46 CPUKIZ 512-pixel MSB-first defect marking passed");

    const uint64_t nums[] = {0, 1, UINT32_MAX, UINT64_C(1)<<32, UINT64_MAX};
    const uint64_t dens[] = {1, 7, 65537, UINT32_MAX, UINT64_C(0x812345678)};
    for (unsigned i = 0; i < 5; ++i) {
        for (unsigned j = 0; j < 5; ++j) {
            uint64_t n = nums[i], d = dens[j];
            uint32_t lo = call(addr(gfx_pro_aeabi_uldivmod_turbo), n, n>>32, d, d>>32);
            uint32_t hi, rl, rh;
            check(uc_reg_read(cpu, UC_ARM_REG_R1, &hi));
            check(uc_reg_read(cpu, UC_ARM_REG_R2, &rl));
            check(uc_reg_read(cpu, UC_ARM_REG_R3, &rh));
            assert(((uint64_t)hi<<32 | lo) == n/d);
            assert(((uint64_t)rh<<32 | rl) == n%d);
        }
    }
    /* Stock fractional EV lookup has entry 0 = 0 for powers of two. */
    assert(!(read_word(0x275aac4) & 255));
    assert(call(addr(gfx_pro_ev_log2_u32_0238fac4), 0, src, 0, 0) == 132);
    for (unsigned i = 0; i < 32; ++i) {
        assert(!call(addr(gfx_pro_ev_log2_u32_0238fac4), 1u << i, src, 0, 0));
        assert((read_word(src) & 65535) == i*100);
    }
    puts("L47 EV powers of two, 64-bit quotient and remainder passed");
}

static void system_shutter_flags(void) {
    uint32_t before[] = {0x87654321, 0xaabbeeff, 5};
    check(uc_mem_write(cpu, SYS_RAM, before, sizeof before));
    for (unsigned i = 0; i <= 96; ++i) {
        uint32_t after[3];
        memcpy(after, before, sizeof before);
        if (i < 96) after[i/32] ^= 1u << (i%32);
        check(uc_mem_write(cpu, SYS_RAM+16, after, sizeof after));
        assert(call(addr(gfx_pro_shutter_flags_equal), SYS_RAM, SYS_RAM+16, 67, 0) == (i >= 67));
    }
    puts("Recording planner comparison passed for 67 flags and 29 padding bits");
}

#if __has_include("font_widths.generated.h")
typedef uint8_t u8;
#include "font_widths.generated.h"
#endif
static void system_ui(void) {
    uint32_t rgba[] = {128, 192, 255, 255};
    uint32_t pixels[36*36];
    for (unsigned i = 0; i < 17; ++i) {
        check(uc_mem_write(cpu, SYS_SP, rgba, sizeof rgba));
        assert(call(addr(gfx_pro_raster_icon_abgr), 0xff000cd9+i, SYS_RAM, 36, 36));
        check(uc_mem_read(cpu, SYS_RAM, pixels, sizeof pixels));
        unsigned ink = 0;
        for (unsigned j = 0; j < 36*36; ++j) {
            if (!pixels[j]) continue;
            assert((pixels[j] >> 8) == 0x80c0ff);
            ink++;
        }
        assert(ink && ink < 36*36);
    }
    check(uc_mem_write(cpu, SYS_RAM, "ND", 3));
    assert(call(addr(gfx_pro_hook_ascii_to_u16), SYS_RAM, SYS_RAM+32, 0, 0) == 2);
    assert(read_word(SYS_RAM+32) == 0xe144e14e && !(read_word(SYS_RAM+36) & 65535));
    check(uc_mem_write(cpu, 0x860000, "REALA ACE", 10));
    assert(call(addr(gfx_pro_hook_measure_text), 0x860000, SYS_RAM, 0, 0));
    /* The build read these widths from the firmware. Without them each letter counts 20. */
    unsigned width = 9u * 20u;
#if __has_include("font_widths.generated.h")
    width = 0;
    for (const char *c = "REALA ACE"; *c; ++c) width += font_widths[*c - 32];
#endif
    assert(read_word(SYS_RAM) == (48u << 16 | width));
    assert(call(addr(gfx_pro_hook_ascii_to_u16), 0x860000, SYS_RAM+32, 0, 0) == 9);
    assert(read_word(SYS_RAM+32) == ('E' << 16 | 'R'));
    load_image("gfx100s_pro_icon_descs.bin", 0x899c00);
    for (unsigned i = 0; i < 23; ++i) {
        uint32_t id = 0xff000f85 + i;
        uint32_t w = i < 13 ? 80 : i < 17 ? 36 : i < 21 ? 150 : 66;
        uint32_t h = i < 13 ? 48 : i < 17 ? 36 : i < 21 ? 42 : 32;
        assert(call(addr(gfx_pro_hook_icon_width), id, 0, 0, 0) == w);
        assert(call(addr(gfx_pro_hook_icon_height), id, 0, 0, 0) == h);
        assert(!call(addr(gfx_pro_hook_icon_kind), id, 0, 0, 0));
        uint32_t desc = call(addr(gfx_pro_hook_icon_desc), id, 0, 0, 0);
        assert(desc == 0x899c00 + 8*(30+i) && read_word(desc+4) == id);
        uint32_t req[24] = {0}, scratch = SYS_RAM+128;
        req[3] = desc; /* Exercise descriptor-only calls and zero geometry. */
        check(uc_mem_write(cpu, SYS_RAM, req, sizeof req));
        assert(call(addr(gfx_pro_custom_icon_raster), SYS_RAM, scratch, 0, 0) == scratch);
        assert(read_word(SYS_RAM+32) == (w | h << 16));
        assert(read_word(SYS_RAM+36) == (w | w << 16));
        assert((read_word(SYS_RAM+40) & 65535) == h);
    }
    puts("L57 stock glyphs, text metrics, 17 DRIVE rasters and 23 extended icons passed");

    uint32_t active = 0x1cc0028, saved = read_word(active), fn1 = 1;
    uint32_t old_fn = value(47), old_glass = value(35), old_star = value(36);
    check(uc_mem_write(cpu, active, &fn1, 1));
    commit(0x7f8, 0);
    commit(0x7f9, 0);
    commit(0x804, 2);
    assert(!call(addr(gfx_pro_tramp_fn_dispatch), 0, 0, 0, 0));
    assert(value(35) == 1 && !value(36));
    assert(call(addr(gfx_pro_hook_theme_palette), 38, 0, 0, 0) == 18);
    commit(0x804, 3);
    assert(!call(addr(gfx_pro_tramp_fn_dispatch), 0, 0, 0, 0));
    assert(value(35) == 1 && value(36) == 1);
    assert(call(addr(gfx_pro_hook_theme_palette), 61, 0, 0, 0) == 110);
    assert(!call(addr(gfx_pro_tramp_fn_dispatch), 0, 0, 0, 0));
    assert(value(35) == 1 && !value(36));
    commit(0x804, old_fn);
    commit(0x7f8, old_glass);
    commit(0x7f9, old_star);
    check(uc_mem_write(cpu, active, &saved, 1));
    puts("L41 Glass and Starlight palette selection passed");
    puts("L65 Fn1 theme toggles passed");

    /* Hidden menu definitions only. No bulb release or focus drive in these slots. */
    for (unsigned id = 13; id <= 16; id += 3) {
        unsigned count = id == 13 ? 8 : 7;
        for (unsigned i = 0; i <= count; ++i) {
            assert(call(addr(gfx_pro_hook_menu_pred), 0x7d5+id, i, SYS_RAM, 0));
            assert(read_word(SYS_RAM) == (i == count ? 3 : 0));
        }
    }
    puts("L68 Bulb hidden menu option bounds passed");
    puts("L74 Snap hidden menu option bounds passed");
}

static void test_system(void) {
#if UC_API_MAJOR > 2 || UC_API_MINOR >= 1
    /* Model normal DDR. With the MMU off, the fujimod Unicorn fork correctly
     * rejects unaligned halfword reads in the packed EEPROM timing tables. */
    uc_arm_cp_reg control = {.cp = 15, .crn = 1};
    check(uc_reg_read(cpu, UC_ARM_REG_CP_REG, &control));
    uint64_t saved = control.val;
    control.val |= 1;
    check(uc_ctl_tlb_mode(cpu, UC_TLB_VIRTUAL));
    check(uc_reg_write(cpu, UC_ARM_REG_CP_REG, &control));
#endif
    system_thermal();
    system_display();
    system_turbo();
    system_shutter_flags();
    system_ui();
#if UC_API_MAJOR > 2 || UC_API_MINOR >= 1
    control.val = saved;
    check(uc_reg_write(cpu, UC_ARM_REG_CP_REG, &control));
    check(uc_ctl_tlb_mode(cpu, UC_TLB_CPU));
#endif
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Stock movie descriptor, atom setup, duration arithmetic and sensor selectors.
 * All contexts are private to Unicorn. No sensor I/O, recording or completion. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "pro_format_hooks.h"
#include "pro_native_menus.h"
#include "pro_gate_table.h"

enum {
    CTX = 0x400000, CFG = 0x410000, REC = 0x420000, ATOMS = 0x440000,
    SENSOR = 0x450000, RECT = 0x451000, FRAMES = 0x460000, SIZES = 0x461000,
    OFFSETS = 0x462000, KEYS = 0x463000, TC_OFFSETS = 0x464000, EE = 0x500000,
    ROWS = 0x28dc99c, END = 0x4ff0000
};

static uc_engine *cpu;
#define check(expr) assert((expr) == UC_ERR_OK)

/* Only the isolated row preparation uses the host copy of pro_format_hooks.c. */
uint32_t gfx_pro_native_menus_get_val(uint32_t id) { (void)id; return 0; }
uint32_t gfx_pro_native_menus_get_jpeg_hdr(void) { return 0; }

static void load(const char *file, uint32_t address, uint32_t size) {
    FILE *fp = fopen(file, "rb");
    assert(fp);
    static uint8_t buffer[512 * 1024];
    assert(size <= sizeof buffer);
    if (size) {
        assert(!fseek(fp, address, SEEK_SET));
        assert(fread(buffer, 1, size, fp) == size);
    } else {
        size = fread(buffer, 1, sizeof buffer, fp);
        assert(size && fgetc(fp) == EOF && !ferror(fp));
    }
    fclose(fp);
    check(uc_mem_write(cpu, address, buffer, size));
}

static uint32_t word(uint32_t address) {
    uint32_t value;
    check(uc_mem_read(cpu, address, &value, 4));
    return value;
}

static void put(uint32_t address, uint32_t value) {
    check(uc_mem_write(cpu, address, &value, 4));
}

static void byte(uint32_t address, uint8_t value) {
    check(uc_mem_write(cpu, address, &value, 1));
}

static uint32_t run(uint32_t entry, uint32_t end, uint32_t a, uint32_t b, uint32_t c) {
    uint32_t sp = END - 65536, pc;
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_write(cpu, UC_ARM_REG_LR, &end));
    check(uc_reg_write(cpu, UC_ARM_REG_R0, &a));
    check(uc_reg_write(cpu, UC_ARM_REG_R1, &b));
    check(uc_reg_write(cpu, UC_ARM_REG_R2, &c));
    uc_err result = uc_emu_start(cpu, entry, end, 0, 500000);
    check(uc_reg_read(cpu, UC_ARM_REG_PC, &pc));
    if (result != UC_ERR_OK || pc != end)
        fprintf(stderr, "ARM %08x stopped at %08x (%s)\n", entry, pc, uc_strerror(result));
    check(result);
    assert(pc == end);
    check(uc_reg_read(cpu, UC_ARM_REG_R0, &a));
    return a;
}

static uint32_t call(uint32_t entry, uint32_t a, uint32_t b) {
    return run(entry, END, a, b, 0);
}

typedef struct {
    uint32_t req, slot, kind, input_w, input_h, active_w, active_h;
    uint32_t w, h, fps100, q16, movie, video, tc, delta, samples, indexed, duration;
} Trace;

static void configure(uint32_t row) {
    /* The two ROM lookups read aspect and FPS from different context fields. */
    byte(CFG + 0xa8d, word(row));
    byte(CTX + 0xc8c0, word(row + 1));
    byte(CTX + 0xc8c1, word(row + 2));
    byte(CTX + 0xc8c2, 1); /* HEVC */
    byte(CTX + 0x8da, word(row + 2));
    byte(CTX + 0x8e2, word(row + 3));
    byte(CTX + 0x8e3, word(row + 3));
    byte(CTX + 0xcdc, word(row + 4));
}

static Trace replay(uint32_t row, uint32_t request) {
    Trace t = {0};
    configure(row);
    call(0x233d554, CTX, 0);
    t.w = word(CFG + 0xa94) & 65535;
    t.h = word(CFG + 0xa96) & 65535;
    t.fps100 = word(CFG + 0xa98) & 65535;
    uint32_t ctx = CTX;
    check(uc_reg_write(cpu, UC_ARM_REG_R4, &ctx));
    run(0x233b3c0, 0x233b4a0, 0, 0, 0);
    t.q16 = word(0x2a4482c);
    /* Initialise through tmcd. Give the stock video chunk writer 60 possible
     * descriptors. It chooses its own count from the independent selector. */
    run(0x233e4e8, 0x233f8b0, CTX, 0, 0);
    put(ATOMS + 0x3d20, 0);
    for (unsigned i = 0; i < 60; ++i) {
        put(FRAMES + 0xf4 + 12 * i, i);
        put(FRAMES + 0xf8 + 12 * i, 4096 + i);
        byte(FRAMES + 0xfc + 12 * i, i % 12 != 0);
        put(SIZES + 4 * i, 0);
    }
    call(0x233fafc, CTX, 0); /* timecode samples */
    call(0x233fe1c, CTX, 0); /* video sample sizes and offsets */
    run(0x2340198, 0x2340260, CTX, 0, 0); /* durations and stts counts */
    assert(word(ATOMS + 0xf60) == 1 && word(ATOMS + 0x3c30) == 1);
    t.indexed = word(ATOMS + 0xf4c);
    assert(t.indexed == word(ATOMS + 0xf08) && t.indexed == word(ATOMS + 0x3c1c));
    assert(t.indexed == word(ATOMS + 0x3bd8));
    for (unsigned i = 0; i < 60; ++i)
        assert(word(SIZES + 4 * i) == (i < t.indexed ? __builtin_bswap32(4096 + i) : 0));
    assert((word(ATOMS + 0xec) & 65535) == t.w && (word(ATOMS + 0xf0) & 65535) == t.h);
    assert(word(ATOMS + 0x23c) == 0x31637668); /* hvc1 */
    assert(word(ATOMS + 0x258) == (t.w | (t.h << 16)));
    t.movie = word(ATOMS + 0x34);
    t.video = word(ATOMS + 0x14c);
    t.tc = word(ATOMS + 0x2e1c);
    t.delta = word(ATOMS + 0xf0c);
    t.samples = word(ATOMS + 0xf24);
    t.duration = word(ATOMS + 0x150);
    /* Stop before the first sensor operation, then run the stock table readers. */
    byte(SENSOR + 9, request);
    run(0x2509964, 0x2509968, SENSOR, 0, 0);
    t.req = word(SENSOR + 9) & 255;
    t.kind = call(0x23991c8, t.req, 0);
    t.slot = call(0x25097c0, t.req, 0) / (PRO_FMT_IMX461_SLOT_BYTES / 4);
    call(0x2398e44, t.req, RECT);
    t.input_w = word(RECT + 12);
    t.input_h = word(RECT + 8);
    run(0x239a17c, END, t.req, 0, RECT);
    t.active_w = word(RECT + 12);
    t.active_h = word(RECT + 8);
    return t;
}

static void report(const char *name, Trace t) {
    printf("%s req=%u S%02u class=%u input=%ux%u active=%ux%u -> %ux%u "
           "fps_x100=%u clocks=%u/%u/%u chunk=%u indexed=%u delta=%u duration=%u\n",
           name, t.req, t.slot, t.kind, t.input_w, t.input_h, t.active_w, t.active_h,
           t.w, t.h, t.fps100, t.movie, t.video, t.tc, t.samples, t.indexed, t.delta, t.duration);
}

static void check_sources(void) {
    unsigned movies = 0;
    for (unsigned id = 0; id < 209; ++id) {
        uint32_t kind = call(0x23991c8, id, 0);
        assert((kind == 3) == (id >= 91 && id <= 121));
        if (kind != 3) continue;
        ++movies;
        call(0x2398e44, id, RECT);
        assert(word(RECT + 12) == 11776);
        unsigned geometry = word(0x28de98c + 12 * id + 1) & 255;
        assert(geometry < 32);
        assert(word(0x275b60c + 58 * geometry + 0x24) == (16 | (9 << 16)));
    }
    assert(movies == 31);
    const unsigned candidates[][5] = {
        {161, 8, 2, 3882, 2912}, {140, 16, 2, 1553, 583}, {204, 18, 5, 3882, 582}
    };
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned *p = candidates[i];
        assert(call(0x25097c0, p[0], 0) == p[1] * (PRO_FMT_IMX461_SLOT_BYTES / 4));
        assert(call(0x23991c8, p[0], 0) == p[2]);
        call(0x2398e44, p[0], RECT);
        assert(word(RECT + 12) == 3968);
        run(0x239a17c, END, p[0], 0, RECT);
        assert(word(RECT + 12) == p[3] && word(RECT + 8) == p[4]);
    }
    puts("31 stock movie sources and three proposed replacement windows verified");
}

static void check_rows(void) {
    for (unsigned i = 0; i < 90; ++i) {
        uint32_t row = ROWS + 64 * i;
        configure(row);
        assert(call(0x233d6f0, CTX, 0) == row);
        uint8_t bytes[64];
        check(uc_mem_read(cpu, row, bytes, sizeof bytes));
        assert(bytes[3] >= 1 && bytes[3] <= 6);
        ProFmtMovRow64 out;
        for (unsigned mode = 1; mode <= 2; ++mode) {
            assert(pro_format_movie_prepare_row(&out, bytes, mode, 0) ==
                   (!bytes[0] && bytes[1] == 8 && bytes[2] == 2 && bytes[3] <= 4));
            assert(pro_format_movie_prepare_row(&out, bytes, 0, mode) ==
                   (!bytes[0] && bytes[1] == 7 && bytes[2] == 2));
        }
    }
    assert((word(ROWS + 90 * 64) & 255) == 255);
}

static void check_candidate(unsigned mode) {
    /* Substitute a scratch row in the private guest copy, with all live
     * overrides OFF. This tests why two corrected clocks still cannot arm HFR. */
    uint32_t row = ROWS + 64 * 56, fps = mode == 1 ? 75 : 120;
    ProFmtMovRow64 original, candidate;
    check(uc_mem_read(cpu, row, &original, sizeof original));
    assert(pro_format_movie_prepare_row(&candidate, original.raw, 0, mode));
    check(uc_mem_write(cpu, row, &candidate, sizeof candidate));
    Trace t = replay(row, 111);
    check(uc_mem_write(cpu, row, &original, sizeof original));
    assert(t.video == fps * 1000 && t.movie == t.video && t.tc == t.video);
    assert(t.delta == 1000 && t.samples == fps);
    assert(t.q16 == 0x17fae1 && t.indexed == 24 && t.duration == fps * 1001);
    printf("Isolated %u fps row clocks agree at %u, indexed=%u, duration=%u\n",
           fps, t.video, t.indexed, t.duration);
}

static void check_buffers(unsigned mode) {
    const uint32_t diag = PRO_FMT_MOV_BUFFER_DIAG_ADDR;
    uint32_t flags = mode ? PRO_FMT_MOV_BUF_RAW | PRO_FMT_MOV_BUF_CROP : 0;
    if (mode == 1) flags |= PRO_FMT_MOV_BUF_OUTPUT;
    assert(word(diag) == flags);
    assert(word(diag + 4) == (mode ? 4612224u : 0u));
    assert(!word(diag + 8));
    assert(word(diag + 12) == (mode == 1 ? 7925760u : 0u));
}

static void test_movie(uint32_t commit, int legacy) {
    uint8_t before[90 * 64], after[90 * 64];
    /* A 4:3 size stores UHD first and reads the rate stock remembers. The menu isn't running here, so both do nothing.
     * replay_movie_choice.py has stock's own. */
    const uint32_t nothing[] = {0xe3a00000, 0xe12fff1e};
    check(uc_mem_write(cpu, 0x0215debc, nothing, sizeof nothing));
    check(uc_mem_write(cpu, 0x01021470, nothing, sizeof nothing));
    check(uc_mem_read(cpu, ROWS, before, sizeof before));
    for (unsigned i = 0; i < 4; i++) {
        unsigned og = i < 2, mode = i % 2, open = ROWS_OPEN >> !mode & 1; /* 0x20 is 3840 x 2880, 0x21 2880 x 2160 */
        uint32_t row = ROWS + 64 * (og ? 29 : 56), request = og ? 91 : 111;
        uint32_t tail = og ? PRO_FMT_TAIL_MOV_PIX_MODE_ADDR : PRO_FMT_TAIL_MOV_FPS_MODE_ADDR;
        uint32_t group = og ? 0x406 : 0x408;
        Trace stock = replay(row, request);
        if (!mode) report("stock", stock);
        assert(stock.req == request && stock.kind == 3 && stock.input_w == 11776);
        assert(stock.w == (og ? 3840u : 1920u) && stock.h == (og ? 2160u : 1080u));
        assert(stock.fps100 == (og ? 2997u : 2397u));
        assert(stock.movie == stock.video && stock.video == stock.tc);
        assert(stock.duration == stock.samples * stock.delta && stock.indexed == stock.samples);
        assert(stock.samples == (og ? 30u : 24u) && stock.delta == 1001);
        /* UHD already on, not in movie mode, at a rate the row has, stored as list value + 1. */
        put(0x1c97eb8 + 0x6c, i ? (PRO_GATE_43_LAST+1u) << 16 | 8u : 0x00010008);
        assert(call(commit, group, 32 + mode) == (og && !legacy && open ? 2 : 1));
        if (!legacy) {
            /* The 4:3 sizes commit stock UHD and change no row here, or are refused while they are closed. The fast rates
             * stay refused outside Full HD. replay_movie.py checks the tables. */
            assert((word(tail) & 255) == (og && open ? 32 + mode : 0));
            assert(!word(PRO_FMT_MOV_DIAG_ADDR)); /* refused in the menu, before the format check */
            check_buffers(0);
            byte(tail, 32 + mode); /* Stale selection from the older A/B slot. */
        }
        Trace selected = replay(row, request);
        const char *names[] = {"3840x2880", "2880x2160", "1080p75", "720p120"};
        report(names[i], selected);
        if (legacy) {
            assert(selected.req == (og ? 161 : mode ? 204 : 140));
            assert(selected.kind == (i == 3 ? 5u : 2u) && selected.input_w == 3968);
            if (og) {
                assert(selected.w == (mode ? 2880u : 3840u));
                assert(selected.h == (mode ? 2160u : 2880u));
                assert(selected.active_w == 3882 && selected.active_h == 2912);
            } else {
                unsigned fps = mode ? 120 : 75;
                assert(selected.active_h < selected.h);
                assert(selected.q16 == fps << 16 && selected.fps100 == fps * 100);
                assert(selected.video == 24000 && selected.movie == fps * 1000);
                assert(selected.tc == selected.movie && selected.samples == fps);
                assert(selected.indexed == 24 && selected.delta == 1000);
                assert(selected.duration == fps * 1001);
            }
        } else {
            assert(!memcmp(&selected, &stock, sizeof stock));
            ProFmtMovieDiagnostics diag;
            check(uc_mem_read(cpu, PRO_FMT_MOV_DIAG_ADDR, &diag, sizeof diag));
            if (og) {
                assert(!diag.last_rejection && !diag.fallback_calls);
                call(commit, group, 0);
                assert(!(word(tail) & 255));
                check_rows();
                continue;
            }
            uint32_t og_mode = 0, hf_mode = mode + 1;
            /* The guest refuses 75p until its sensor table is loaded. */
            unsigned reason = hf_mode == 1 ? PRO_FMT_MOV_REJECT_MODE :
                pro_format_movie_reject_reason(og_mode, hf_mode);
            assert(diag.last_rejection == (og_mode | (hf_mode << 8) | (reason << 16)));
            check_buffers(0);
            assert(diag.fallback_calls && diag.sensor_request == stock.req);
            assert(diag.encoder_wh == (stock.w | (stock.h << 16)));
            assert(diag.encoder_fps100 == stock.fps100 && diag.mve_fps_q16 == stock.q16);
            assert(diag.row_selectors == word(row));
            assert(diag.recorder_selectors == ((word(row + 3) & 255) * 257));
            assert(diag.movie_clock == stock.movie && diag.video_clock == stock.video);
            assert(diag.sample_delta == stock.delta && diag.samples_per_chunk == stock.samples);
            assert(diag.audio_samples_per_chunk == 48048);
            /* Complete 2.13 guest record for the optional HIL status decoder. */
            printf("Movie diagnostics ");
            for (size_t j = 0; j < sizeof diag; ++j)
                printf("%02x", ((const unsigned char *)&diag)[j]);
            putchar('\n');
            check_rows();
        }
        call(commit, group, 0);
        assert(!(word(tail) & 255));
        check(uc_mem_read(cpu, ROWS, after, sizeof after));
        assert(!memcmp(before, after, sizeof before));
    }
    if (!legacy) {
        puts("All 90 stock rows preserved for each of four stale selections");
        check_candidate(1);
        check_candidate(2);
    }
}

/* Exercise the actual 0x40b commit, 24-bit mirror lookup, target, Q16 and
 * peak-cap writes. The high-speed rows also have a separate rate selector. */
static void test_bitrate(uint32_t commit) {
    static const uint8_t lut[24] = {
        0, 0x10, 6, 0, 8, 3, 0, 0x84, 1, 0, 0xc2, 0,
        0, 0x40, 6, 0, 0x20, 3, 0, 0x90, 1, 0, 0xc8, 0
    };
    static const uint32_t bps[] = {0, 500000000, 600000000, 720000000, 50000000, 75000000};
    static const uint32_t cap4k[] = {70000000, 70000000, 75000000, 90000000, 6250000, 9375000};
    static const uint32_t capfhd[] = {13333333, 35000000, 45000000, 60000000, 6250000, 9375000};
    static const uint32_t q16[] = {0, 0x17fae1, 0x180000, 0x190000, 0x1df851, 0x320000, 0x3bf0a3};
    uint8_t bytes[sizeof lut];
    check(uc_mem_write(cpu, EE + PRO_FMT_EE_BR_BASE, lut, sizeof lut));
    for (unsigned j = 0; j <= 90; j++) {
        unsigned scaled = j == 90, index = scaled ? 89 : j;
        uint32_t row = ROWS + 64 * index, ctx = CTX;
        uint8_t original[64], after[64];
        check(uc_mem_read(cpu, row, original, 64));
        uint32_t stock = word(EE + word(row + 8)) & 0xffffff;
        if (scaled) stock = stock * 60 / 24;
        stock <<= 10;
        for (unsigned k = 0; k <= 6; k++) {
            unsigned tier = k % 6, code = tier ? 31 + tier : 0;
            assert(!!call(commit, 0x40b, code) == !!tier);
            assert((word(PRO_FMT_TAIL_VID_BR_MODE_ADDR) & 255) == code);
            check(uc_mem_read(cpu, EE + PRO_FMT_EE_BR_BASE, bytes, sizeof bytes));
            assert(!memcmp(lut, bytes, sizeof lut));
            configure(row);
            byte(0x2d64ec0 + 0x6c, original[1]); /* the running size, as when this row records */
            if (scaled) byte(CTX + 0x8e2, 1); /* playback 24, capture 60 */
            call(0x233d554, CTX, 0);
            check(uc_reg_write(cpu, UC_ARM_REG_R4, &ctx));
            run(0x233b3c0, 0x233b4a0, 0, 0, 0);
            /* High speed keeps the stock rate, Full HD gets 500 Mb/s at most. */
            unsigned uhd = original[1] == 8;
            unsigned used = original[0] ? 0 : !uhd && (tier == 2 || tier == 3) ? 1 : tier;
            unsigned keep = !used;
            uint32_t target = keep ? stock : bps[used];
            unsigned capped = original[4] == (uhd ? 3 : 2);
            uint32_t cap = capped ? (uhd ? cap4k : capfhd)[used] : 0;
            run(0x233e4e8, 0x233f8b0, CTX, 0, 0);
            assert(word(ATOMS + 0x294) == 0x43637668); /* hvcC */
            uint32_t level = word(ATOMS + 0x2a8) & 255;
            if (j == 20 || j == 56 || j == 74 || scaled)
                printf("0x40b row=%u code=%u target=%u cap=%u hvcC_level=%u\n",
                       index, code, word(0x2a44834), word(0x2a4483c), level);
            assert(word(CFG + 0xa9c) == target && word(0x2a44834) == target);
            assert(word(0x2a44830) == (capped ? 3u : 1u) && word(0x2a4483c) == cap);
            assert(level == (keep ? original[0x3c] : 183));
            assert(word(0x2a4482c) == q16[original[3]]);
            check(uc_mem_read(cpu, row, after, 64));
            assert(!memcmp(original, after, 64));
        }
    }
    byte(0x2d64ec0 + 0x6c, 0);
    puts("90 HEVC rows plus scaled high speed × stock, five bitrate tiers, Full HD limit and stock restore passed");
}

/* Run after test_bitrate has restored the stock bitrate selection. The private
 * geometry lookup models the encoder input contract in trace_open_gate.c.
 * No guest sensor write or real encoder submission takes place here. */
static void test_gate_mux(void) {
    const uint32_t w = 0x175a530 + 4 * (8 * 8 + 2), h = w + 0x300;
    const uint32_t selectors[][4] = {
        /* Hundredths of fps, MVE Q16, chunk length, sample delta. */
        {2397, 0x17fae1, 24, 1001}, {2400, 0x180000, 24, 1000},
        {2500, 0x190000, 25, 1000}, {2997, 0x1df851, 30, 1001}
    };
    assert(word(w) == 3840 && word(h) == 2160);
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t row = ROWS + 64 * (20 + i * 3);
        Trace control = replay(row, 91);
        const uint32_t *s = selectors[i];
        assert(control.w == 3840 && control.h == 2160);
        assert(control.fps100 == s[0] && control.q16 == s[1]);
        assert(control.samples == s[2] && control.delta == s[3]);
        assert(control.movie == 1000 * s[2] && control.video == control.movie);
        assert(control.tc == control.video && control.duration == s[2] * s[3]);
        assert(control.indexed == control.samples);
        for (unsigned full = 0; full <= 1; ++full) {
            put(w, full ? 3840 : 2880);
            put(h, full ? 2880 : 2160);
            Trace gate = replay(row, 161);
            report("Guest 4:3 MOV", gate);
            assert(gate.req == 161 && gate.slot == 8 && gate.kind == 2);
            assert(gate.active_w == 3882 && gate.active_h == 2912);
            assert(gate.w == word(w) && gate.h == word(h));
            assert(gate.q16 == control.q16 && gate.fps100 == control.fps100);
            assert(gate.movie == control.movie && gate.video == control.video);
            assert(gate.tc == control.tc && gate.delta == control.delta);
            assert(gate.samples == control.samples && gate.indexed == control.indexed);
            assert(gate.duration == control.duration && word(CFG + 0xa9c) == 406847488);
            assert(word(0x2a44834) == 406847488 && word(0x2a4483c) == 70000000);
            /* DCI uses a separate lookup, including at the same recording rate. */
            Trace dci = replay(row - 18 * 64, 91);
            assert(dci.w == 4096 && dci.h == 2160 && dci.q16 == control.q16);
            put(w, 3840);
            put(h, 2160);
            Trace restored = replay(row, 91);
            assert(!memcmp(&restored, &control, sizeof control));
        }
    }
    puts("Guest 2880x2160 and 3840x2880 MOV rows: hvc1, dimensions, clocks, index, DCI isolation and UHD restore passed");
}


/* Stock's own code fills the encoder block and the header box, with our two branches in place. No profile, or one
 * that works on F-Log: stock's values for every recording class. The HLG profile: ours, except for stock HLG and the header of class 6 and of
 * unknown classes. Stock's parameter copy stays as it was. */
static void test_clip_tags(uint32_t state) {
    const uint32_t row = state + offsetof(ProNativeMenuState, values) + PRO_MENU_FLOG2_GAMUT;
    enum { BOX = 0x470000, ENCODER = 0x02a44824 };
    static const uint16_t stock[12] = {11,12,13, 21,22,23, 31,32,33, 41,42,43}; /* +8EB3, +8EB9, +8EBF, +8EC5 */
    static const uint8_t logs[7][3] = {{0},{0},{0},{0},{9,18,9},{0},{0}};
    static uint8_t before[0x9000], after[0x9000];
    check(uc_mem_write(cpu, EE + 0x8eb3, stock, sizeof stock));
    check(uc_mem_read(cpu, EE, before, sizeof before));
    for (unsigned log = 0; log <= 6; log++) {
        byte(row, (uint8_t)log);
        for (unsigned hlg = 0; hlg < 8; hlg++) for (unsigned code = 0; code < 12; code++) {
            const unsigned is_hlg = hlg == 7 || hlg == 2;
            const unsigned enc = code == 8 || code == 9 ? 0 : code == 7 ? 3 : 6;
            const unsigned head = code == 5 ? 6 : code >= 7 && code <= 9 ? enc : 9;
            uint32_t ctx = CTX;
            uint16_t box[3];
            byte(CTX + 0xc8c0, (uint8_t)code);
            byte(CTX + 0xcda, (uint8_t)hlg);
            for (unsigned i = 0; i < 3; i++) put(ENCODER + 0x24 + 4 * i, 0xffffffff);
            if (!is_hlg) {
                check(uc_reg_write(cpu, UC_ARM_REG_R4, &ctx));
                run(0x233b64c, 0x233b4f8, 0, 0, 0);
                for (unsigned i = 0; i < 3; i++)
                    assert(word(ENCODER + 0x24 + 4 * i) == (log == 4 ? logs[log][i] : stock[enc + i]));
            }
            call(0x233e3a8, CTX, BOX);
            check(uc_mem_read(cpu, BOX + 12, box, sizeof box));
            for (unsigned i = 0; i < 3; i++)
                assert(box[i] == (is_hlg ? (i == 1 ? 18 : 9) : log == 4 && head != 9 ? logs[log][i] : stock[head + i]));
        }
        check(uc_mem_read(cpu, EE, after, sizeof after));
        assert(!memcmp(before, after, sizeof before));
    }
    byte(row, 0);
    byte(CTX + 0xcda, 0);
    byte(CTX + 0xc8c0, 0);
    puts("Clip tags: stock's without a log curve, ours with the HLG one, parameter copy never written");
}

int main(int argc, char **argv) {
    assert(argc > 6 && (argc - 6) % 3 == 0);
    const char *ram = argv[1];
    int b = *argv[2] == 'b', legacy = atoi(argv[3]);
    setbuf(stdout, NULL);
    printf("Slot %s %s\n", argv[2], legacy ? "legacy reproduction" : "guard regression");
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
#if UC_API_MAJOR > 2 || UC_API_MINOR >= 1
    /* The stock lookup reads an unaligned halfword at row + 1 in normal DDR. */
    uc_arm_cp_reg control = {.cp = 15, .crn = 1};
    check(uc_reg_read(cpu, UC_ARM_REG_CP_REG, &control));
    control.val |= 1;
    check(uc_ctl_tlb_mode(cpu, UC_TLB_VIRTUAL));
    check(uc_reg_write(cpu, UC_ARM_REG_CP_REG, &control));
#endif
    load(ram, 0x40000, 0x20000);  /* with stock's "which task runs", asked by the shared cancel */
    load(ram, 0x1150000, 0x10000);
    load(ram, 0x1290000, 0x50000);
    load(ram, 0x1750000, 0x10000);
    load(ram, 0x2290000, 0x10000);
    load(ram, 0x2330000, 0x70000);
    load(ram, 0x2500000, 0x10000);
    load(ram, 0x2720000, 0x20000);
    load(ram, 0x2740000, 0x20000);
    load(ram, 0x2830000, 0x10000);
    load(ram, 0x28d0000, 0x10000);
    load(ram, 0x3c40000, 0x10000);
    load(b ? "gfx100s_pro_slot_b.bin" : "gfx100s_pro_slot_a.bin", b ? 0xf80000 : 0xe80000, 0);
    load("gfx100s_pro_trampolines.bin", 0x898000, 0);
    load("gfx100s_pro_dispatch_ab.bin", 0x899000, 0);
    put(0x898ff8, b ? 0x899400 : 0x899000);
    for (int i = 6; i < argc; i += 3) {
        uint32_t address = strtoul(argv[i], NULL, 0);
        assert(word(address) == strtoul(argv[i+1], NULL, 0));
        uint32_t target = strtoul(argv[i+2], NULL, 0);
        int32_t offset = (int32_t)(target - address - 8);
        assert(!(offset & 3) && !(target & 3));
        if (offset >= -33554432 && offset < 33554432) {
            put(address, 0xea000000 | ((offset >> 2) & 0xffffff));
        } else {                                        /* as patch.py: ldr pc, [pc, #-4] and the target */
            assert(word(address + 4));                  /* the second stock word is loaded too */
            for (int j = 6; j < argc; j += 3) assert(strtoul(argv[j], NULL, 0) != address + 4);
            put(address, 0xe51ff004);
            put(address + 4, target);
        }
    }
    put(PRO_FMT_EEPROM_PTR_ADDR, EE);
    put(CTX + 0x7670, CFG);
    put(CTX + 0x7674, REC);
    put(CTX + 0x7678, FRAMES);
    put(REC + 0x12534, SIZES);
    put(REC + 0x1253c, KEYS);
    put(REC + 0x12544, OFFSETS);
    put(REC + 0x125a4, TC_OFFSETS);
    put(REC + 0x125b8, ATOMS);
    check_sources();
    test_movie(strtoul(argv[4], NULL, 0), legacy);
    if (!legacy) {
        test_bitrate(strtoul(argv[4], NULL, 0));
        test_clip_tags(strtoul(argv[5], NULL, 0));
        test_gate_mux();
    }
    check(uc_close(cpu));
}

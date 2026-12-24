/* SPDX-License-Identifier: GPL-2.0-only
 * Optional, isolated payload regression. No stock code or hardware is loaded.
 * Run via tests/emulate_wiring.py with Unicorn 2. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "../payload/src/pro_gate_table.h"

static uc_engine *cpu;
#include "stock_store.h"
static const uint32_t buf = 0x400000;
static uint8_t image[512 * 1024];
static uint32_t slot, full_plane;
#define BANK_WORD 0x4e07000u                    /* the custom setting, then the count */
#define addr(name) (slot ? name##_b : name##_a)
#define check(expr) assert((expr) == UC_ERR_OK)

static void load_image(const char *file, uint32_t address) {
    FILE *in = fopen(file, "rb");
    assert(in);
    size_t size = fread(image, 1, sizeof(image), in);
    assert(size && fgetc(in) == EOF && !ferror(in));
    fclose(in);
    check(uc_mem_write(cpu, address, image, size));
}

static uint32_t read_word(uint32_t address) {
    uint32_t word;
    check(uc_mem_read(cpu, address, &word, sizeof(word)));
    return word;
}

/* No stock code is loaded here, only the stand-ins a test writes. A call to a place without one would run through zeros
 * until it meets any later stand-in, and come back as if nothing were missing. */
static uint32_t missing_at, missing_from;
static void missing(uc_engine *uc, uint64_t at, uint32_t size, void *user) {
    uint32_t word = 1;
    (void)size; (void)user;
    if (missing_at || uc_mem_read(uc, at, &word, 4) || word) return;
    missing_at = (uint32_t)at;
    check(uc_reg_read(uc, UC_ARM_REG_LR, &missing_from));
    check(uc_emu_stop(uc));
}

static uint32_t call(uint32_t pc, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t sp = 0x4fe0000, end = 0x4ff0000;
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_write(cpu, UC_ARM_REG_LR, &end));
    check(uc_reg_write(cpu, UC_ARM_REG_R0, &a));
    check(uc_reg_write(cpu, UC_ARM_REG_R1, &b));
    check(uc_reg_write(cpu, UC_ARM_REG_R2, &c));
    check(uc_reg_write(cpu, UC_ARM_REG_R3, &d));
    uint32_t start = pc;
    uc_err result = uc_emu_start(cpu, pc, end, full_plane ? 120000000 : 0, full_plane ? 0 : 8000000);
    check(uc_reg_read(cpu, UC_ARM_REG_PC, &pc));
    if (result != UC_ERR_OK || pc != end)
        fprintf(stderr, "ARM start %x halted at %x: %s\n", start, pc, uc_strerror(result));
    if (missing_at) fprintf(stderr, "ARM start %x: no stand-in for stock's %x, called before %x\n", start, missing_at, missing_from);
    assert(!missing_at);
    check(result);
    assert(pc == end);
    check(uc_reg_read(cpu, UC_ARM_REG_R0, &a));
    return a;
}

#define commit(group, v) call(addr(gfx_pro_hook_menu_commit), group, v, 0, 0)
#define value(id) call(addr(gfx_pro_native_menus_get_val), id, 0, 0, 0)
/* The older capture engine. No menu row arms it now. */
#define engine_nd(opt) assert(call(addr(gfx_pro_lnd_dgo_arm_live_nd), 1u << (opt), 0, 0, 0) == 1u << (opt))
#define engine_gnd(opt) assert(call(addr(gfx_pro_lnd_dgo_arm_live_gnd), opt, 0, 0, 0) == (opt))
#define engine_dgo() call(addr(gfx_pro_lnd_dgo_arm_sw_dgo), 1024, 0, 0, 0)
#define engine_off() call(addr(gfx_pro_lnd_dgo_disarm), 0, 0, 0, 0)
#define engine_on() (read_word(addr(g_pro_lnd_dgo_state) + 4) != 0)

static void lut(uint32_t live, uint16_t *out) {
    call(addr(gfx_pro_hwlut_live_film_sim_to_lut), buf + 128, live, buf + 4, buf + 5);
    assert((read_word(buf + 4) & 65535) == 4 * 256);
    assert(call(addr(gfx_pro_hwlut_live_get_ptr), buf, 4, 0, 0));
    check(uc_mem_read(cpu, read_word(buf), out, 32768));
}

/* The colour tags a clip would get now, for the encoder and for its header. Stock's parameter copy, where
 * stock keeps its own tags, must never change. */
static uint32_t clip_tags(uint32_t ee, const uint16_t original[9], uint16_t t[3]) {
    uint32_t words[3] = {0}, on;
    uint16_t copy[9], box[3];
    check(uc_mem_write(cpu, buf, words, sizeof words));
    on = call(addr(gfx_pro_clip_tags_encoder), buf, 0, 0, 0);
    check(uc_mem_read(cpu, buf, words, sizeof words));
    for (unsigned i = 0; i < 3; ++i) assert(words[i] < 256 && (on || !words[i])), t[i] = (uint16_t)words[i];
    for (uint32_t code = 0; code < 12; ++code) {
        const uint16_t none[3] = {0xffff, 0xffff, 0xffff};
        const uint32_t ours = on && code >= 5 && code <= 9 && code != 6;
        check(uc_mem_write(cpu, buf + 12, none, sizeof none));
        assert(call(addr(gfx_pro_clip_tags_header), buf, code, 0, 0) == ours);
        check(uc_mem_read(cpu, buf + 12, box, sizeof box));
        assert(!memcmp(box, ours ? t : none, sizeof box));
    }
    check(uc_mem_read(cpu, ee + 0x8eb3, copy, sizeof copy));
    assert(!memcmp(copy, original, sizeof copy));
    return on;
}

static uint32_t pred(uint32_t group, uint32_t v) {
    assert(call(addr(gfx_pro_hook_menu_pred), group, v, buf, 0));
    return read_word(buf);
}

/* These four rows borrow RAW buffers while shooting (HELD_FRAMES), or merge photos saved before (SERIES). Either may be
 * left out of a build, and MERGE and FOCUS STACK also on their own. */
static int saved_row(uint32_t row) {
#ifdef SERIES
    return row == 0 || row == 9 || row == 19 || row == 20;
#else
    (void)row;
    return 0;
#endif
}
#ifdef SERIES
enum { ND_CHOICES = 4, STACK_CHOICES = 4, TRAIL_CHOICES = 4 };      /* 2, 4, 8 or 16 photos */
#else
enum { ND_CHOICES = 6, STACK_CHOICES = 1, TRAIL_CHOICES = 2 };
#endif
static int offered(uint32_t row) {
    int on = 1;
#ifdef SERIES
#ifndef SERIES_ND
    on &= row != 0;
#endif
#ifndef SERIES_TRAILS
    on &= row != 20;
#endif
#ifndef SERIES_HDR
    on &= row != 9;
#endif
#ifndef SERIES_FOCUS
    on &= row != 19;
#endif
#elif !defined(HELD_FRAMES)
    on = row != 0 && row != 9 && row != 19 && row != 20;
#endif
#ifndef LIVE_GND
    on &= row != 1;
#endif
    return on;
}

static uint32_t shown(uint32_t row) {
    assert(call(addr(gfx_pro_hook_menu_get), 0x7d5 + row, buf, 0, 0));
    return read_word(buf);
}

/* The three Drive modes have no OFF: another drive is chosen. */
static int drive_row(uint32_t row) { return row == 0 || row == 9 || row == 20; }
static void off(uint32_t row) { if (drive_row(row)) commit(0x608, 0); else commit(0x7d5 + row, 0); assert(!value(row)); }

/* A setting that cannot work with one that is on: the row and its choices are greyed, the row names
 * the other setting, OFF stays open, and nothing changes by looking at it. */
static void test_conflicts(void) {
    enum { ND, GND, DGO = 9, DUAL = 14, EXT, BULB, ES, STACK = 19, TRAILS, ANGLE = 28, SCAN };
    static const struct { uint8_t on, v, row, choice, name; } t[] = {
        {ND, 2, GND, 1, ND}, {ND, 2, STACK, 1, ND}, {ND, 2, TRAILS, 2, ND}, {ND, 2, BULB, 1, ND},
        {GND, 3, ND, 1, GND}, {GND, 3, STACK, 1, GND}, {GND, 3, TRAILS, 2, GND},
        {DGO, 1, ND, 1, DGO}, {DGO, 1, GND, 1, DGO}, {DGO, 1, STACK, 1, DGO}, {DGO, 1, TRAILS, 2, DGO},
        {STACK, 1, ND, ND_CHOICES, STACK}, {STACK, 1, GND, 5, STACK}, {STACK, 1, TRAILS, 2, STACK},
        {TRAILS, 2, ND, 1, TRAILS}, {TRAILS, 2, GND, 1, TRAILS}, {TRAILS, 2, STACK, 1, TRAILS},
        {BULB, 2, ND, 1, BULB}, {EXT, 1, ND, 1, BULB}, {ES, 2, ND, 1, ES},
        {GND, 3, ES, 1, GND}, {GND, 1, ES, 2, GND}, {GND, 5, ES, 3, GND},
        {ES, 1, GND, 1, ES}, {ES, 2, GND, 1, 0x3c}, {ES, 3, GND, 5, 0x3c},
        {ANGLE, 1, SCAN, 1, ANGLE}, {SCAN, 1, ANGLE, 1, SCAN},
    };
    /* The pair of LIVE GND and ES FAST counts only where it has an effect: here CH with the electronic shutter. */
    enum { MODE = 0x01c97eb8, DRIVE = 0x01c97ebc, SHUT = 0x01c97f42, SETTING = 0x01021470 };
    uint8_t mode, drive, shut, code[12], b;
    check(uc_mem_read(cpu, MODE, &mode, 1)); check(uc_mem_read(cpu, DRIVE, &drive, 1)); check(uc_mem_read(cpu, SHUT, &shut, 1));
    check(uc_mem_read(cpu, SETTING, code, sizeof code));
#define PUT(at, v) (b = (uint8_t)(v), check(uc_mem_write(cpu, at, &b, 1)))
    /* Stock's setting read, answered here: 3 = CH, 4 = CL. */
#define SET(v) do { const uint32_t ret[2] = {0xe3a00000u | (v), 0xe12fff1eu}; check(uc_mem_write(cpu, SETTING, ret, 8)); \
                    check(uc_ctl_remove_cache(cpu, SETTING, SETTING + 8)); } while (0)
    const uint32_t valid[2] = {0xe3a00001u, 0xe12fff1eu};           /* stock's table of settings per mode: pre-shoot is there */
    check(uc_mem_write(cpu, 0x010259d4, valid, 8)); check(uc_ctl_remove_cache(cpu, 0x010259d4, 0x010259dc));
    PUT(MODE, 36); PUT(DRIVE, 1); PUT(SHUT, 1); SET(3);
    for (unsigned i = 0; i < sizeof t / sizeof *t; ++i) {
        if (!offered(t[i].on) || !offered(t[i].row)) continue;
        if (drive_row(t[i].row)) {      /* never greyed. Choosing it turns another Drive mode off, and leaves the other settings alone */
            commit(0x7d5 + t[i].on, t[i].v);
            assert(value(t[i].on) == t[i].v && pred(9, 0x300 + t[i].row) == 3 && !pred(0x7d5 + t[i].row, t[i].choice));
            commit(0x7d5 + t[i].row, t[i].choice);
            assert(value(t[i].row) == t[i].choice && shown(t[i].row) == t[i].choice);
            assert(value(t[i].on) == (drive_row(t[i].on) ? 0 : t[i].v));
            off(t[i].row); if (!drive_row(t[i].on)) off(t[i].on);
            continue;
        }
        if (drive_row(t[i].on)) {       /* the drive below is STILL IMAGE, where nothing else is in the way */
            PUT(DRIVE, 0); SET(0);
            commit(0x7d5 + t[i].on, t[i].v);
            commit(0x7d5 + t[i].row, t[i].choice);
            assert(value(t[i].on) == t[i].v && (!offered(t[i].row) || value(t[i].row) == t[i].choice));
            off(t[i].on); off(t[i].row); PUT(DRIVE, 1); SET(3);
            continue;
        }
        assert(!pred(9, 0x300 + t[i].row) && !pred(0x7d5 + t[i].row, t[i].choice) && !shown(t[i].row));
        commit(0x7d5 + t[i].on, t[i].v);
        assert(value(t[i].on) == t[i].v && !value(t[i].row));
        assert(pred(9, 0x300 + t[i].row) == 1 && pred(0x7d5 + t[i].row, t[i].choice) == 1);
        assert(!pred(0x7d5 + t[i].row, 0) && shown(t[i].row) == 0x40u + t[i].name);
        assert(call(addr(gfx_pro_hook_menu_gate), 1, 0x7d5 + t[i].row, t[i].choice, buf) && !read_word(buf));
        assert(value(t[i].on) == t[i].v && !value(t[i].row));
        const uint32_t own = t[i].on == EXT ? BULB : t[i].on == DGO ? DUAL : t[i].on;
        assert(!pred(9, 0x300 + own) && !pred(0x7d5 + own, 0));     /* the way back is open */
        commit(0x7d5 + t[i].on, 0);
        assert(!value(t[i].on));
    }
    /* Every shutter type, drive and choice: greyed exactly where the photo would get no gradient. */
    if (offered(GND)) {
        static const struct { uint8_t set, drive; } dr[] = {{0, 0}, {3, 1}, {4, 1}, {5, 5}, {0, 11}, {6, 7}, {5, 10}, {0, 12}};
        for (uint32_t s = 0; s < 3; ++s) for (unsigned d = 0; d < sizeof dr / sizeof *dr; ++d) {
            const uint32_t fits = dr[d].drive < 2 || dr[d].drive == 5 || dr[d].drive == 11;
            PUT(SHUT, s); PUT(DRIVE, dr[d].drive); SET(dr[d].set);
            uint32_t gone[4] = {0};
            for (uint32_t v = 1; v < 4; ++v) {
                const uint32_t pre = s == 1 && v >= 2 && dr[d].set == 3, fast = s == 1 && (v & 1) && dr[d].drive;
                const uint32_t name = pre ? 0x3c : fast ? ES : !fits ? 0x3b : 0;
                gone[v] = pre || fast;
                commit(0x7d5 + ES, v); assert(value(ES) == v);
                assert(pred(9, 0x300 + GND) == !!name && pred(0x7d5 + GND, 3) == !!name && !pred(0x7d5 + GND, 0));
                assert(shown(GND) == (name ? 0x40 + name : 0));
                assert(!pred(9, 0x300 + ES) && !pred(0x7d5 + ES, 0));
                commit(0x7d5 + ES, 0);
            }
            assert(pred(9, 0x300 + GND) == !fits && shown(GND) == (fits ? 0 : 0x40 + 0x3b));
            PUT(DRIVE, 0); SET(0); commit(0x7d5 + GND, 2); PUT(DRIVE, dr[d].drive); SET(dr[d].set);
            assert(value(GND) == 2 && !pred(9, 0x300 + GND) && !pred(0x7d5 + GND, 1) && shown(GND) == 2);     /* on: always open */
            for (uint32_t v = 1; v < 4; ++v) assert(pred(0x7d5 + ES, v) == gone[v]);
            const uint32_t all = gone[1] && gone[2];
            assert(!pred(0x7d5 + ES, 0) && pred(9, 0x300 + ES) == all && shown(ES) == (all ? 0x40 + GND : 0));
            assert(all == (s == 1 && dr[d].set == 3));                                                        /* the row: CH with the electronic shutter */
            commit(0x7d5 + GND, 0); assert(!value(GND) && !value(ES));
        }
    }
    PUT(MODE, mode); PUT(DRIVE, drive); PUT(SHUT, shut);
    check(uc_mem_write(cpu, SETTING, code, sizeof code)); check(uc_ctl_remove_cache(cpu, SETTING, SETTING + 8));
#undef PUT
#undef SET
    /* A look and a log profile replace each other. Neither is greyed, the one that is off names the other. F-Log is off
     * here, so the log row says that it needs it and only offers HLG. */
    enum { LUT = 4, LOG = 27, NO_F_LOG = 0x7D };
    assert(!shown(LUT) && shown(LOG) == NO_F_LOG);
    commit(0x7d5 + LUT, 1);                              /* needs a loaded cube, which this test does not have */
    if (value(LUT)) assert(shown(LUT) == 1 && shown(LOG) == NO_F_LOG && !pred(9, 0x300 + LOG) && pred(0x7d5 + LOG, 1) == 1 && !pred(0x7d5 + LOG, 4));
    commit(0x7d5 + LOG, 4);
    assert(shown(LOG) == 4 && shown(LUT) == 0x40 + LOG && !value(LUT) && !pred(9, 0x300 + LUT));
    commit(0x7d5 + LOG, 0);
    assert(!shown(LUT) && shown(LOG) == NO_F_LOG);

    /* Two rows show two settings each. Both keep their own number and value. */
    static const uint8_t joined[][3] = {{BULB, EXT, 3}, {35, 36, 1}};
    for (unsigned i = 0; i < 2; ++i) if (offered(joined[i][1])) for (uint32_t v = 1; v <= joined[i][2]; ++v) {
        const uint32_t row = joined[i][0], other = joined[i][1];
        commit(0x7d5 + row, 1);
        assert(value(row) == 1 && !value(other) && shown(row) == 1);
        assert(!pred(0x7d5 + row, 0x10 + v));
        commit(0x7d5 + row, 0x10 + v);
        assert(!value(row) && value(other) == v && shown(row) == 0x10 + v);
        commit(0x7d5 + row, 1);
        assert(value(row) == 1 && !value(other) && shown(row) == 1);
        commit(0x7d5 + row, 0x10 + v);
        commit(0x7d5 + row, 0);
        assert(!value(row) && !value(other) && !shown(row));
        assert(pred(0x7d5 + row, 0x11 + joined[i][2]) == 3);
    }
    puts("Greyed settings name what blocks them, joined rows keep both saved numbers");
}

static void test_drive(void) {
    /* Fixture addresses are private to the emulator. The fake camera copies
     * an eleven-word ProLndFrame from the job, returns *user for shutter
     * mode and treats simulated RAM as coherent. */
    const uint32_t code = 0x420000, ops = code + 128, shutter = ops + 48;
    const uint32_t job = 0x430000, descriptor = job + 4096, raw = job + 8192;
    const uint32_t provider[] = {
        0xe3a0200b, 0xe4901004, 0xe4831004, 0xe2522001, 0x1afffffb,
        0xe3a00001, 0xe12fff1e, 0xe5900000, 0xe12fff1e
    };
    uint32_t callbacks[] = {code, 0, 0, code + 24, 0, shutter, code + 28, 0, 0};
    const uint32_t desc[12] = {0, 0, 0x20000000, 0, 0, 0, 0, 8, 8, 4};
    uint32_t frame[] = {1, 0, 2, 0, 256, raw, raw + 64, 16, 16, 3, 1};
    check(uc_mem_write(cpu, code, provider, sizeof(provider)));
    check(uc_mem_write(cpu, ops, callbacks, sizeof(callbacks)));
    check(uc_mem_write(cpu, descriptor, desc, sizeof(desc)));
    /* Menu side. LIVE ND has a row in DRIVE, HDR MERGE is a choice of BKT and STAR TRAILS of MULTI EXPOSURE.
     * One at a time, and a stock drive turns it off. FOCUS STACK is no Drive mode. Nor is LIVE GND: a drive leaves it on. */
    static const uint32_t rows[][5] = {{0, ND_CHOICES, 0x20, 0x7d5, 0}, {9, 1, 7, 0x609, 0x60}, {20, TRAIL_CHOICES, 10, 0x5e0, 0x60}};
    for (unsigned i = 0; i < 3; ++i) for (uint32_t v = 1; v <= rows[i][1]; ++v) {
        const uint32_t row = rows[i][0], group = rows[i][3], item = rows[i][4] + v;
        const int listed = offered(row) && !(row == 20 && v == 1);          /* seven symbols on a bar: no trails of two photos */
        assert(pred(group, item) == (listed ? 0 : 3) && pred(9, 0x300 + row) == 3);
        commit(group, item);
        for (unsigned k = 0; k < 3; ++k) assert(value(rows[k][0]) == (k == i && listed ? v : 0));
        assert(!engine_on());
        if (!listed) continue;
        assert(shown(row) == v);
        assert(call(addr(gfx_pro_hook_menu_get), group, buf, 0, 0) && read_word(buf) == item);
        commit(0x608, 1);
        assert(!value(row));
        if (rows[i][2] >= 0x20) {
            commit(0x608, rows[i][2]);                      /* the row itself: with the value it had last */
            assert(value(row) == v);
        } else commit(group, item);
        commit(rows[i][2] == 7 ? 0x609 : 0x5e0, 0);         /* a stock choice on a bar */
        assert(!value(row));
    }
    commit(0x7e3, 2);
    commit(0x609, 0x61);
    assert(value(14) == 2 && value(9) == !!offered(9));     /* DUAL GAIN goes on beside HDR MERGE */
    commit(0x608, 0); commit(0x7e3, 0);
    assert(!value(9) && !value(14) && pred(0x7e3, 0x11) == 3);
    assert(pred(0x608, 0x20) == (offered(0) ? 0 : 3));
    if (offered(1)) {
        commit(0x7d6, 3);
        for (uint32_t d = 0; d < 11; ++d) { commit(0x608, d); assert(value(1) == 3); }
#ifdef SERIES
        if (offered(0)) { commit(0x608, 0x20); assert(value(0) && value(1) == 3); commit(0x608, 0); }     /* both at once */
#endif
        commit(0x7d6, 0); assert(!value(1));
    }
    call(addr(gfx_pro_lnd_dgo_set_ops), ops, 0, 0, 0);
    for (uint32_t mode = 0; mode <= 3; ++mode) {
        check(uc_mem_write(cpu, shutter, &mode, 4));
        assert(engine_dgo() == (mode == 3) && engine_on() == (mode == 3));
    }
    /* Matched ES low/high pair. 1024 + 440/4 = 1134, old gain returns after completion. */
    for (unsigned i = 0; i < 2; ++i) {
        frame[1] = frame[3] = i;
        frame[4] = i ? 1024 : 256;
        uint32_t sample = i ? 1464 : 1124;
        check(uc_mem_write(cpu, job, frame, sizeof(frame)));
        check(uc_mem_write(cpu, raw, &sample, 4));
        assert(!call(addr(gfx_pro_hook_recbf_compress_raw), job, 0, descriptor, 0));
        assert((read_word(raw) & 65535) == (i ? 1134 : 1124));
    }
    assert(!engine_on());
    engine_nd(1);
    frame[0] = 2;
    frame[3] = 0;
    frame[4] = 256;
    for (unsigned i = 0; i < 2; ++i) {
        frame[1] = i;
        uint32_t sample = i ? 1601 : 1200;
        check(uc_mem_write(cpu, job, frame, sizeof(frame)));
        check(uc_mem_write(cpu, raw, &sample, 4));
        assert(!call(addr(gfx_pro_hook_recbf_compress_raw), job, 0, descriptor, 0));
        assert((read_word(raw) & 65535) == (i ? 1401 : 1200));
    }
    assert(!engine_on());
    /* A producer can also reserve an ES pair and restore the previous shutter. */
    const uint32_t control[] = {
        0xe3a00003, 0xe5830000, 0xe3a00001, 0xe12fff1e, /* *r3=3, return ID 1 */
        0xe3a00002, 0xe5810000, 0xe12fff1e              /* *r1=2 */
    };
    uint32_t previous = 2;
    callbacks[7] = code + 64;
    callbacks[8] = code + 80;
    check(uc_mem_write(cpu, code + 64, control, sizeof(control)));
    check(uc_mem_write(cpu, ops, callbacks, sizeof(callbacks)));
    check(uc_mem_write(cpu, shutter, &previous, 4));
    call(addr(gfx_pro_lnd_dgo_set_ops), ops, 0, 0, 0);
    assert(read_word(shutter) == 2 && engine_dgo() == 1);
    assert(read_word(shutter) == 3 && engine_on());
    engine_off();
    assert(read_word(shutter) == 2 && !engine_on());
    call(addr(gfx_pro_lnd_dgo_set_ops), 0, 0, 0, 0);
}

/* Simulated coherent map: map_pa reads the guest pointer from its fifth
 * AAPCS argument. No real DMA or address translation is exercised. */
static void test_gnd_capture(void) {
    enum { CODE=0x450000, OPS=CODE+128, JOB=CODE+512, DESC=CODE+8192,
           RAW=0x470000, H=40, W=13, STRIDE=16 };
    const uint32_t map[]={0xe59d0000,0xe12fff1e,0xe12fff1e};
    uint32_t ops[]={0,CODE,CODE+8,CODE+8,0,RAW,0,0,0};
    uint32_t desc[12]={0,0,0x20000000,0,0,0,0,2*STRIDE,2*W,H};
    uint16_t samples[STRIDE*H];
    check(uc_mem_write(cpu,CODE,map,sizeof map));
    check(uc_mem_write(cpu,OPS,ops,sizeof ops));
    check(uc_mem_write(cpu,DESC,desc,sizeof desc));
    call(addr(gfx_pro_lnd_dgo_set_ops),OPS,0,0,0);
    for (unsigned wide=0; wide<2; ++wide) {
        uint16_t black=wide ? 4096 : 1024;
        for (unsigned mode=1; mode<=5; ++mode) {
            engine_gnd(mode);
            for (unsigned j=0; j<STRIDE*H; ++j)
                samples[j]=j%STRIDE>=W ? 0xface : j%STRIDE ? black+8192 : black-1;
            check(uc_mem_write(cpu,RAW,samples,sizeof samples));
            assert(!call(addr(gfx_pro_hook_recbf_compress_raw),JOB,wide,DESC,0));
            check(uc_mem_read(cpu,RAW,samples,sizeof samples));
            const unsigned stops[]={0,1,2,3,2,3};
            unsigned sky=black+(8192>>stops[mode]);
            assert(samples[1]==sky && samples[(H-1)*STRIDE+1]==black+8192);
            assert(samples[H/2*STRIDE+1]==(sky+black+8192)/2);
            assert((samples[16*STRIDE+1]==sky)==(mode>=4));
            for (unsigned y=0; y<H; ++y) {
                assert(samples[y*STRIDE]==black-1);
                for (unsigned x=1; x<W; ++x) {
                    assert(samples[y*STRIDE+x]==samples[y*STRIDE+1]);
                    if (y) assert(samples[y*STRIDE+x]>=samples[(y-1)*STRIDE+x]);
                }
                for (unsigned x=W; x<STRIDE; ++x) assert(samples[y*STRIDE+x]==0xface);
            }
        }
    }
    /* At the measured LSRAW geometry the mapper must be reached. Record the
     * first request and return NULL without mapping any real sensor memory.
     * ldr ip,[sp] / str r3,[ip] / mov r0,#0 / bx lr */
    const uint32_t probe[]={0xe59dc000,0xe58c3000,0xe3a00000,0xe12fff1e};
    ops[1]=CODE+16;
    check(uc_mem_write(cpu,CODE+16,probe,sizeof probe));
    check(uc_mem_write(cpu,OPS,ops,sizeof ops));
    call(addr(gfx_pro_lnd_dgo_set_ops),OPS,0,0,0);
    desc[7]=desc[8]=23616;
    for (unsigned rows=8753; rows<=8755; ++rows) {
        desc[9]=rows;
        check(uc_mem_write(cpu,DESC,desc,sizeof desc));
        uint32_t marker=0;
        check(uc_mem_write(cpu,RAW,&marker,sizeof marker));
        engine_gnd(1);
        assert(!call(addr(gfx_pro_hook_recbf_compress_raw),JOB,1,DESC,0));
        assert(read_word(RAW)==(rows==8754 ? 0x02000000u : 0u));
    }
    engine_off();
    call(addr(gfx_pro_lnd_dgo_set_ops),0,0,0,0);
    puts("L12 all five GND presets, 14/16 bit, padded RAW, black level and 23616-byte pitch passed");
}

#include "arm_stack.h"
#include "arm_processing_cost.h"
#ifdef TEST_FOCUS
#include "arm_focus.h"
#endif
#ifdef TEST_SYSTEM
#include "arm_system.h"
#endif

#if defined(FULL_FRAME) && defined(test_arm_hdr_grid_a)
static void check_hdr_grid(void) {
    enum { W=1456, H=1092, N=W*H, GRID=0x3000000, CODES=0x3400000, JPEG=0x3600000 };
    static uint16_t light[N];
    static uint8_t codes[N];
    uint32_t state=123;
    for (unsigned i=0; i<N; ++i) {
        state=state*1664525u+1013904223u;
        light[i]=(uint16_t)(1000+((i%W)*20)+(state>>23));
    }
    check(uc_mem_write(cpu,GRID,light,sizeof light));
    full_plane=1;
    uint32_t len=call(addr(test_arm_hdr_grid),GRID,CODES,JPEG,0);
    full_plane=0;
    assert(len>300 && len<=2*N && (read_word(JPEG)&65535)==0xd8ff);
    assert((read_word(JPEG+len-2)&65535)==0xd9ff);
    check(uc_mem_read(cpu,CODES,codes,sizeof codes));
    for (unsigned i=0; i<N; ++i) {
        double target=fmax(0,85*log2(light[i]/4096.0));
        assert(fabs(codes[i]-target)<0.55);
    }
    printf("Slot %c HDR 102 MP grid %u samples, %u encoded bytes passed\n",'A'+slot,N,len);
}
#endif

#ifdef gfx_pro_tramp_usb_event_a
static void usb_event(uint32_t word) {
    uint32_t before = 0x12345678, after;
    check(uc_reg_write(cpu, UC_ARM_REG_R4, &word));
    check(uc_reg_write(cpu, UC_ARM_REG_R12, &before));
    /* Return the displaced ANDS result from the original continuation. */
    assert(call(addr(gfx_pro_tramp_usb_event), 0, 1, 2, 3) == (word & 0xf00));
    check(uc_reg_read(cpu, UC_ARM_REG_R12, &after));
    assert(after == before);
    check(uc_reg_read(cpu, UC_ARM_REG_CPSR, &after));
    assert(!!(after & (1u << 30)) == !(word & 0xf00));
}

static void test_usb_diag(void) {
    const uint32_t resume[] = {0xe1a00003, 0xe12fff1e};
    check(uc_mem_write(cpu, 0x021abc28, resume, sizeof resume));
    const uint32_t t = addr(g_pro_usb_trace), fb = 0x04700000;
    const uint32_t tag = fb + 4*(247*1024+24);
    assert(!value(48));
    commit(0x805, 1);
    assert(value(48) == 1 && !value(49));
    assert(read_word(t+28) == 0x4020404a && read_word(t+40) == 0x30d82000);
    assert(!read_word(t+16));
    usb_event(0x01);
    usb_event(0x101);
    usb_event(0x201);
    usb_event(0x301);
    usb_event(0x203);
    assert(read_word(t+16) == 3 && read_word(t+60) == 0x35cd4);
    /* An unplugged controller is inaccessible. The overlay must use RAM. */
    check(uc_mem_protect(cpu, 0xffb0c000, 4096, UC_PROT_NONE));
    call(addr(gfx_pro_osd_draw_live_abgr), fb, 1024, 1024, 768);
    assert(read_word(tag) == 0x47decdff);
    commit(0x805, 2);
    usb_event(0x01);
    assert(read_word(t+16) == 3 && read_word(t+52) == 2);
    call(addr(gfx_pro_osd_draw_live_abgr), fb, 1024, 1024, 768);
    assert(read_word(tag) == 0xffc753ff);
    commit(0x805, 1);
    assert(!read_word(t+16));
    usb_event(0x01);
    for (int i = 0; i < 15; ++i) usb_event(0x101);
    assert(read_word(t+16) == 12 && read_word(t+20) == 4);
    assert(read_word(t+68) == 0 && read_word(t+52) == 1);
    commit(0x805, 3);
    assert(value(48) == 1 && read_word(t+16) == 12);
    commit(0x805, 0);
    call(addr(gfx_pro_osd_draw_live_abgr), fb, 1024, 1024, 768);
    assert(!read_word(tag));
    check(uc_mem_protect(cpu, 0xffb0c000, 4096, UC_PROT_READ));
    puts("USB trace, displaced flags, frozen log and Live View panel passed");
}
#endif

static void test_settings(void) {
    const uint32_t get_ticks[] = {0xe3a00007, 0xe12fff1e}; /* mov r0,#7; bx lr */
    const uint32_t read_r2[] = {0xe1a00002, 0xe12fff1e};
    check(uc_mem_write(cpu, 0x0129d568, get_ticks, sizeof(get_ticks)));
    check(uc_mem_write(cpu, 0x021a9e14, read_r2, sizeof(read_r2)));
    commit(0x7d9, 3);                                    /* the NATURAL COLOR choice is gone */
    assert(!value(4) && pred(0x7d9, 3) == 3);
    for (unsigned i = 0; i <= 3; ++i) {
        const unsigned ticks[] = {7, 22, 37, 57};
        commit(0x7e7, i);
        commit(0x60f, 0);
        assert(value(18) == i);
        assert(call(addr(gfx_pro_psms_settle_eep_hook), 0x22cc3, 0, 0, 0) == ticks[i]);
        assert(call(addr(gfx_pro_psms_settle_eep_hook), 0x22cc4, 0, 0, 0) == 7);
    }
    for (unsigned i = 0; i <= 2; ++i) {
        commit(0x806, i & 1);
        assert(call(addr(gfx_pro_tramp_mtp_dcfg_init), 0, 0, 4, 0) ==
               ((i & 1) ? 0x005e0004 : 0x00420004));
    }
#ifdef gfx_pro_tramp_usb_event_a
    test_usb_diag();
#endif
    commit(0x5e5, 33);
    assert(value(3) == 1);
    for (uint8_t id = 1; id <= 90; ++id) {
        check(uc_mem_write(cpu, buf + 9, &id, 1));
        call(addr(gfx_pro_imx461_mode_set_hook), buf, 0, 0, 0);
        assert((read_word(buf + 9) & 255) == id);
    }
    commit(0x5e5, 0);
}

#include "arm_movie_films.h"

static void test_slot(void) {
    static uint16_t looks[3][16384], preview[16384];
    for (unsigned film = 0; film < 3; film++) {
        assert(commit(0x451, 32 + film) >= 2);
        assert(call(addr(gfx_pro_hook_menu_get), 0x451, buf, 0, 0) && read_word(buf) == 32 + film);
        lut(0, looks[film]);
        lut(1, preview);
        assert(!memcmp(preview, looks[film], sizeof(preview)));
        for (unsigned i = 0; i < film; ++i) assert(memcmp(looks[i], preview, sizeof(preview)));
    }
    if (read_word(addr(g_pro_user_cube_present))) {
        assert(commit(0x451, 35) >= 2);
        check(uc_mem_read(cpu, addr(g_pro_user_cube), image, sizeof(preview)));
        for (unsigned live = 0; live < 2; live++) {
            lut(live, preview);
            assert(read_word(buf) == addr(g_pro_user_cube));
            assert(!memcmp(image, preview, sizeof(preview)));
        }
        puts("L16 embedded cube preview and capture passed");
    }
    puts("L16 film menu, preview and capture LUTs passed");
    /* Simulate a valid stock encoder mirror with three original VUI groups. */
    const uint32_t ee = 0x4e08000;
    const uint8_t rates[12] = {128,26,6, 64,13,3, 160,134,1, 80,195,0};
    const uint16_t original[9] = {1,6,6, 1,6,6, 1,6,6};
    const uint8_t hlg[3] = {9, 18, 9};
    check(uc_mem_write(cpu, 0x18c3cf0, &ee, 4));
    check(uc_mem_write(cpu, ee + 0x8e86, rates, sizeof(rates)));
    check(uc_mem_write(cpu, ee + 0x8eb3, original, sizeof(original)));
    unsigned logs = 6; /* USER needs a file with a formula */
    check(uc_mem_write(cpu, BANK_WORD, &(uint32_t){6}, 4));
    for (unsigned log = 1; log <= logs; log++) {
        commit(0x7f0, log);
        assert(value(27) == log && !call(addr(gfx_pro_native_menus_get_film_sim_pro), 0, 0, 0, 0));
        uint16_t fields[3];
        /* HLG is a table with its tags. The others work on F-Log only and leave a film picture alone: replay_real_log.py */
        assert(clip_tags(ee, original, fields) == (log == 4));
        if (log == 4) {
            lut(0, preview);
            assert(preview[15*4] > preview[15*4+2] && preview[3840*4] < preview[3840*4+2]);
            for (unsigned i = 0; i < 3; ++i) assert(fields[i] == hlg[i]);
        } else {
            /* Left to stock, whose code is not here: a stand-in for the rest of its function that writes nothing. */
            const uint32_t rest = 0xe8bd8bf0, none = 0, mark = 0x5a5a5a5a;      /* pop {r4-r9, fp, pc} */
            check(uc_mem_write(cpu, 0x2199080, &rest, 4)); check(uc_mem_write(cpu, buf + 4, &mark, 4));
            call(addr(gfx_pro_hwlut_live_film_sim_to_lut), buf + 128, 0, buf + 4, buf + 5);
            assert(read_word(buf + 4) == mark);
            check(uc_mem_write(cpu, 0x2199080, &none, 4));
        }
        commit(0x451, 32);
        assert(!clip_tags(ee, original, fields));
        assert(!value(27));
        lut(1, preview);
        assert(!memcmp(preview, looks[0], sizeof(preview)));
    }
#ifdef pro_bank_rest_a
    /* A log curve or a LUT rests our film. On C1 to C6 stock then takes the setting's own film in, once per choice. */
    for (uint32_t bank = 0; bank <= 6; ++bank) {
        const uint32_t start[2] = {bank, 0};
        check(uc_mem_write(cpu, BANK_WORD, start, sizeof start));
        commit(0x7f0, 1); commit(0x7f0, 0);
        assert(read_word(BANK_WORD + 4) == (bank < 6 ? 2u : 0u));
        commit(0x7d7, 0);
        assert(read_word(BANK_WORD + 4) == (bank < 6 ? 2u : 0u));
    }
    puts("Log curve on and off: stock takes the settings of C1 to C6 in once each, never on a normal dial position");
#endif
    puts("L19 log selection, color axes and clip tags passed, stock's parameter copy never written");
    test_movie_films(ee, original, looks);
    commit(0x7d6, 2);
    commit(0x7e3, 0);
    assert(value(1) == (offered(1) ? 2 : 0) && !engine_on());
    commit(0x608, 0);
    commit(0x7d5, 1);
    commit(0x7e3, 3);
    if (offered(0)) assert(value(1) == (saved_row(0) && offered(1) ? 2 : 0) && value(0) == 1);
    else assert(value(1) == (offered(1) ? 2 : 0) && !value(0));
    assert(!value(14) && !engine_on());
    commit(0x608, 0); commit(0x7d6, 0);
    assert(!value(0) && !value(1));
    test_drive();
    test_conflicts();
    test_gnd_capture();
#ifdef FULL_FRAME
    test_full_frame();
#ifdef test_arm_hdr_grid_a
    check_hdr_grid();
#endif
#endif
    test_arm_stack();
    test_processing_cost();
    test_mailbox();
    test_settings();
#ifdef test_arm_processing_a
    uint32_t failed = call(addr(test_arm_processing),0,0,0,0);
    if (failed) fprintf(stderr,"ARM processing failed on line %u of arm_processing.c\n",failed);
    assert(!failed);
    puts("Clarity, HDR, extended IQ, wake cache and MTP simulations passed");
#endif
    /* Stock settings reach the stock writer. Every alias for a blocked
     * format must be consumed before it can alter even an unrelated tier. */
    assert(!commit(0x406, 0) && !commit(0x408, 0));
    assert(commit(0x40b, 32) && value(25) == 1);
#ifdef MJPEG_ROW
    const uint32_t mjpeg = 1;
#else
    const uint32_t mjpeg = 3;       /* left out of this kit: hidden */
#endif
#ifdef RAW_ROWS
    const uint32_t raw = 1;         /* RAW 4K, 2.3K and 3K: shown, not to be chosen with this movie size */
#else
    const uint32_t raw = 3;
#endif
    const uint32_t formats[][3] = {
        {0x408, 32, ROWS_OPEN & 4 ? 1 : 3}, {0x408, 33, 3},
        {0x7ed, 3, 3}, {0x7ed, 4, 3}, {0x7ed, 6, 3}, {0x7ed, 8, raw}, {0x7ed, 9, raw}, {0x7ed, 10, raw}, {0x7ed, 7, mjpeg},
        {0x7ef, 1, 1}, {0x7ef, 2, 1}, {0x406, 34, 3}, {0x7ef, 3, 3}
    };
    uint8_t before[84], after[84];
    check(uc_mem_read(cpu, addr(g_pro_menu_state), before, sizeof before));
    const uint32_t tail = read_word(0x89e100);
    for (unsigned i = 0; i < sizeof formats / sizeof *formats; ++i) {
        uint32_t group = formats[i][0], choice = formats[i][1];
        assert(call(addr(gfx_pro_hook_menu_pred), group, choice, buf, 0));
        assert(read_word(buf) == formats[i][2]);
        for (unsigned mode = 1; mode <= 3; ++mode) {
            assert(call(addr(gfx_pro_hook_menu_gate), mode, group, choice, buf));
            assert(read_word(buf) == 0);
        }
        assert(commit(group, choice));
        check(uc_mem_read(cpu, addr(g_pro_menu_state), after, sizeof after));
        assert(!memcmp(before, after, sizeof before) && tail == read_word(0x89e100));
        assert(!value(24) && !value(26) && value(25) == 1);
    }
    assert(!commit(0x40b, 0) && !value(25));
    const uint8_t last[8] = {8, 0, PRO_GATE_43_LAST + 1, 0, 2}; /* a rate is stored as list value + 1 */
    /* 2880 x 2160 on UHD at its last rate: allowed, commits stock UHD, blocks other rates. */
    uint32_t ui[3];
    check(uc_mem_read(cpu, 0x1c97eb8 + 0x6c, ui, 8));
    check(uc_mem_read(cpu, 0x1c97eb8, ui + 2, 4));
    check(uc_mem_write(cpu, 0x1c97eb8 + 0x6c, last, sizeof last));
    unsigned open = ROWS_OPEN & 1; /* closed: hidden, taken without effect */
    call(addr(gfx_pro_hook_menu_pred), 0x406, 33, buf, 0);
    assert(open ? read_word(buf) != 1 && read_word(buf) != 3 : read_word(buf) == 3);
    assert(commit(0x406, 33) == 1 + open && (read_word(0x89e100) >> 8 & 255) == 33 * open);
    /* Outside movie mode the row is not in effect, so the menu shows UHD. */
    assert(!call(addr(gfx_pro_hook_menu_get), 0x406, buf, 0, 0));
    assert(!commit(0x406, 0) && !(read_word(0x89e100) >> 8 & 255));
    /* 3840 x 2880 likewise, from 23.98p. */
    open = ROWS_OPEN >> 1 & 1;
    check(uc_mem_write(cpu, 0x1c97eb8 + 0x6c, "\x08\0\x01\0\x02\0\0\0", 8));
    call(addr(gfx_pro_hook_menu_pred), 0x406, 32, buf, 0);
    assert(open ? read_word(buf) != 1 && read_word(buf) != 3 : read_word(buf) == 3);
    assert(commit(0x406, 32) == 1 + open && (read_word(0x89e100) >> 8 & 255) == 32 * open);
    assert(!commit(0x406, 0) && !(read_word(0x89e100) >> 8 & 255));
    check(uc_mem_write(cpu, 0x1c97eb8 + 0x6c, ui, 8));
    check(uc_mem_write(cpu, 0x1c97eb8, ui + 2, 4));
    for (unsigned group = 0x406; group <= 0x408; group += 2) {
        assert(!call(addr(gfx_pro_hook_menu_pred), group, 0, buf, 0));
        assert(!call(addr(gfx_pro_hook_menu_gate), 1, group, 0, buf));
        for (unsigned mode = 32; mode <= 33; ++mode) {
            if (group == 0x406) continue; /* Both sizes are allowed, see above. */
            uint8_t row[64] = {0, group == 0x406 ? 8 : 7}, result[64];
            row[9] = 111;
            check(uc_mem_write(cpu, buf, row, sizeof row));
            assert(commit(group, mode));
            assert(!call(addr(gfx_pro_hook_menu_get), group, buf + 64, 0, 0));
            assert(call(addr(gfx_pro_mov_row_lookup_hook), buf, 0, 0, 0) == buf);
            call(addr(gfx_pro_imx461_mode_set_hook), buf, 0, 0, 0);
            check(uc_mem_read(cpu, buf, result, sizeof result));
            assert(!memcmp(result, row, sizeof row));
        }
    }
    puts("L25 Open Gate rejection, untouched preferences, 64-byte stock rows and sensor IDs passed");
#ifdef TEST_FOCUS
    test_focus();
#endif
#ifdef TEST_SYSTEM
    test_system();
#endif
}

int main(int argc, char **argv) {
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
#ifdef gfx_pro_tramp_usb_event_a
    check(uc_mem_map(cpu, 0xffb0c000, 4096, UC_PROT_READ));
    check(uc_mem_write(cpu, 0xffb0c140, &(uint32_t){0x4020404a}, 4));
    check(uc_mem_write(cpu, 0xffb0c110, &(uint32_t){0x30d82000}, 4));
    check(uc_mem_write(cpu, 0xffb0c70c, &(uint32_t){0x35cd4}, 4));
#endif
    uc_hook zeros;
    check(uc_hook_add(cpu, &zeros, UC_HOOK_BLOCK, missing, NULL, 0, 0x4feffff));
    /* Stand-ins that no part looks at: the message after a function button, and stock's new Live View picture. */
    const uint32_t zero_return[] = {0xe3a00000, 0xe12fff1e};
    check(uc_mem_write(cpu, 0x012822c0, zero_return, sizeof zero_return));
    check(uc_mem_write(cpu, 0x01021470, zero_return, sizeof zero_return));  /* the movie rate stock remembers */
    const uint32_t menu_task[] = {0xe3a00001, 0xe12fff1e};              /* the shared cancel asks which task runs */
    check(uc_mem_write(cpu, 0x00057e58, menu_task, sizeof menu_task));
    check(uc_mem_write(cpu, 0x023785dc, zero_return, sizeof zero_return));
    /* The custom setting in use, 0 to 5 for C1 to C6, and a count of how often stock is told to take all settings in. */
    const uint32_t get_bank[] = {0xe59f0004, 0xe5900000, 0xe12fff1e, BANK_WORD};
    const uint32_t count_apply[] = {0xe59f100c, 0xe5910004, 0xe2800001, 0xe5810004, 0xe12fff1e, BANK_WORD};
    check(uc_mem_write(cpu, 0x01196dac, get_bank, sizeof get_bank));
    check(uc_mem_write(cpu, 0x01195ba0, count_apply, sizeof count_apply));
    uint32_t cpacr = 0xf00000, fpu = 0x40000000;
    check(uc_reg_write(cpu, UC_ARM_REG_C1_C0_2, &cpacr));
    check(uc_reg_write(cpu, UC_ARM_REG_FPEXC, &fpu));
    load_image("gfx100s_pro_slot_a.bin", 0xe80000);
    load_image("gfx100s_pro_slot_b.bin", 0xf80000);
    /* Extra room, when the build uses it. See docs/ROOM.md. */
    if (!access("gfx100s_pro_room_a.bin", F_OK)) {
        load_image("gfx100s_pro_room_a.bin", 0xda0000);
        load_image("gfx100s_pro_room_b.bin", 0xde0000);
    }
    check(uc_mem_write(cpu, 0x012b6c9c, &(uint32_t){0xe12fff1e}, 4)); /* a message to a stock task */
    if (argc == 2) load_image(argv[1], g_pro_user_cube_a);
    for (slot = 0; slot < 2; slot++) {
        store_stand_in(addr(gfx_pro_hook_menu_commit));     /* each slot has its own */
        store_told = 0; test_slot();
        printf("  slot %c: stock's store was told %u times, each time what belongs to the choice\n", 'a' + slot, store_told);
    }
    check(uc_close(cpu));
    puts("ARM slots A and B passed");
    return 0;
}

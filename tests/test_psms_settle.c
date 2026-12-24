/* SPDX-License-Identifier: GPL-2.0-only
 * cc -Ipayload/src tests/test_psms_settle.c payload/src/pro_psms_settle.c -o /tmp/test_psms
 */
#include "pro_psms_settle.h"
#include <assert.h>
#include <stddef.h>

typedef struct {
    uint32_t stock, selection, key, reads, menus, samples, stops;
    int16_t raw[3];
} Fixture;

static uint32_t read_eep(uint32_t key, void *ctx) {
    Fixture *f = ctx;
    ++f->reads;
    f->key = key;
    return f->stock;
}
static uint32_t read_menu(void *ctx) { Fixture *f = ctx; ++f->menus; return f->selection; }
static void stop(void *ctx) { ++((Fixture *)ctx)->stops; }
static void read_raw(int16_t raw[3], void *ctx) {
    Fixture *f = ctx;
    ++f->samples;
    for (int i = 0; i < 3; ++i) raw[i] = f->raw[i];
}
static ProPsmsSettleOps operations(Fixture *f) {
    return (ProPsmsSettleOps){read_eep, read_raw, read_menu, stop, f};
}

static const uint32_t KEY = PRO_PSMS_EEP_SETTLE_KEY;
static const ProPsmsSequence SHIFT = {PRO_PSMS_DRIVE_SHIFT, 0x43, 2, 777};

/* Every menu row and every value stock can hold. Only GYRO starts a wait. */
static void test_menu_and_bounds(void) {
    const uint32_t extra[] = {0, 15, 30, 50, 15, 0};
    for (uint32_t menu = 0; menu < 6; ++menu) for (uint32_t stock = 0; stock <= 255; ++stock) {
        Fixture f = {.selection = menu, .stock = stock};
        ProPsmsSettleOps ops = operations(&f);
        ProPsmsSettleState st = {0};
        const uint32_t got = gfx_pro_psms_settle_eval(KEY, &st, &ops);
        uint32_t want = stock + extra[menu];
        if (want > 250) want = stock > 250 ? stock : 250;
        assert(st.final_ticks_last == want && st.stock_ticks_last == stock);
        assert(f.reads == 1 && f.key == KEY && f.menus == 1 && !f.stops);
        assert(got == (menu == 4 ? 5 : want));
        assert(f.samples == (menu == 4) && st.wait_on == (menu == 4));
        if (menu != 4) {
            /* The first firing goes straight to stock for every other row. */
            assert(gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_RELEASE && !f.samples);
        } else {
            /* Still sensor: never shorter than stock +150 ms, less than one step longer. */
            uint32_t n = 1;
            while (gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_HOLD) assert(++n < 100);
            assert(5*n >= want && 5*n < want + 5 && st.steady_hits == 1 && st.steady_unmoved == 1);
            assert(gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_RELEASE && st.last_fires == n);
        }
    }
}

/* Any movement pattern ends by 1.5 s, or by stock +150 ms if that is longer. */
static void test_always_ends(void) {
    uint32_t seed = 1;
    for (uint32_t stock = 0; stock <= 255; ++stock) for (uint32_t kind = 0; kind < 4; ++kind) {
        Fixture f = {.selection = 4, .stock = stock};
        ProPsmsSettleOps ops = operations(&f);
        ProPsmsSettleState st = {0};
        assert(gfx_pro_psms_settle_eval(KEY, &st, &ops) == 5);
        uint32_t n = 0;
        ProPsmsVerdict v;
        do {
            seed = seed*1664525u + 1013904223u;
            f.raw[0] = kind == 0 ? (int16_t)(seed >> 16) : kind == 1 ? (n & 1 ? 2047 : -2048) : (int16_t)(100*n);
            f.raw[2] = kind == 3 ? (int16_t)(seed >> 8) : 0;
            v = gfx_pro_psms_settle_fire(&st, &ops, &SHIFT);
            assert(++n <= 53);
        } while (v == PRO_PSMS_HOLD);
        const uint32_t least = (st.final_ticks_last + 4)/5, most = least > 30 ? least : 30;
        assert(v == PRO_PSMS_RELEASE && !st.wait_on && n >= least && n <= most);
        if (kind == 1) assert(n == most && st.timeouts == 1);
    }
}

/* A jump asks for 300 ms of quiet afterwards. Old values repeated between two
 * refreshes (up to 255 ms apart) must not pass for quiet. */
static void test_quiet_after_jump(void) {
    Fixture f = {.selection = 4, .stock = 10};
    ProPsmsSettleOps ops = operations(&f);
    ProPsmsSettleState st = {0};
    gfx_pro_psms_settle_eval(KEY, &st, &ops);
    for (uint32_t n = 1; n <= 16; ++n) {
        if (n == 1 || n == 6 || n == 11) f.raw[0] = (int16_t)(f.raw[0] + 40);  /* one refresh per 250 ms */
        assert(gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_HOLD);
    }
    assert(gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_RELEASE);   /* 11 + 6 */
    assert(st.last_fires == 17 && st.steady_hits == 1 && !st.steady_unmoved && !st.timeouts);
}

/* Stock's numbers are signed 12-bit and 8-bit. Crossing zero is one step, not 4095. */
static void test_signs(void) {
    Fixture f = {.selection = 4, .stock = 10};
    ProPsmsSettleOps ops = operations(&f);
    ProPsmsSettleState st = {0};
    gfx_pro_psms_settle_eval(KEY, &st, &ops);
    f.raw[0] = 0x0FFF; f.raw[1] = 1; f.raw[2] = -1;
    assert(gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_HOLD);
    assert(st.last_delta == 3 && !st.wait_last_jump && st.pos[0] == -1 && st.pos[2] == -1);
    f.raw[0] = 0x0800;
    assert(gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_HOLD);
    assert(st.pos[0] == -2048 && st.wait_last_jump == 2);
}

/* Cancel and start again while a wait is running. */
static void test_new_sequence(void) {
    for (int how = 0; how < 5; ++how) {
        Fixture f = {.selection = 4, .stock = 10};
        ProPsmsSettleOps ops = operations(&f);
        ProPsmsSettleState st = {0};
        gfx_pro_psms_settle_eval(KEY, &st, &ops);
        assert(gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_HOLD);
        ProPsmsSequence s = SHIFT;
        ProPsmsVerdict want = PRO_PSMS_RELEASE;
        if (how == 0) { s.frames = 0; want = PRO_PSMS_DROP; }
        if (how == 1) { s.time = 778; want = PRO_PSMS_DROP; }
        if (how == 2) s.drive = 0;
        if (how == 3) s.flags |= PRO_PSMS_FLAG_SETTLED;
        if (how == 4) { s.frames = 3; want = PRO_PSMS_HOLD; }  /* one frame more is the same sequence */
        assert(gfx_pro_psms_settle_fire(&st, &ops, &s) == want);
        assert(st.wait_on == (how == 4) && st.drops == (want == PRO_PSMS_DROP));
    }
    /* The next move stops the leftover timer once, whatever the menu says by then. */
    for (uint32_t menu = 0; menu < 5; ++menu) {
        Fixture f = {.selection = 4, .stock = 10};
        ProPsmsSettleOps ops = operations(&f);
        ProPsmsSettleState st = {0};
        gfx_pro_psms_settle_eval(KEY, &st, &ops);
        f.selection = menu;
        gfx_pro_psms_settle_eval(KEY, &st, &ops);
        assert(f.stops == 1 && st.wait_on == (menu == 4) && !st.wait_fires);
    }
}

/* A new sequence ends a running wait and has the old flag cleared, once, and only after a GYRO wait. */
static void test_begin(void) {
    for (uint32_t menu = 0; menu < 5; ++menu) for (uint32_t ended = 0; ended < 2; ++ended) {
        Fixture f = {.selection = menu, .stock = 10};
        ProPsmsSettleOps ops = operations(&f);
        ProPsmsSettleState st = {0};
        const uint32_t gyro = menu == 4;
        assert(!gfx_pro_psms_settle_begin(&st, &ops) && !f.stops);
        gfx_pro_psms_settle_eval(KEY, &st, &ops);
        while (ended && gfx_pro_psms_settle_fire(&st, &ops, &SHIFT) == PRO_PSMS_HOLD) {}
        assert(gfx_pro_psms_settle_begin(&st, &ops) == gyro);
        assert(f.stops == (gyro && !ended) && !st.wait_on && st.drops == f.stops);
        assert(!gfx_pro_psms_settle_begin(&st, &ops) && st.drops == f.stops);
    }
}

static void test_other_calls(void) {
    Fixture f = {.selection = 4, .stock = 5};
    ProPsmsSettleOps ops = operations(&f);
    ProPsmsSettleState st = {0};
    assert(gfx_pro_psms_settle_eval(KEY + 1, &st, &ops) == 5 && f.key == KEY + 1);
    assert(!f.menus && !f.samples && !st.wait_on && !st.hook_calls);
    assert(gfx_pro_psms_settle_eval(KEY, NULL, &ops) == 5);
    assert(gfx_pro_psms_settle_eval(KEY, &st, NULL) == 0);
    ops.read_position = NULL;                                  /* no reading: +150 ms, no wait */
    assert(gfx_pro_psms_settle_eval(KEY, &st, &ops) == 20 && !st.wait_on);
    f.stock = 0x105;                                           /* stock keeps one byte */
    assert(gfx_pro_psms_settle_eval(KEY, &st, &ops) == 20);
}

int main(void) {
    test_menu_and_bounds();
    test_always_ends();
    test_quiet_after_jump();
    test_signs();
    test_new_sequence();
    test_begin();
    test_other_calls();
    return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * cc -Ipayload/src tests/test_timecode_stream.c -o /tmp/test_tc && /tmp/test_tc
 */
#include <assert.h>
#include <string.h>
#include "pro_timecode_sync.c"

static _Alignas(4) uint8_t rec[0xFA8];
static uint8_t whole[6*10000], chunked[6*10000];

uint32_t gfx_pro_native_menus_get_val(uint32_t id) {
    assert(id == 33);
    return tc_request & 3u;
}

static void stock(uint32_t queued, uint32_t frame, uint32_t last, uint32_t flags) {
    const uint32_t w[5] = {queued, frame, last, 0x01a3ec88u, flags};
    memcpy(rec+0xF94, w, sizeof w);
}

int main(void) {
    memset(whole, 0x37, sizeof whole);
    memcpy(chunked, whole, sizeof whole);
    for (unsigned mode = 0; mode <= 3; ++mode) {
        if (mode == 2) continue;
        gfx_pro_tc_set_menu_mode(mode);
        assert(!gfx_pro_tc_wave_ltc_apply(whole, 720));
        assert(!memcmp(whole, chunked, sizeof whole));
    }
    gfx_pro_tc_set_menu_mode(2);
    assert(gfx_pro_tc_ltc_requested());
    /* Zero start record, wrong limit for the rate, changed flags, inconsistent counters. */
    const uint32_t reject[][4] = {{0,0,0,0x040000}, {27,26,2073599,0x040000},
        {27,26,2589407,0x040001}, {31,26,2589407,0x040000}, {25,26,2589407,0x040000}};
    for (unsigned i = 0; i < sizeof reject / sizeof *reject; ++i) {
        stock(reject[i][0], reject[i][1], reject[i][2], reject[i][3]);
        assert(!wave_from_recorder(whole, 720, rec, 0) && !publish_timecode(2, rec));
    }
    assert(!wave_from_recorder(whole, 720, 0, 0) && !publish_timecode(2, 0));
    assert(!memcmp(whole, chunked, sizeof whole));

    /* Rate code, non-drop flag, last frame of the day, one timecode, samples in 5 frames. */
    const uint32_t rates[][5] = {{1,0,2073599,0x01020304,10010},{2,0,2073599,0x01020304,10000},{3,0,2159999,0x01020304,9600},
        {4,0,2589407,0x01020304,8008},{4,1,2591999,0x01020304,8008},{5,0,2159999,0x01020304,9600},{6,0,2589407,0x01020304,8008},{6,1,2591999,0x01020304,8008}};
    const uint32_t counted[] = {89356,89356,93079,111694-112+0,111694,93079,111694-112+0,111694};
    for (unsigned i = 0; i < sizeof rates / sizeof *rates; ++i) {
        const uint32_t *r = rates[i], flags = r[0] << 16 | r[1] << 8;
        stock(counted[i], counted[i], r[2], flags);
        assert(publish_timecode(1, rec) && gfx_pro_tc_display_word() == (0x80000000u | r[3]));
        gfx_pro_tc_set_menu_mode(0); gfx_pro_tc_set_menu_mode(2);
        uint32_t frames = g_pro_tc_telem.ltc_frames_out;
        for (unsigned k = 0; k < r[4]; k += 10) assert(wave_from_recorder(chunked, 10 < r[4]-k ? 10 : r[4]-k, rec, 1));
        assert(g_pro_tc_telem.ltc_frames_out == frames + 5 && !g_pro_tc_ltc_mod.sub_idx);
        stock(counted[i], counted[i], r[2], flags | 1);
        assert(!publish_timecode(1, rec));
        stock(counted[i], counted[i], r[2] - 1, flags);
        assert(!publish_timecode(1, rec));
    }
    memset(whole, 0x37, sizeof whole); memset(chunked, 0x37, sizeof chunked);
    gfx_pro_tc_set_menu_mode(0); gfx_pro_tc_set_menu_mode(2);

    stock(33632, 33631, 2589407, 0x040000);
    assert(publish_timecode(1, rec));
    assert(g_pro_tc_live_ctrl.fps_override == 0xff && !g_pro_tc_live_ctrl.ltc_out_en);
    assert(gfx_pro_tc_display_word() == 0x80122a05u); /* 00:18:42;05 */
    assert(!publish_timecode(0, rec) && !gfx_pro_tc_display_word());

    const unsigned n = 8008;
    uint32_t before = g_pro_tc_telem.ltc_frames_out;
    assert(wave_from_recorder(whole, n, rec, 1) == n);
    assert(g_pro_tc_telem.ltc_frames_out == before+5 && !g_pro_tc_ltc_mod.sub_idx);
    const unsigned chunks[] = {1, 10, 12, 20, 24, 25, 719, 720};
    for (unsigned k = 0; k < sizeof chunks / sizeof *chunks; ++k) {
        unsigned count = chunks[k];
        gfx_pro_tc_set_menu_mode(0);
        gfx_pro_tc_set_menu_mode(2);
        for (unsigned i = 0; i < n; i += count) {
            unsigned size = n-i < count ? n-i : count;
            /* A display update must never change the current LTC frame. */
            assert(publish_timecode(2, rec));
            assert(wave_from_recorder(chunked+6*i, size, rec, 2) == size);
        }
        assert(!memcmp(whole, chunked, n*6));
    }
    for (unsigned j = 0; j < n; ++j) {
        assert(!memcmp(whole+6*j, "777", 3));
        assert(memcmp(whole+6*j+3, "777", 3));
    }
    ProLtcFrame80 frame;
    ProTimecode tc = {0};
    assert(pro_tc_ltc_encode_frame(&tc, &frame));
    assert(frame.bits[8] == 0xfc && frame.bits[9] == 0xbf);
    /* A partial frame must not leak into a newly activated A/B slot. */
    assert(wave_from_recorder(chunked, 91, rec, 2));
    assert(wave_from_recorder(chunked, 720, rec, 3));
    assert(!memcmp(whole, chunked, 720*6));
    return 0;
}

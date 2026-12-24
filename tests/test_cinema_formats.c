/* SPDX-License-Identifier: GPL-2.0-only
 * Offline format candidates and manual configuration regression. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pro_format_hooks.h"

static uint32_t record_mode;
uint32_t gfx_pro_native_menus_get_val(uint32_t id) {
    return id == PRO_FMT_MENU_ID_RECORD_MODE ? record_mode : 0;
}
uint32_t gfx_pro_native_menus_get_jpeg_hdr(void) { return 0; }

static void put32(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) p[i] = n >> (8 * i);
}

static uint32_t get32(const uint8_t *p) {
    uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i) result |= (uint32_t)p[i] << (8 * i);
    return result;
}

static void candidate(unsigned og, unsigned hf, const uint8_t *row) {
    ProFmtMovRow64 out;
    assert(pro_format_movie_prepare_row(&out, row, og, hf));
    assert(!memcmp(row, out.raw, 6));
    assert(!memcmp(row + 8, out.raw + 8, 32));
    if (hf) {
        unsigned fps = hf == 1 ? 75 : 120;
        assert((get32(out.raw + 6) & 65535) == fps * 100);
        assert(get32(out.raw + 0x28) == fps * 1000);
        assert(get32(out.raw + 0x2c) == fps * 1000);
        assert(get32(out.raw + 0x30) == 1000);
        assert(get32(out.raw + 0x34) == fps);
        assert(get32(out.raw + 0x38) == 48000);
        assert(get32(out.raw + 0x3c) == 156);
    } else {
        assert(!memcmp(row, out.raw, 60));
        assert(get32(out.raw + 0x3c) == 183);
    }
    uint8_t bad[64];
    memcpy(bad, row, 64);
    bad[0] = 1; /* Stock slow motion */
    assert(!pro_format_movie_prepare_row(&out, bad, og, hf));
    bad[0] = 0;
    bad[2] = 7; /* DCI */
    assert(!pro_format_movie_prepare_row(&out, bad, og, hf));
    bad[2] = 2;
    bad[3] = 0;
    assert(!pro_format_movie_prepare_row(&out, bad, og, hf));
    const unsigned timing[] = {6, 0x28, 0x2c, 0x30, 0x34, 0x38};
    for (unsigned i = 0; i < sizeof timing / sizeof *timing; ++i) {
        memcpy(bad, row, 64);
        bad[timing[i]] ^= 1;
        assert(!pro_format_movie_prepare_row(&out, bad, og, hf));
    }
    if (og) {
        memcpy(bad, row, 64);
        bad[3] = 6;
        put32(bad + 6, 5994);
        put32(bad + 0x28, 60000);
        put32(bad + 0x2c, 60000);
        put32(bad + 0x34, 60);
        assert(!pro_format_movie_prepare_row(&out, bad, og, hf));
    }
    assert(!pro_format_movie_prepare_row(&out, row, hf, og));
}

static void test(unsigned og, unsigned hf) {
    pro_format_hooks_init();
    const ProFmtMovieDiagnostics *diag = pro_format_movie_diagnostics();
    /* 75p uses the stock Full HD sensor mode. Only its rate and strip differ. */
    unsigned reason = hf == 1 ? PRO_FMT_MOV_REJECT_INPUT_WIDTH | PRO_FMT_MOV_REJECT_RATE :
        PRO_FMT_MOV_REJECT_CLASS | PRO_FMT_MOV_REJECT_INPUT_WIDTH |
        (og ? PRO_FMT_MOV_REJECT_ASPECT : PRO_FMT_MOV_REJECT_RATE | PRO_FMT_MOV_REJECT_WINDOW);
    assert(pro_format_movie_reject_reason(og, hf) == reason);
    assert(!diag->rejected_requests && !diag->fallback_calls);
    assert(!diag->buffers.flags);
    assert(pro_format_movie_check_request(og, hf) == reason);
    assert(diag->rejected_requests == 1 && !diag->fallback_calls);
    assert(diag->last_rejection == (og | (hf << 8) | (reason << 16)));
    unsigned flags = og ? PRO_FMT_MOV_BUF_RAW | PRO_FMT_MOV_BUF_CROP : 0u;
    if (og == 1) flags |= PRO_FMT_MOV_BUF_OUTPUT;
    assert(diag->buffers.flags == flags);
    assert(diag->buffers.raw_shortfall == (og ? 4612224u : 0u));
    assert(!diag->buffers.processing_shortfall);
    assert(diag->buffers.output_shortfall == (og == 1 ? 7925760u : 0u));

    unsigned res = og ? 8 : 7, samples = og ? 30 : 24;
    uint8_t row[64] = {0, res, 2, og ? 4 : 1, 2};
    put32(row + 6, og ? 2997 : 2397);
    put32(row + 0x28, samples * 1000);
    put32(row + 0x2c, samples * 1000);
    put32(row + 0x30, 1001);
    put32(row + 0x34, samples);
    put32(row + 0x38, 48048);
    put32(row + 0x3c, 153);
    uint8_t before[64];
    memcpy(before, row, sizeof row);
    candidate(og, hf, row);

    /* Even a direct override cannot desynchronise downstream consumers. */
    ProFmtMovieExtManualCfg manual = {1, og, hf, 0};
    pro_format_hooks_set_movie_ext_cfg(&manual);
    uint8_t encoder[0xaa5] = {0}, saved[sizeof encoder];
    put32(encoder + 0xa94, og ? 3840 | (2160 << 16) : 1920 | (1080 << 16));
    put32(encoder + 0xa98, get32(row + 6));
    memcpy(saved, encoder, sizeof saved);
    gfx_pro_mov_mode_post_cfg_hook(encoder, row);
    assert(!memcmp(encoder, saved, sizeof encoder));
    assert(gfx_pro_mov_row_lookup_hook(row) == row);
    uint32_t q16 = og ? 0x1df851 : 0x17fae1, value = q16;
    gfx_pro_mov_mve_fps_hook(res, &value);
    assert(value == q16);
    for (unsigned axis = 0; axis < 2; ++axis)
        for (unsigned aspect = 0; aspect < 8; ++aspect)
            assert(!gfx_pro_mov_wh_hook(axis, res, aspect, &value) && value == q16);
    for (unsigned request = 0; request < 256; ++request) {
        uint8_t req[10] = {0};
        req[9] = request;
        gfx_pro_imx461_mode_set_hook(req);
        assert(req[9] == request);
    }
    /* 4:3 rows never take this path. Their stock tables change instead. */
    assert(!!diag->fallback_calls == !!hf && diag->sensor_request == 121);
    assert(diag->encoder_wh == get32(saved + 0xa94) && diag->mve_fps_q16 == q16);
    assert(diag->encoder_fps100 == get32(row + 6));
    assert(diag->movie_clock == diag->video_clock && diag->movie_clock == samples * 1000);
    assert(diag->sample_delta == 1001 && diag->samples_per_chunk == samples);
    assert(diag->audio_samples_per_chunk == 48048);
    const ProFmtMovieExtTelem *t = pro_format_hooks_movie_ext_telemetry();
    assert(!t->mov_post_cfg_overrides && !t->mov_mve_fps_overrides && !t->mov_wh_overrides);
    assert(!t->mov_row_overrides && !t->imx461_slot_remaps);

    /* A requested bitrate still gets its own copy. No geometry/clock edits. */
    ProFmtManualCfg rate = {.vid_bitrate_tier = PRO_FMT_VBR_75M};
    pro_format_hooks_set_manual_cfg(&rate);
    const uint8_t *copy = gfx_pro_mov_row_lookup_hook(row);
    assert(copy != row && !memcmp(copy, before, 60));
    assert(get32(copy + 0x3c) == 183 && !memcmp(row, before, sizeof row));
    assert(gfx_pro_vid_bitrate_bps_hook(200000, 0) == 75000000);
    pro_format_hooks_clear_manual_cfg();
    pro_format_hooks_clear_movie_ext_cfg();
    unsigned count = diag->fallback_calls;
    assert(gfx_pro_mov_row_lookup_hook(row) == row && diag->fallback_calls == count);
    record_mode = og ? 2 + og : hf == 1 ? 6 : 10;
    assert(gfx_pro_mov_row_lookup_hook(row) == row && diag->fallback_calls == count + !!hf);
    record_mode = 0;
}

static void test_crop_shadow(void) {
    enum { words = PRO_FMT_IMX461_SLOT_BYTES / 4 };
    const unsigned live[] = {27,29,31,33,35,37,47,49,51,53,55,57,59,61,63,81,125};
    const unsigned region[] = {1,0x17,0x0d,0xa0,8};
    uint32_t source[words], saved[words], shadow[words+1], original[words+1];
    for (unsigned i = 0; i < words; ++i) {
        source[i] = 1000+i;
        original[i] = 2000+i;
    }
    source[80] = original[80] = 0x4d;
    source[81] = 10;
    original[words] = 0xa5a55a5a;
    memcpy(saved, source, sizeof saved);
    memcpy(shadow, original, sizeof original);
    pro_format_hooks_init();
    ProFmtMovieExtManualCfg cfg = {.open_gate_mode=PRO_FMT_OG_4K_CROP_1TO1};
    pro_format_hooks_set_movie_ext_cfg(&cfg);
    uint8_t id;
    uint16_t rows, x;
    assert(!pro_format_crop4k_get_sensor_cfg(&id, &rows, &x));
    assert(id == 61 && rows == 2208 && x == 3968);
    assert(!pro_format_imx461_apply_crop4k_shadow(91, shadow, source));
    assert(!memcmp(shadow, original, sizeof original));
    assert(pro_format_movie_check_request(cfg.open_gate_mode, 0) == PRO_FMT_MOV_REJECT_MODE);
    pro_format_crop4k_set_s4_armed(1);
    assert(pro_format_crop4k_get_sensor_cfg(NULL, NULL, NULL));
    assert(!pro_format_imx461_apply_crop4k_shadow(91, NULL, source));
    assert(!pro_format_imx461_apply_crop4k_shadow(91, shadow, NULL));
    for (unsigned gain = 8; gain <= 12; ++gain) {
        original[81] = gain;
        for (unsigned request = 0; request < 256; ++request) {
            memcpy(shadow, original, sizeof original);
            unsigned eligible = request >= 91 && request <= 110;
            assert(pro_format_imx461_apply_crop4k_shadow(request, shadow, source) == eligible);
            if (!eligible) {
                assert(!memcmp(shadow, original, sizeof original));
                continue;
            }
            for (unsigned i = 0; i < words; ++i) {
                uint32_t expected = saved[i];
                for (unsigned j = 0; j < sizeof live / sizeof *live; ++j)
                    if (i == live[j]) expected = original[i];
                if ((i & 1) && i >= 9 && i <= 17) expected = region[(i-9)/2];
                assert(shadow[i] == expected);
            }
            assert(shadow[words] == original[words]);
            assert(!memcmp(source, saved, sizeof saved));
        }
    }
    /* An armed crop helper must never modify the Open Gate shadow. */
    cfg.open_gate_mode = PRO_FMT_OG_4K_3840x2880;
    cfg.crop4k_s4_armed = 1;
    pro_format_hooks_set_movie_ext_cfg(&cfg);
    assert(!pro_format_imx461_apply_crop4k_shadow(91, shadow, source));
    assert(!memcmp(shadow, original, sizeof original));
    pro_format_crop4k_set_s4_armed(0);
    pro_format_hooks_clear_movie_ext_cfg();
    puts("S03 source, vertical window, gain, 256 request IDs x 5 levels and S08 isolation passed");
}

int main(void) {
    assert(!pro_format_movie_check_request(0, 0));
    assert(pro_format_movie_reject_reason(1, 1) == PRO_FMT_MOV_REJECT_MODE);
    assert(pro_format_movie_reject_reason(255, 0) == PRO_FMT_MOV_REJECT_MODE);
    assert(pro_format_movie_reject_reason(0, UINT32_MAX) == PRO_FMT_MOV_REJECT_MODE);
    assert(!pro_format_movie_prepare_row(NULL, NULL, 1, 0));
    for (unsigned mode = 1; mode <= 2; ++mode) {
        test(mode, 0);
        test(0, mode);
    }
    test_crop_shadow();
    puts("Cinema format admission, candidate clocks, diagnostics and bitrate independence passed");
}

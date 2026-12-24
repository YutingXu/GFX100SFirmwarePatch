/* SPDX-License-Identifier: GPL-2.0-only
 * Deterministic assist checks. All state belongs to the current call.
 * The settle timer is fired by hand. Nothing here sleeps.
 */
#include "pro_psms_settle.h"
#include "pro_surround_crop.h"
#include "pro_telemetry_level_hud.h"
#include "pro_timecode_sync.h"
#include "pro_toplcd_hud.h"
#include "pro_stock_cdaf_eye5_neon.h"

typedef struct {
    uint32_t base_ticks, fires;
} TrialClock;

static uint32_t trial_ticks(uint32_t key, void *ctx) {
    return key == PRO_PSMS_EEP_SETTLE_KEY ? ((TrialClock *)ctx)->base_ticks : 0u;
}

static void trial_motion(int16_t xyz[3], void *ctx) {
    /* One 50-count jump at the first look, then a still sensor. */
    xyz[0] = ((TrialClock *)ctx)->fires ? 50 : 0;
    xyz[1] = xyz[2] = 0;
}

static void trial_settle(uint32_t d[8]) {
    TrialClock clock = {10, 0};
    ProPsmsSettleState st = {0};
    const ProPsmsSettleOps ops = {
        trial_ticks, trial_motion, 0, 0, &clock
    };
    for (unsigned i = 0; i < 4; ++i) {
        st.override_mode = PRO_PSMS_SETTLE_STOCK+i;
        d[i] = gfx_pro_psms_settle_eval(PRO_PSMS_EEP_SETTLE_KEY, &st, &ops);
    }
    clock.base_ticks = 235;
    d[4] = gfx_pro_psms_settle_eval(PRO_PSMS_EEP_SETTLE_KEY, &st, &ops);
    clock.base_ticks = 10;
    st.override_mode = PRO_PSMS_SETTLE_STEADY;
    d[5] = gfx_pro_psms_settle_eval(PRO_PSMS_EEP_SETTLE_KEY, &st, &ops);
    const ProPsmsSequence seq = {PRO_PSMS_DRIVE_SHIFT, 0, 1, 1};
    do ++clock.fires;
    while (gfx_pro_psms_settle_fire(&st, &ops, &seq) == PRO_PSMS_HOLD && clock.fires < 99);
    d[6] = clock.fires*d[5]*10;
    if (st.steady_hits != 1 || st.peak_delta != 50 || st.hook_calls != 6 || st.timeouts || st.drops)
        d[7] |= 256;
}

static void trial_framing(uint32_t d[8]) {
    ProSurroundCropRect r = {0};
    if (!pro_surround_calc_rect(960,720,PRO_ASPECT_239_100,PRO_CROP_1_00X,&r) ||
        r.fb_x0 != 0 || r.fb_y0 != 160 || r.sensor_x != 0 || r.sensor_y != 1932 ||
        !r.is_cropped) d[7] |= 256;
    d[0] = r.fb_x1 - r.fb_x0;
    d[1] = r.fb_y1 - r.fb_y0;
    d[2] = r.sensor_w;
    d[3] = r.sensor_h;
    if (!pro_surround_calc_rect(960,720,PRO_ASPECT_3_2,PRO_CROP_1_25X,&r) ||
        r.fb_x0 != 96 || r.fb_y0 != 104 || r.fb_x1 != 864 || r.fb_y1 != 616 ||
        r.sensor_x != 1164 || r.sensor_y != 1262) d[7] |= 512;
    d[4] = r.sensor_w;
    d[5] = r.sensor_h;
    if (!pro_surround_calc_rect(960,720,PRO_ASPECT_1_1,PRO_CROP_1_00X,&r) ||
        r.fb_x0 != 120 || r.fb_y0 != 0 || r.fb_x1 != 840 || r.fb_y1 != 720 ||
        r.sensor_x != 1456 || r.sensor_y || r.sensor_h != 8736) d[7] |= 1024;
    d[6] = r.sensor_w;
}

static void trial_level(uint32_t d[8]) {
    ProLevel3AxisState st;
    ProImuSample sample = {40,100,20000,100,1,1,0,0};
    pro_telem_level_init(&st);
    if (!pro_telem_level_update(&st,&sample) || st.yaw_rel_mdeg != 1000)
        d[7] |= 256;
    sample.roll_cdeg = 60;
    sample.pitch_cdeg = 20;
    if (!pro_telem_level_update(&st,&sample)) d[7] |= 512;
    d[0] = st.roll_cdeg;
    d[1] = st.pitch_cdeg;
    d[2] = st.yaw_rel_mdeg;
    d[3] = st.roll_locked | (st.pitch_locked << 1) | (st.yaw_zeroed_lock << 2);
    d[4] = st.valid_mask;
    d[5] = st.update_count;
    pro_telem_level_zero_yaw(&st);
    d[6] = st.yaw_rel_mdeg;
    /* Re-zeroing the angle during a pan preserves the sampled rate. */
    if (!st.yaw_zeroed_lock || st.prev_yaw_rate_mdps != 20000) d[7] |= 1024;
}

static void trial_clock(uint32_t d[8]) {
    ProTimecode tc = {0,0,59,29,PRO_TC_FPS_2997_DF,1,PRO_TC_RUN_REC,1};
    ProLtcFrame80 ltc = {{0}};
    d[0] = pro_tc_to_frame_count(&tc);
    pro_tc_advance_frame(&tc);
    d[1] = pro_tc_to_frame_count(&tc);
    d[2] = tc.ff;
    if (tc.hh || tc.mm != 1 || tc.ss || !pro_tc_ltc_encode_frame(&tc, &ltc))
        d[7] |= 256;
    /* Frame 00:01:00;02 in 29.97 DF, including parity and the sync pattern. */
    d[3] = ltc.bits[0] | ((uint32_t)ltc.bits[1] << 8);
    d[4] = 0;
    for (unsigned i = 64; i < 80; ++i)
        d[4] = (d[4] << 1) | ((ltc.bits[i/8] >> (i%8)) & 1u);
    for (unsigned i = 2; i < 8; ++i)
        if (ltc.bits[i] != (i == 4)) d[7] |= 512;
    tc.mm = 9; tc.ss = 59; tc.ff = 29;
    pro_tc_advance_frame(&tc);
    d[5] = pro_tc_to_frame_count(&tc);
    if (tc.hh || tc.mm != 10 || tc.ss || tc.ff) d[7] |= 1024;
    tc.hh = 23; tc.mm = 59; tc.ss = 59; tc.ff = 29;
    pro_tc_advance_frame(&tc);
    d[6] = pro_tc_to_frame_count(&tc);
    if (tc.hh || tc.mm || tc.ss || tc.ff) d[7] |= 2048;
}

static void trial_angles(uint32_t d[8]) {
    /* Tenths of a degree. Include fractional cadence and both clamp limits. */
    d[0] = gfx_pro_toplcd_calc_shutter_angle_deg10(1,48,2400);
    d[1] = gfx_pro_toplcd_calc_shutter_angle_deg10(1,50,2400);
    d[2] = gfx_pro_toplcd_calc_shutter_angle_deg10(1,100,2500);
    d[3] = gfx_pro_toplcd_calc_shutter_angle_deg10(1,60,2997);
    d[4] = gfx_pro_toplcd_calc_shutter_angle_deg10(1,12,2400);
    d[5] = gfx_pro_toplcd_calc_shutter_angle_deg10(1,100000,2400);
    d[6] = gfx_pro_toplcd_calc_shutter_angle_deg10(1,0,2400);
}

static void trial_eye_pairs(uint32_t d[8]) {
    /* Little-endian eye candidates with bounds, area, count and intensity
     * sum. Compare equal left/right and upper/lower pairs, then compare a
     * larger brighter candidate in both argument orders. */
    static const uint16_t blob[4][14] = {
        {0,10,10,17,15,24,4,0,0,0,0,0,200,0},
        {0,30,10,37,15,24,4,0,0,0,0,0,200,0},
        {0,10,22,17,27,24,4,0,0,0,0,0,200,0},
        {0,30, 7,45,18,96,4,0,0,0,0,0,400,0}
    };
    const uint8_t *first = (const uint8_t *)blob[0];
    d[6] = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t *other = (const uint8_t *)blob[i < 3 ? i+1 : 3];
        uint16_t flags[2] = {0,0};
        gfx_eye5_classify_pair_q16(i < 3 ? first : other,
                                   i < 3 ? other : first, flags, 100);
        if (i < 3) {
            d[2*i] = flags[0];
            d[2*i+1] = flags[1];
        } else if (flags[0] != d[5] || flags[1] != d[4]) d[7] |= 256;
        if (flags[0] && flags[1]) ++d[6];
    }
}

uint32_t pro_trial_assist(uint32_t option, uint32_t detail[8]) {
    static const uint16_t expected[6][7] = {
        {10,25,40,60,250,5,350},
        {960,400,11648,4872,9318,6212,8736},
        {50,60,3000,1,3,2,0},
        {1799,1800,2,1026,16381,17982,0},
        {1800,1728,900,1798,3600,1,1800},
        {515,517,536,552,9731,6661,4}
    };
    if (!detail || !option || option > 6) return 0;
    detail[7] = 0;
    switch (option) {
        case 1: trial_settle(detail); break;
        case 2: trial_framing(detail); break;
        case 3: trial_level(detail); break;
        case 4: trial_clock(detail); break;
        case 5: trial_angles(detail); break;
        case 6: trial_eye_pairs(detail); break;
    }
    for (unsigned i = 0; i < 7; ++i)
        if (detail[i] != expected[option-1][i]) detail[7] |= 1u << i;
    return !detail[7];
}

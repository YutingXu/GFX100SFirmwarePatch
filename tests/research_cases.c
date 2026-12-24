// SPDX-License-Identifier: GPL-2.0-only
// The research prototypes define private types in each C file. Compile this
// file once per module to exercise those types without duplicating its ABI.
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
enum { SIDE = 64, N = SIDE * SIDE };

#if defined(CASE_PIXEL)
#include "pro_pixelshift_skin_neon.c"
static u16 raw[4][N], rgb[N * 3];

int test_9(void) {
    for (int i = 0; i < N; i++)
        for (int j = 0; j < 4; j++) raw[j][i] = 1200;
    CHECK(!gfx_neon_pixelshift_4shot_merge(raw[0], raw[1], raw[2], raw[3], SIDE, SIDE, 100, rgb));
    for (int i = 0; i < 3*N; i++) CHECK(rgb[i] == 1200);
    raw[1][0] = 12000;
    CHECK(gfx_neon_pixelshift_4shot_merge(raw[0], raw[1], raw[2], raw[3], SIDE, SIDE, 100, rgb) == 2);
    CHECK(rgb[1] == 1200);
    return 0;
}

int test_10(void) {
    static u8 ref[N], cur[N];
    static u32 a[6][N];
    BayerDrizzleState s = {a[0], a[1], a[2], a[3], a[4], a[5], SIDE, SIDE, 0};
    for (int i = 0; i < N; i++) {
        ref[i] = (i*i + 17*i + 23*(i/SIDE)) & 255;
        if (i > SIDE) cur[i] = ref[i-SIDE-1];
        raw[0][i] = 1500;
    }
    i32 dx, dy;
    gfx_neon_estimate_subpixel_shift(ref, cur, SIDE, SIDE, 3, &dx, &dy);
    CHECK(dx == 256 && dy == 256);
    for (int i = 0; i < 8; i++)
        CHECK(gfx_neon_bayer_drizzle_step(&s, raw[0], raw[0], (i&1)*256 - (i>>2)*128, (i&2)*128 - (i>>2)*128, 200));
    gfx_neon_bayer_drizzle_resolve(&s, rgb);
    CHECK(s.frame_count == 8);
    for (int i = 0; i < 3*N; i++) CHECK(rgb[i] == 1500);
    return 0;
}

#elif defined(CASE_BRACKET)
#include "pro_surround_livend_neon.c"
int test_13(void) {
    ProPsBracketConfig cfg = {.combo_mode=PS_COMBO_FOCUS_AE_4SHOT, .focus_slices=2,
                              .ae_slices=3, .spi0_step_ticks=10};
    ProPsBracketState s;
    ProPsBracketCmd c;
    CHECK(gfx_pro_ps_bracket_init(&s, &cfg) && s.total_shots == 24);
    const unsigned events[] = {0, PS_EVT_FOCUS_SETTLED, PS_EVT_AE_APPLIED,
        PS_EVT_IBIS_SETTLED, PS_EVT_TIMER_EXPIRED, PS_EVT_SHOT_DONE, PS_EVT_HOME_DONE};
    unsigned event = PS_EVT_START, triggers = 0;
    for (int i = 0; i < 128; i++) {
        gfx_pro_ps_bracket_step(&s, event, &c);
        if (c.cmd_type == PS_CMD_COMPLETE) break;
        CHECK(c.cmd_type && c.cmd_type <= PS_CMD_RETURN_HOME);
        if (c.cmd_type == PS_CMD_TRIGGER_SHUTTER) {
            CHECK(c.ps_subshot_idx == triggers % 4);
            triggers++;
        }
        event = events[c.cmd_type];
    }
    CHECK(c.cmd_type == PS_CMD_COMPLETE && triggers == 24 && s.shots_done == 24);
    return 0;
}

#elif defined(CASE_STACK)
#include "computational_pro_neon.c"
int test_14(void) {
    static u8 src[N*3], dst[N*3], y[N], dark[N*3];
    static u32 num[N*3], den[N];
    static u16 ring[SIDE*6];
    for (int i = 0; i < N*3; i++) src[i] = 40;
    CHECK(gfx_neon_focus_stack_pro_accum(src,y,num,den,ring,SIDE,SIDE,1) == N);
    for (int i = 0; i < N; i++) y[i] = (i/2) & 1 ? 255 : 0;
    for (int i = 0; i < N*3; i++) { src[i] = 200; dark[i] = 20; }
    CHECK(gfx_neon_focus_stack_pro_accum(src,y,num,den,ring,SIDE,SIDE,0) == N);
    CHECK(gfx_neon_focus_stack_pro_resolve(num,den,dst,N) == N);
    CHECK(dst[3*(N/2+32)] > 120);
    gfx_neon_star_trail_step(src,dark,0,dst,3*N,0,1);
    CHECK(dst[0] == 180);
    for (int i = 0; i < N*3; i++) src[i] = 0;
    gfx_neon_star_trail_step(src,dark,0,dst,3*N,256,0);
    CHECK(dst[0] == 180);
    gfx_neon_star_trail_step(src,dark,0,dst,3*N,128,0);
    CHECK(dst[0] == 90);
    return 0;
}

#elif defined(CASE_COLOR)
#include "pro_gen5_color_lut_neon.c"
static u8 src[3*N], dst[3*N];
int test_23(void) {
    PostShotEyeCheckResult flat, detail;
    CHECK(gfx_neon_postshot_eye_check_rgb8(src,SIDE,SIDE,32,32,16,&flat));
    CHECK(flat.is_blink);
    for (int i = 0; i < N; i++)
        for (int c = 0; c < 3; c++) src[3*i+c] = (i/2 ^ (i/SIDE)/2) & 1 ? 220 : 5;
    CHECK(gfx_neon_postshot_eye_check_rgb8(src,SIDE,SIDE,32,32,16,&detail));
    CHECK(detail.sharpness_q8 > flat.sharpness_q8);
    CHECK(!detail.is_blink && detail.blink_score_q8 < flat.blink_score_q8);
    return 0;
}
extern int check_breathing(void);
int test_27(void) {
    Gen5FocusMeterState m;
    TStopResult t;
    CHECK(check_breathing());
    for (int i = -1; i <= 1; i++) {
        gfx_pro_focus_meter_eval(i*1024,255,48,&m);
        CHECK(m.state == (u32)(i+1) && m.needle_pos == i*100);
    }
    CHECK(gfx_pro_tstop_calc(280,0,200,1,&t) > 280);
    CHECK(t.transmittance_x10 == 862 && t.t_with_nd_x100 > t.t_num_x100);
    return 0;
}
extern int check_scopes(void);
int test_28(void) {
    ElZoneEttrResult low, high;
    gfx_neon_el_zone_and_ettr_rgb8(src,dst,SIDE,SIDE,32,32,0,&low);
    for (int i = 0; i < 3*N; i++) src[i] = 255;
    gfx_neon_el_zone_and_ettr_rgb8(src,dst,SIDE,SIDE,32,32,0,&high);
    CHECK(high.spot_luma_q8 > low.spot_luma_q8 && high.spot_el_zone_idx > low.spot_el_zone_idx);
    CHECK(high.ettr_rec_ev_x100 < low.ettr_rec_ev_x100);
    return check_scopes();
}

#elif defined(CASE_EVF)
#include "evf_cinema_neon.c"
int check_scopes(void) {
    enum { P = 320*120 };
    static u8 src[2*P], dst[2*P], y[P];
    static EvfTelemetry t;
    EvfConfig c = {EVF_FLAG_HISTOGRAM | EVF_FLAG_PEAKING | EVF_FLAG_ZEBRA |
        EVF_FLAG_WAVEFORM | EVF_FLAG_VECTORSCOPE,320,120,20,225,0,0};
    for (int i = 0; i < P*2; i += 4) {
        src[i] = src[i+1] = (i & 4) ? 255 : 0;
        src[i+2] = src[i+3] = 128;
    }
    gfx_evf_cinema_process(src,dst,y,&t,&c);
    // Scopes sample every other row and the first luma in each pixel pair.
    CHECK(t.hist_y[0] == P/8 && t.hist_y[255] == P/8 && t.peak_px && t.clip_high_px);
    unsigned wave = 0, vec = 0;
    for (int i = 0; i < 96*160; i++) wave += t.waveform[i];
    for (int i = 0; i < 96*96; i++) vec += t.vectorscope[i];
    CHECK(wave == P/4 && vec == P/4);
    c.flags = EVF_FLAG_ZEBRA;
    gfx_evf_cinema_process(src,dst,y,&t,&c);
    CHECK(dst[4] == 20 && dst[5] == 255);
    c.flags = EVF_FLAG_FALSE_COLOR;
    gfx_evf_cinema_process(src,dst,y,&t,&c);
    CHECK(dst[4] != src[4]);
    return 0;
}

#elif defined(CASE_CINEMA)
#include "pro_cinema_ibis_hud.c"
int check_breathing(void) {
    return gfx_pro_breathing_crop_q12(4096,2048) == 4096 &&
           gfx_pro_breathing_crop_q12(0,2048) == 4424;
}
int test_24(void) {
    ProShutterTiming t = {.fps_milli=25000, .v_total_lines=3600, .angle_deg10=1800};
    CHECK(gfx_pro_shutter_compute(&t) == 1800 && t.out_shutter_us == 20000);
    t.angle_deg10 = 1;
    CHECK(gfx_pro_shutter_compute(&t) == 56);
    t.angle_deg10 = 3600;
    CHECK(gfx_pro_shutter_compute(&t) == 3596);
    t.synchro_hz10 = 1000;
    CHECK(gfx_pro_shutter_compute(&t) == 900 && t.out_shutter_us == 10000);
    return 0;
}
int test_30(void) {
    ProKeystoneGeom g;
    static u8 src[3*N], dst[3*N];
    for (int i = 0; i < 3*N; i++) src[i] = 87;
    CHECK(gfx_pro_keystone_compute(SIDE,SIDE,100,20,45,&g));
    CHECK(g.retained_area_pct < 100 && g.retained_area_pct > 0);
    CHECK(gfx_pro_keystone_warp_rgb8(src,dst,SIDE,SIDE,&g) == N && dst[N] == 87);
    ProIbisAutoHorizon h = {0};
    for (int i = 0; i < 32; i++) gfx_pro_ibis_auto_horizon_step(&h,100,1);
    CHECK(!h.engaged && h.applied_bias_q8 == -384 && h.last_spi2_frame);
    h.max_roll_deg10 = 20;
    for (int i = 0; i < 64; i++) gfx_pro_ibis_auto_horizon_step(&h,-100,1);
    CHECK(h.applied_bias_q8 == 512 && (h.last_spi2_frame >> 16) == 512);
    for (int i = 0; i < 64; i++) gfx_pro_ibis_auto_horizon_step(&h,10,1);
    CHECK(h.engaged && !h.residual_roll_deg10);
    ProStabilityTarget s = {0};
    for (int i = 0; i < 4; i++) gfx_pro_stability_target_update(&s,0,0);
    CHECK(s.ready_to_fire);
    return 0;
}

#elif defined(CASE_LCD)
#include "imx461_pro_unlock.c"
int test_26(void) {
    static volatile u32 regs[1024];
    const u32 height[] = {1080,812,720,600,540};
    for (int i = 0; i <= 4; i++) {
        u32 box = gfx_pro_lcdc1_set_desqueeze(regs,1920,1080,1920,1080,i);
        CHECK((box & 65535) == height[i]);
        CHECK(regs[LCDC_VID_DST_SIZE/4] == (height[i]<<16 | 1920));
        CHECK(regs[LCDC_VID_DST_POS/4] == (box & 0xffff0000));
    }
    return 0;
}

// These 34-bit addresses are arithmetic inputs only. No translated DMA.
int check_ring(void) {
    const u32 slots[] = {2, 3, 4, 8};
    const u64 base = 1ULL << 32;
    PreShotRing r;
    CHECK(!gfx_pro_preshot_init(&r, 2, base, 4096));
    for (int i = 0; i < 4; i++) {
        u32 usable = gfx_pro_preshot_init(&r, slots[i], base, 1ULL << 31);
        CHECK(usable && usable + 1 == r.capacity && !r.count);
        CHECK(!(r.frame_bytes & 4095) && r.pool_bytes == 0x60000000);
        for (u32 k = 1; k <= r.capacity; k++) {
            u64 next = gfx_pro_preshot_push_irq(&r);
            CHECK(next == base + (u64)(k % r.capacity) * r.frame_bytes);
            CHECK(next + r.frame_bytes <= base + r.pool_bytes);
        }
        CHECK(!r.write_idx && r.count == usable);
    }
    return 0;
}

#elif defined(CASE_FORMAT)
#include "pro_format_hooks.c"
extern int check_ring(void);
int test_31(void) {
    // FMT_MOV_EXT lives in the runner's zero-filled guest memory.
    ProFmtManualCfg still = {0};
    pro_format_hooks_set_manual_cfg(&still);
    CHECK(gfx_pro_still_req_select_hook(1,&still,0) == 1);
    CHECK(gfx_pro_es_fps_timer_hook(115,3,0) == 115);
    still.lsraw_mode = PRO_FMT_LSRAW_MODE_FAST_12B;
    pro_format_hooks_set_manual_cfg(&still);
    CHECK(gfx_pro_still_req_select_hook(1,&still,0) == 41);
    CHECK(gfx_pro_still_req_select_hook(21,&still,0) == 41);
    CHECK(gfx_pro_still_req_select_hook(1,&still,1) == 1);
    CHECK(gfx_pro_still_req_select_hook(1,0,0) == 1);
    CHECK(gfx_pro_still_req_select_hook(61,&still,0) == 61);
    CHECK(gfx_pro_es_fps_timer_hook(115,3,0) == 1);
    CHECK(gfx_pro_es_fps_timer_hook(115,3,1) == 115);
    CHECK(gfx_pro_es_fps_timer_hook(115,2,0) == 115);
    CHECK(gfx_pro_es_fps_timer_hook(501,3,0) == 501);

    enum { WORDS = PRO_FMT_IMX461_SLOT_BYTES / 4 };
    static uint32_t shadow[WORDS+1], source[WORDS];
    for (unsigned i = 0; i < WORDS; i++) source[i] = 1000+i;
    shadow[WORDS] = 0xabcdef;
    ProFmtMovieExtManualCfg movie = {.open_gate_mode=PRO_FMT_OG_4K_CROP_1TO1};
    pro_format_hooks_set_movie_ext_cfg(&movie);
    CHECK(!pro_format_imx461_apply_crop4k_shadow(91,shadow,source));
    pro_format_crop4k_set_s4_armed(1);
    CHECK(!pro_format_imx461_apply_crop4k_shadow(90,shadow,source));
    CHECK(!shadow[9] && !shadow[0]);
    CHECK(pro_format_imx461_apply_crop4k_shadow(61,shadow,source));
    CHECK(!shadow[0] && shadow[9] == 1);
    CHECK(pro_format_imx461_apply_crop4k_shadow(91,shadow,source));
    const unsigned live[] = {27,29,31,33,35,37,47,49,51,53,55,57,59,61,63,125};
    const unsigned roi[] = {1,0x17,0x0d,0xa0,8};
    for (unsigned i = 0; i < WORDS; i++) {
        unsigned expected = 1000+i;
        CHECK(source[i] == expected);
        for (unsigned j = 0; j < 16; j++) if (live[j] == i) expected = 0;
        if (i >= 9 && i <= 17 && (i & 1)) expected = roi[(i-9)/2];
        CHECK(shadow[i] == expected);
    }
    CHECK(shadow[WORDS] == 0xabcdef);
    return check_ring();
}

#elif defined(CASE_FN)
#include "pro_fn_bulb_snap.c"
static u32 fb[640*480];
int test_68(void) {
    ProBulbTimer t;
    ProBulbCmd c;
    for (unsigned duration = 1; duration <= 59940; duration += 59939) {
        gfx_pro_bulb_init(&t,duration,0,0);
        CHECK(gfx_pro_bulb_start(&t,&c) && c.cmd_type == BULB_CMD_OPEN_SHUTTER);
        CHECK(gfx_pro_bulb_draw_osd_abgr(fb,640,640,480,&t,0));
        gfx_pro_bulb_tick_ms(&t,duration*1000-1,&c);
        CHECK(c.shutter_open && t.remaining_ms == 1);
        gfx_pro_bulb_tick_ms(&t,1,&c);
        CHECK(!c.shutter_open && c.cmd_type == BULB_CMD_CLOSE_SHUTTER);
    }
    return 0;
}
int test_74(void) {
    ProSnapConfig cfg = {50,80,36,400,0,1000,50,SNAP_PRESET_HYPER,1};
    ProSnapResult r;
    CHECK(gfx_pro_snap_compute(&cfg,&r) && r.is_hyperfocal);
    CHECK(r.snap_dist_mm == r.hyperfocal_mm && r.snap_dist_mm > 8700 && r.snap_dist_mm < 8750);
    ProMfGuideState m = {260,180,380,300,0,18,255,1,0};
    CHECK(gfx_pro_mf_3arrow_draw_osd_abgr(fb,640,640,480,&m,0) == MF_GUIDE_LOCKED);
    m.defocus_q8 = -256;
    CHECK(gfx_pro_mf_3arrow_draw_osd_abgr(fb,640,640,480,&m,0) == MF_GUIDE_FRONT_FOCUS);
    m.defocus_q8 = 256;
    CHECK(gfx_pro_mf_3arrow_draw_osd_abgr(fb,640,640,480,&m,0) == MF_GUIDE_BACK_FOCUS);
    CHECK(gfx_pro_rec_tally_draw_osd_abgr(fb,640,640,480,61,1,0));
    CHECK(fb[320] && fb[320] == fb[3*640+320] && fb[320] != fb[4*640+320]);
    return 0;
}
#endif

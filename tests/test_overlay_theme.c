/* SPDX-License-Identifier: GPL-2.0-only
 * cc -DPRO_PB_HOST_TEST -ffunction-sections -Wl,-dead_strip -Ipayload/src tests/test_overlay_theme.c payload/src/pro_playback_fs_accel.c payload/src/pro_telemetry_level_hud.c -o /tmp/test_theme && /tmp/test_theme
 * On ELF hosts use -Wl,--gc-sections in place of -Wl,-dead_strip.
 * The INFO film tile, the playback frames, the level display and the shared text in the normal, Smoked Slate and
 * Starlight themes, on the rear screen and in the viewfinder. */
#include <stdio.h>
#include "pro_osd_abgr_hook.c"
#include "pro_live_tint.h"
#include "pro_telemetry_level_hud.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static int W = 1024, H = 768;
static u32 fb[1280 * 960];
static int theme;
/* Dark box, its label and text: the greys of theme 1, and what the other themes make of them. */
static const u8 k_tile[3][3][3] = {
    { { 55, 55, 55 }, { 110, 110, 110 }, { 160, 160, 160 } },
    { { 52, 62, 80 }, { 110, 110, 110 }, { 160, 160, 160 } },
    { { 55, 8, 0 }, { 93, 14, 0 }, { 217, 85, 60 } } };
u32 gfx_pro_hook_theme_palette(u32 entry, u32 chan) {
    int k = entry == UI_PAL_TILE ? 0 : entry == UI_PAL_TILE_LABEL ? 1 : entry == UI_PAL_TILE_INK ? 2 : -1;
    assert(k >= 0 && chan < 3u);
    return k_tile[theme][k][chan];
}
u8 gfx_pro_ui_get_starlight(void) { return theme == 2; }

static u32 px(const u8 *c) { return abgr(c[0], c[1], c[2], 255); }
static void stock_tile(void) {
    memset(fb, 0, sizeof fb);
    osd_fill_rect(fb, W, W, H, 426, 512, 73, 58, px(k_tile[theme][1]));
    osd_fill_rect(fb, W, W, H, 499, 512, 109, 58, px(k_tile[theme][0]));
}
static int count(u32 rgb, int x0, int y0, int x1, int y1) {
    int n = 0;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) n += (fb[y * W + x] & 0xFFFFFF00u) == (rgb & 0xFFFFFF00u);
    return n;
}
static void save(const char *name) {
    FILE *f = fopen(name, "wb");
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (int i = 0; i < W * H; i++) { u8 c[3] = { fb[i] >> 24, fb[i] >> 16, fb[i] >> 8 }; fwrite(c, 1, 3, f); }
    fclose(f);
}

static int night(void) {          /* nothing green or blue */
    for (int i = 0; i < W * H; i++) if ((fb[i] >> 24) < ((fb[i] >> 16) & 255u) || (fb[i] >> 24) < ((fb[i] >> 8) & 255u)) return 0;
    return 1;
}

/* The one text routine: size, edges of the screen, shadow and the symbols. */
static void letters(void) {
    static const char all[] = "READY 0123456789 +-./:%()!^~*";
    for (int dot = 1; dot <= 3; dot++) {
        const ProOverlay o = { fb, W, W, H };
        memset(fb, 0, sizeof fb);
        u32 n = pro_overlay_text(&o, 20, 30, all, dot, 0xFFFFFFFFu, 0u);
        int w = pro_text_width(all, dot), x1 = 0, y1 = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (fb[y * W + x]) {
            assert(x >= 20 && y >= 30); n--; if (x > x1) x1 = x; if (y > y1) y1 = y; }
        assert(!n && x1 == 20 + w - 1 && y1 == 30 + 7 * dot - 1);
        /* Cut off at every edge, and with a shadow. Bounds are checked by -fsanitize=address. */
        static const int at[][2] = { { -9, -5 }, { 1270, 955 }, { -400, 20 }, { 5, 958 }, { 1020, -3 } };
        for (int i = 0; i < 5; i++) (void)pro_overlay_text(&o, at[i][0], at[i][1], all, dot, 0xFFFFFFFFu, 0xFFu);
    }
    assert(pro_text_width("", 2) == 0 && pro_text_dot(1024) == 2 && pro_text_dot(1280) == 3);
}

/* Battery, temperature and level: only roles, and only red in Starlight. */
static void status(const char *dir) {
    ProPowerThermalSample p = { .soc_pct = 78, .gauge_valid = 1, .batt_sts = 1, .bat_temp_valid = 1, .bat_temp_c = 31 };
    ProLevel3AxisState l = { .valid_mask = 1, .roll_cdeg = -12340, .pitch_cdeg = 1200 };
    char last[3] = { 0 };
    ProOsdCanvas c = { .fb = fb, .width = (u32)W, .height = (u32)H, .stride_px = (u32)W };
    ProHudRenderResult out;
    for (int warn = 0; warn < 3; warn++) {
        memset(fb, 0, sizeof fb);
        p.pwb_hw_warn = (u8)warn; l.pitch_locked = warn == 2; if (warn) l.roll_cdeg = 0; l.roll_locked = warn == 2;
        assert(pro_telem_level_render(&c, &p, &l, 7u, &out) == 3u);
        if (theme == 2) assert(night());
        if (theme == 0) {
            assert(!!count(UI_C_WARN, 0, 0, W, H) == (warn == 1) && !!count(UI_C_ALERT, 0, 0, W, H) == (warn == 2));
            assert(!!count(UI_C_LOCKED, 0, 0, W, H) == (warn == 2));
        }
        if (dir) { char n[256]; snprintf(n, sizeof n, "%s/status-%d-%d-%d.ppm", dir, W, theme, warn); save(n); }
        /* A battery warning beside a body warning changes the line, so neither is hidden. */
        static u32 one[1280 * 960];
        memcpy(one, fb, sizeof fb);
        p.bat_hw_warn = (u8)warn; memset(fb, 0, sizeof fb);
        (void)pro_telem_level_render(&c, &p, &l, 7u, &out);
        last[warn] = memcmp(one, fb, sizeof fb) != 0; p.bat_hw_warn = 0;
        /* the zones that the hook cleans hold every pixel */
        for (u32 i = 0; i < out.rect_count; i++) osd_fill_rect(fb, W, W, H, out.rects[i].x, out.rects[i].y, out.rects[i].w, out.rects[i].h, 0);
        for (int i = 0; i < W * H; i++) assert(!fb[i]);
    }
    assert(!last[0] && last[1] && last[2]);
}

static void roles(void) {
    static const u32 in[7] = { UI_C_TEXT, UI_C_QUIET, UI_C_ACTIVE, UI_C_LOCKED, UI_C_WARN, UI_C_ALERT, UI_C_BACK },
                     red[7] = { 0xC0403000u, 0x92302400u, 0xB0302600u, 0xFF765C00u, 0xF4564200u, 0xE0302600u, 0 };
    for (int i = 0; i < 7; i++) for (u32 a = 0; a < 256; a++) assert(pro_live_tint(in[i] | a) == ((theme == 2 ? red : in)[i] | a));
}

int main(int argc, char **argv) {
    char name[256];
    letters();
    for (int evf = 0; evf < 2; evf++) {
    W = evf ? 1280 : 1024; H = evf ? 960 : 768;
    for (theme = 0; theme < 3; theme++) {
        roles();
        status(argc > 1 ? argv[1] : 0);
        stock_tile();
        osd_stamp_fsim_info_tile(fb, 0, W, W, H, 426, 499, 512, 1);
        assert(count(px(k_tile[theme][2]), 520, 520, 590, 565) > 20);         /* solid letters */
        assert((fb[518 * W + 505] & 255u) == fsim_tag_alpha(1));              /* marked as ours */
        assert(count(px(k_tile[theme][0]), 505, 518, 600, 566) > 2000);       /* the box keeps its colour */
        u32 before = fb[530 * W + 550];
        osd_stamp_fsim_info_tile(fb, 0, W, W, H, 426, 499, 512, 2);           /* another film over ours */
        assert((fb[518 * W + 505] & 255u) == fsim_tag_alpha(2)); (void)before;
        if (argc > 1) { snprintf(name, sizeof name, "%s/info-%d.ppm", argv[1], theme); save(name); }

        memset(fb, 0, sizeof fb);
        osd_stamp_fsim_info_tile(fb, 0, W, W, H, 426, 499, 512, 1);
        assert(count(0, 0, 0, W, H) == W * H);                                /* no tile, nothing drawn */

        ProPbFocusMeta m; ProPbViewport vp; ProPbOsdRect r[9];
        static const int kAt[5][2] = { { 5824, 4368 }, { 60, 60 }, { 11600, 60 }, { 60, 8700 }, { 11600, 8700 } };
        for (int at = 0; at < 5; at++) {
            memset(&m, 0, sizeof m); memset(fb, 0, sizeof fb);
            m.valid = 1; m.img_w = 11648; m.img_h = 8736; m.orientation = 1; m.af_mode = 256;
            m.has_focus_pixel = 1; m.focus_x = kAt[at][0]; m.focus_y = kAt[at][1]; m.af_point_size = 1; m.selected_idx = 0;
            m.face_count = 1; m.boxes[0].kind = PRO_PB_ELEM_LEFT_EYE; m.boxes[0].selected = 1;
            int ex = kAt[at][0] < 400 ? 0 : kAt[at][0] - 300, ey = kAt[at][1] < 400 ? 0 : kAt[at][1] - 300;
            m.boxes[0].left = ex; m.boxes[0].top = ey; m.boxes[0].right = ex + 300; m.boxes[0].bottom = ey + 300;
            gfx_pro_pb_compute_aspect_viewport(&m, W, H, W, PRO_PB_FOCUS_AF_FACE_EYE, &vp);
            i32 n = gfx_pro_play_draw_focus_overlay(fb, &m, &vp, r, 9);
            assert(n == 2);
            if (argc > 1 && at == 0) { snprintf(name, sizeof name, "%s/play-%d-%d.ppm", argv[1], W, theme); save(name); }
            assert(count(pro_live_tint(UI_C_LOCKED), 0, 0, W, H) > 100);
            if (theme == 2) assert(night());
            /* the area that the hook cleans covers every pixel */
            for (int i = 0; i < n; i++)
                osd_fill_rect(fb, W, W, H, r[i].x0 - PRO_PB_TAG_ROOM_X(W), r[i].y0 - PRO_PB_TAG_ROOM_Y(W),
                              r[i].x1 - r[i].x0 + 2 * PRO_PB_TAG_ROOM_X(W) + 1, r[i].y1 - r[i].y0 + 2 * PRO_PB_TAG_ROOM_Y(W) + 1, 0);
            for (int i = 0; i < W * H; i++) assert(!fb[i]);
        }
    }
    }
    puts("overlay themes pass");
}

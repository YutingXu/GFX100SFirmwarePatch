#include <stdio.h>
/* SPDX-License-Identifier: GPL-2.0-only
 * Run with ASSETS=0 (absent), 1 (valid), 2 (damaged curve).
 * cc -DPRO_HWLUT_HOST_TEST -DASSETS=1 -Ipayload/src tests/test_hwlut_live.c \
 *    payload/src/pro_hw_lut_rawconv.c payload/src/pro_cinema_log_luts.c \
 *    payload/src/pro_natural_color_isp.c -o /tmp/test_hwlut_live
 */
#include "pro_hw_lut_rawconv.h"
#include "pro_cinema_log_luts.h"
#include "pro_natural_color_isp.h"
#include <assert.h>
#include <string.h>

#ifndef ASSETS
#define ASSETS 1
#endif
_Alignas(64) const uint16_t g_pro_user_cube[16384] = { 99, 123, 345, [16382] = 4095 };
const uint32_t g_pro_user_cube_present = ASSETS != 0;
/* FLOG v1, 1024 10-bit samples. Only the white endpoint is nonzero.
 * Flipping one payload bit preserves the length and breaks its CRC. */
const uint8_t g_pro_user_flog[2080] = {
    'F','L','O','G', 1,2,9,18,9,1,0,0, 0,8,0,0, 86,22,197,251,
    0,0,128,63, 0,0,0,0, 40,106,64,122,
    [2078] = ASSETS == 2 ? 254 : 255, [2079] = 3
};
const uint32_t g_pro_user_flog_size = ASSETS ? 2080 : 0;
/* pro_picture.c has its own replay in tests/replay_picture.py. */
void pro_picture_ccm(uint8_t *out, const uint8_t *cfg) { (void)out; (void)cfg; }
void pro_picture_tone(const uint8_t *cfg, uint8_t *out) { (void)cfg; (void)out; }
static uint32_t film, log_mode, custom;
static uint32_t get_custom(void) { return custom; }
static uint32_t get_film(void) { return film; }
static uint32_t get_log(void) { return log_mode; }
static void stock(const void *ctx, uint32_t lv, uint8_t *bypass, uint8_t *id) {
    (void)ctx;
    *bypass = 1;
    *id = 2 + lv;
}

static const uint16_t *route(uint32_t active) {
    void *first = NULL;
    for (uint32_t lv = 0; lv <= 1; ++lv) {
        uint8_t bypass = 255, id = 255;
        gfx_pro_hwlut_live_film_sim_to_lut(NULL, lv, &bypass, &id);
        assert(bypass == !active && id == (active ? 4 : 2 + lv));
        void *ptr = NULL;
        assert(gfx_pro_hwlut_live_get_ptr(&ptr, id));
        if (!active) {
            assert((uintptr_t)ptr == PRO_HWLUT_STOCK_LUT_BASE + id * PRO_HWLUT_SLOT_BYTES);
            assert(!gfx_pro_hwlut_live_get_ptr(&ptr, 4));
        } else {
            assert(ptr && (!lv || ptr == first));
            first = ptr;
        }
    }
    return first;
}

/* NATURAL tables are built at the exact white balance, stay put below a move of 64 and yield to Log. */
static void test_natural(void) {
    static uint16_t expected[16384];
    static uint8_t cfg[0x400];
    uint8_t bypass, id;
    void *ptr, *kept;
    for (film = PRO_NATCOLOR_STD; film <= PRO_NATCOLOR_REPRO; ++film) {
        pro_natcolor_build_unity_lut(expected, film == PRO_NATCOLOR_REPRO, 1024);
        assert(!memcmp(route(1), expected, sizeof expected) && gfx_pro_natcolor_mode() == film);
        for (unsigned i = 0; i < 16; ++i)
            for (unsigned c = 0; c < 3; ++c) assert(expected[i * 273 * 4 + c] == i * 273);
        const uint16_t warm[3] = {440, 1024, 1024};
        memcpy(cfg + 0xa8, warm, sizeof warm);
        gfx_pro_hwlut_live_film_sim_to_lut(cfg, 1, &bypass, &id);
        assert(!bypass && id == 4 && gfx_pro_hwlut_live_get_ptr(&ptr, id));
        pro_natcolor_build_unity_lut(expected, film == PRO_NATCOLOR_REPRO, 0);
        assert(!memcmp(ptr, expected, sizeof expected));
        /* The table was built at 0. Red 477 is 62 of 1024 and keeps it, 478 is 64 and rebuilds. */
        const uint16_t near = 477, moved = 478;
        memcpy(cfg + 0xa8, &near, 2);
        assert(pro_natcolor_wb_alpha_q10(cfg) == 62);
        gfx_pro_hwlut_live_film_sim_to_lut(cfg, 0, &bypass, &id);
        assert(gfx_pro_hwlut_live_get_ptr(&kept, id) && kept == ptr);
        memcpy(cfg + 0xa8, &moved, 2);
        gfx_pro_hwlut_live_film_sim_to_lut(cfg, 0, &bypass, &id);
        pro_natcolor_build_unity_lut(expected, film == PRO_NATCOLOR_REPRO, 64);
        assert(gfx_pro_hwlut_live_get_ptr(&kept, id) && kept != ptr && !memcmp(kept, expected, sizeof expected));
        log_mode = 1;
        assert(!gfx_pro_natcolor_mode());
        log_mode = 0;
    }
    film = 0;
    assert(!gfx_pro_natcolor_mode());
}

static int32_t parse(const char *head, uint32_t dim, uint16_t *lut) {
    ProCubeStream st;
    char line[64];
    int32_t rc = pro_cube_stream_init(&st, lut);
    if (!rc) rc = pro_cube_stream_feed(&st, head, strlen(head));
    for (uint32_t b = 0; b < dim; ++b)
        for (uint32_t g = 0; g < dim; ++g)
            for (uint32_t r = 0; r < dim && !rc; ++r) {
                double top = dim - 1;
                rc = pro_cube_stream_feed(&st, line, snprintf(line, sizeof line, "%.6f %.6f %.6f\r\n", r / top, g / top, b / top));
            }
    return rc ? rc : pro_cube_stream_finish(&st, NULL);
}

/* Files as other programs write them. An identity file of any size must come out as the identity. */
static void test_cube_files(void) {
    static uint16_t lut[16384], same[16384];
    char head[160];
    pro_hwlut_build_identity(same);
    for (uint32_t dim = 2; dim <= 70; ++dim) {
        snprintf(head, sizeof head, "# made elsewhere\nLUT_3D_SIZE %u\n", dim);
        int32_t rc = parse(head, dim, lut);
        if (dim < 16 || dim > 65) { assert(rc == PRO_CUBE_ERR_UNSUPPORTED_DIM); continue; }
        assert(!rc);
        for (uint32_t i = 0; i < 16384; ++i) assert(lut[i] <= same[i] + 1 && same[i] <= lut[i] + 1);
    }
    assert(!parse("LUT_3D_SIZE 33\nLUT_3D_INPUT_RANGE 0.0 1.0\n", 33, lut));
    assert(!parse("LUT_3D_SIZE 33\nLUT_3D_INPUT_RANGE 0.0000000000 1.0000000000 # full\n", 33, lut));
    assert(!parse("\xEF\xBB\xBFTITLE \"x\"\nLUT_3D_SIZE 32\n", 32, lut));
    assert(!parse("\xEF\xBB\xBFLUT_3D_SIZE 32\n", 32, lut));
    assert(parse("LUT_3D_SIZE 33\nLUT_3D_INPUT_RANGE -1 1\n", 33, lut) == PRO_CUBE_ERR_SYNTAX);
    assert(parse("LUT_3D_SIZE 33\nLUT_3D_INPUT_RANGE 0\n", 33, lut) == PRO_CUBE_ERR_SYNTAX);
    assert(parse("LUT_3D_SIZE 33\nLUT_IN_VIDEO_RANGE\n", 33, lut) == PRO_CUBE_ERR_SYNTAX);
    assert(parse("LUT_3D_SIZE 33\n\xEF\xBB\xBFTITLE x\n", 33, lut) == PRO_CUBE_ERR_SYNTAX);
}

/* The LUT from the card. tests/test_card_load.c covers the reading. */
static void test_card(void) {
    static uint16_t one[16384], two[16384];
    film = 4;
    route(0);
    gfx_pro_hwlut_set_card_lut(one);
    assert(route(1) == one);
    gfx_pro_hwlut_set_card_lut(two);
    assert(route(1) == two);
    film = 1;
    assert(route(1) != two);
    film = 4;
    assert(route(1) == two);
}

/* Independently reconstruct each channel of the former dense matrix path.
 * Exercise a halfword-aligned output and guard both ends of the table. */
static void test_log_tables(void) {
    static uint16_t storage[16386];
    uint16_t *table = storage+1;
    storage[0] = storage[16385] = 0xabcd;
    for (unsigned p = 1; p < PRO_LOG_COUNT; ++p) {
        const ProCinemaLogSpec *spec = pro_log_get_spec(p);
        assert(pro_log_build_hw_3dlut_12b(p,table,0));
        float step = spec->linear_max * (1.0f/15.0f);
        for (unsigned i=0; i<4096; ++i) {
            float r=(i&15)*step, g=((i>>4)&15)*step, b=(i>>8)*step;
            for (unsigned c=0; c<3; ++c) {
                const int16_t *m=spec->ccm_q10+3*c;
                float x=(r*m[0]+g*m[1]+b*m[2])*(1.0f/1024.0f);
                uint16_t ref=(uint16_t)(4095.0f*pro_log_eval_oetf(p,x)+0.5f);
                assert(table[i*4+c]==ref);
            }
            assert(table[i*4+3]==0);
        }
        assert(storage[0]==0xabcd && storage[16385]==0xabcd);
    }
}

int main(void) {
    test_log_tables();
    gfx_pro_hwlut_live_set_host_shims(get_film, stock);
    gfx_pro_hwlut_live_set_host_log_shim(get_log);
    assert(gfx_pro_hwlut_live_get_count() == 5);
    assert(gfx_pro_hwlut_has_user_cube() == (ASSETS != 0));
    film = 4;
    assert(route(ASSETS != 0) == (ASSETS ? g_pro_user_cube : NULL));
    void *ptr = NULL;
    void (*builders[])(uint16_t *) = {
        pro_hwlut_build_reala_ace, pro_hwlut_build_forte_chrome, pro_hwlut_build_nostalgic_plus
    };
    static uint16_t expected[16384];
    for (film = 1; film <= 3; ++film) {
        assert(!gfx_pro_hwlut_live_get_ptr(&ptr, 4));
        builders[film - 1](expected);
        assert(!memcmp(route(1), expected, sizeof(expected)));
    }
    film = 4;
    assert(route(ASSETS != 0) == (ASSETS ? g_pro_user_cube : NULL));
    for (log_mode = 1; log_mode <= 6; ++log_mode) {
        assert(!gfx_pro_hwlut_live_get_ptr(&ptr, 4));
        const uint16_t *nodes = route(log_mode == 4); /* HLG. The others need F-Log and use no table: test_real_log.c */
        if (log_mode != 4) continue;
        assert(nodes != g_pro_user_cube);
        assert(nodes[15*4] > nodes[15*4+2]);
        assert(nodes[3840*4] < nodes[3840*4+2]);
    }
    log_mode = 7;
    uint8_t p, t, m;
    assert(gfx_pro_hwlut_user_flog_vui(&p, &t, &m) == (ASSETS == 1));
    route(0);
    if (ASSETS == 1) assert(p == 9 && t == 18 && m == 9);
    log_mode = 0;
    assert(route(ASSETS != 0) == (ASSETS ? g_pro_user_cube : NULL));
    film = 5;
    pro_hwlut_build_natural_color(expected);
    assert(!memcmp(route(1), expected, sizeof(expected)));
    test_natural();
    route(0);
    test_cube_files();
    if (!ASSETS) {                             /* a built-in LUT is used before the card's */
        test_card();
    }
    gfx_pro_hwlut_live_set_host_custom_lut_shim(get_custom);
    custom = 1;
    film = 0;
    uint8_t bypass, id;
    gfx_pro_hwlut_live_film_sim_to_lut(NULL, 1, &bypass, &id);
    assert(!bypass && id == 5 && id < gfx_pro_hwlut_live_get_count());
    gfx_pro_hwlut_live_film_sim_to_lut(NULL, 0, &bypass, &id);
    assert(bypass && id == 2);
    assert(gfx_pro_hwlut_live_get_ptr(&ptr, 5));
    custom = 2;
    assert(!gfx_pro_hwlut_live_get_ptr(&ptr, 5));
    route(1);
    custom = 3;
    assert(!memcmp(route(1), expected, sizeof(expected)));
    return 0;
}

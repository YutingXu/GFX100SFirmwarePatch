/* SPDX-License-Identifier: GPL-2.0-only
 * Deterministic stills checks for the opt-in trial build. The caller holds
 * the trial lock and supplies eight zeroed result words. All images and
 * descriptors below are private. No capture, queue, card or hardware calls. */
#include "pro_clarity_async.h"
#include "pro_extended_iq.h"
#include "pro_still_export.h"
#include "pro_trial.h"
#include "pro_control_ops.h"

#include "pro_trial_scratch.h"

ProTrialScratch g_pro_trial_scratch;
#define still_work (g_pro_trial_scratch.still)

_Static_assert(sizeof(still_work) <= 3072, "stills trial storage");

/* Regression checksum of all bytes of a fixed test image. */
static uint32_t checksum(const uint8_t *p, uint32_t length) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < length; ++i) sum = 33u*sum + p[i];
    return sum;
}

/* Result words: cell count, brightest green mean, boosted cells, peak
 * code, SDR bytes, gain bytes, final bytes and checksum. */
/* Keep each frame separate so the deeper JPEG and IQ paths do not
 * also reserve the HEIF descriptor stack frame. */
static __attribute__((noinline)) uint32_t trial_jpeg(uint32_t *d) {
    JpegWork *w = &still_work.jpeg;
    static const ProUhdrBayer raw = {
        1, still_work.jpeg.temp.sensor, 18*16*2, 36, 18, 16, {17,32,48,65}, 1
    };
    static const ProUhdrRegistration fit = {
        .frame = {1,2,16,16}, .coeff_q8 = {{256,0}}
    };
    static const ProUhdrSource src = {
        {1,2,16,16}, still_work.jpeg.grid, 8, 4, 1024, 8
    };

    /* Shift by one column, with different pedestals on the two green
     * sites. Other colors deliberately have a very different value. */
    for (unsigned y = 0; y < 16; ++y) {
        for (unsigned x = 0; x < 18; ++x) {
            unsigned cell = 2*(y >= 8) + (x >= 9);
            w->temp.sensor[18*y+x] = (x+y)&1 ?
                (1024u << cell) + (y&1 ? 48 : 32) : 60000;
        }
    }
    d[0] = gfx_pro_uhdr_bayer_grid(&raw, &fit, w->grid, sizeof w->grid);
    d[1] = w->grid[3];
    if (d[0] != 4) return 0;
    d[5] = gfx_pro_uhdr_prepare(&src, w->codes, sizeof w->codes,
                                 w->gain, sizeof w->gain, &w->map);
    if (d[5] != 350) return 0;
    d[2] = w->map.meta.hdr_pixel_count;
    d[3] = w->codes[3];
    for (unsigned i = 0; i < 4; ++i)
        if (w->grid[i] != (1024u << i) || w->codes[i] != 85*i) return 0;

    for (unsigned i = 0; i < 256; ++i)
        w->temp.gray[i] = 24 + 56*(2*(i >> 7) + ((i >> 3)&1));
    d[4] = gfx_ultrahdr_encode_gray_jpeg(w->temp.gray, 16, 16, w->base, sizeof w->base);
    if (d[4] != 320 || d[2] != 3) return 0;
    static const ProStillInput in = {
        {1,2,16,16}, {still_work.jpeg.base,320}, &still_work.jpeg.map, 0
    };
    if (pro_still_export(&in, PRO_RAWCONV_EXPORT_ULTRAHDR, 1, w->temp.package,
                         sizeof w->temp.package, w->files) != 2 ||
        w->files[1].bytes.data != w->base || w->files[1].bytes.length != d[4] ||
        w->files[0].bytes.data != w->temp.package) return 0;
    d[6] = w->files[0].bytes.length;
    if (d[6] != 2033) return 0;
    d[7] = checksum(w->temp.package, d[6]);
    return d[7] == 0xbed04cf7u;
}

/* Fixed Main10 hvcC, ramp IDR and dark IDR vectors from tests/test_heif_mux.py.
 * These exercise the muxer independently of the RGB to P010 calculation.
 * No encoder is assumed or invoked. */
static const uint8_t hlg_cfg[] = {
    0x01, 0x22, 0x20, 0x00, 0x00, 0x00, 0xb0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1e, 0xf0,
    0x00, 0xfc, 0xfd, 0xfa, 0xfa, 0x00, 0x00, 0x0f, 0x03, 0xa0, 0x00, 0x01, 0x00, 0x17,
    0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x22, 0x20, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00,
    0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x1e, 0x3c, 0x09, 0xa1, 0x00, 0x01, 0x00, 0x23,
    0x42, 0x01, 0x01, 0x22, 0x20, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00, 0x00, 0x03, 0x00,
    0x00, 0x03, 0x00, 0x1e, 0xa0, 0x10, 0x20, 0x61, 0x36, 0x73, 0xe4, 0x91, 0x22, 0x6f,
    0xe5, 0xc4, 0xdc, 0x24, 0x48, 0x24, 0x02, 0xa2, 0x00, 0x01, 0x00, 0x08, 0x44, 0x01,
    0xc0, 0x25, 0x2f, 0x81, 0x32, 0x40,
};
static const uint8_t hlg_ramp[] = {
    0x00, 0x00, 0x00, 0x5b, 0x26, 0x01, 0xad, 0x0e, 0xc2, 0x30, 0x55, 0xed, 0x8c, 0x52,
    0x46, 0x56, 0x04, 0x68, 0x15, 0xb4, 0x33, 0xc4, 0x58, 0x9d, 0x75, 0xf8, 0x7a, 0xfe,
    0x98, 0x98, 0x78, 0x8d, 0xc5, 0x34, 0x9e, 0xde, 0x80, 0x16, 0xf0, 0xa1, 0x70, 0x49,
    0x3a, 0xec, 0x9d, 0x12, 0x2b, 0x09, 0x33, 0x30, 0x0e, 0xcd, 0x0b, 0xd3, 0xd1, 0x1b,
    0x4f, 0x3d, 0x26, 0xf1, 0xc9, 0xb7, 0x2d, 0x86, 0xda, 0x1b, 0xee, 0x8d, 0xf5, 0xeb,
    0x9e, 0x7f, 0x81, 0x24, 0x56, 0xcf, 0x51, 0x0c, 0xc4, 0x7a, 0x03, 0x8f, 0x81, 0xbf,
    0x04, 0x58, 0xed, 0xaf, 0x6a, 0x4c, 0x15, 0xfb, 0x11, 0x28, 0x5f,
};
static const uint8_t hlg_dark[] = {
    0x00, 0x00, 0x00, 0x1a, 0x26, 0x01, 0xad, 0x0e, 0xc2, 0x30, 0x55, 0xf0, 0xad, 0x8f,
    0xef, 0x16, 0xc6, 0x4b, 0xdd, 0x88, 0xea, 0x8a, 0x08, 0x24, 0x33, 0xd6, 0xee, 0xc5,
    0x3b, 0xeb,
};
static const uint8_t pq_cfg[] = {
    0x01, 0x22, 0x20, 0x00, 0x00, 0x00, 0xb0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1e, 0xf0,
    0x00, 0xfc, 0xfd, 0xfa, 0xfa, 0x00, 0x00, 0x0f, 0x03, 0xa0, 0x00, 0x01, 0x00, 0x17,
    0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x22, 0x20, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00,
    0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x1e, 0x3c, 0x09, 0xa1, 0x00, 0x01, 0x00, 0x24,
    0x42, 0x01, 0x01, 0x22, 0x20, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00, 0x00, 0x03, 0x00,
    0x00, 0x03, 0x00, 0x1e, 0xa0, 0x10, 0x20, 0x61, 0x36, 0x73, 0xe4, 0x91, 0x22, 0x6f,
    0xe5, 0xc4, 0xdc, 0x24, 0x40, 0x26, 0xd8, 0x08, 0xa2, 0x00, 0x01, 0x00, 0x08, 0x44,
    0x01, 0xc0, 0x25, 0x2f, 0x81, 0xb2, 0x40,
};
static const uint8_t pq_ramp[] = {
    0x00, 0x00, 0x00, 0x73, 0x26, 0x01, 0xad, 0x0e, 0xe8, 0x5b, 0xa3, 0xae, 0x85, 0x24,
    0x57, 0x16, 0x60, 0xd8, 0x32, 0xba, 0xc8, 0x70, 0x4e, 0x0b, 0xea, 0x1f, 0xfb, 0xe2,
    0xbc, 0x74, 0xb9, 0x5f, 0x1e, 0x21, 0xdf, 0xd3, 0x54, 0x12, 0xd8, 0x50, 0xb8, 0x57,
    0x3e, 0x05, 0xbf, 0xbd, 0x39, 0x89, 0x61, 0x94, 0x18, 0xc7, 0x74, 0xc7, 0x7e, 0xd9,
    0xd0, 0xeb, 0x35, 0x00, 0x94, 0x33, 0xb6, 0x46, 0x09, 0x85, 0x38, 0x86, 0x23, 0xca,
    0xf6, 0xf1, 0x32, 0x55, 0x6e, 0x94, 0xa8, 0xf3, 0xfe, 0x2d, 0x4e, 0xad, 0x6a, 0xe0,
    0x4c, 0x2d, 0x18, 0xf0, 0xb8, 0x00, 0x75, 0xff, 0xe1, 0xff, 0xfc, 0x0a, 0x12, 0x64,
    0xdb, 0x29, 0xea, 0x86, 0x3a, 0x06, 0x83, 0xce, 0xcc, 0x7d, 0x33, 0xfc, 0x21, 0x59,
    0x57, 0x25, 0xed, 0xbd, 0x3d, 0x81, 0xe0,
};
static const uint8_t pq_dark[] = {
    0x00, 0x00, 0x00, 0x19, 0x26, 0x01, 0xad, 0x0e, 0xe8, 0x55, 0xf0, 0xad, 0x8f, 0xef,
    0x16, 0xc6, 0x4b, 0xdd, 0x88, 0xea, 0x8a, 0x08, 0x24, 0x33, 0xd6, 0xee, 0xc5, 0x3b,
    0xeb,
};

#define FRAGMENT(data) {data, sizeof(data)}
static const ProUhdrFragment hlg_tiles[] = {FRAGMENT(hlg_ramp), FRAGMENT(hlg_dark)};
static const ProUhdrFragment pq_tiles[] = {FRAGMENT(pq_ramp), FRAGMENT(pq_dark)};

static uint32_t trial_hif_files(unsigned pq, uint32_t *d) {
    static const ProUhdrFragment configs[] = {FRAGMENT(hlg_cfg), FRAGMENT(pq_cfg)};
    static const uint32_t expected[2][2] = {
        {0xdd9d1ef2u, 0x999b17f8u}, {0x7cf74864u, 0xc977b8b7u}
    };
    ProRawConvExportMode mode = pq ? PRO_RAWCONV_EXPORT_PQ_HIF : PRO_RAWCONV_EXPORT_HLG_HIF;
    ProStillHevc hevc = {{1,1,128,96}, mode, configs[pq], pq ? pq_tiles : hlg_tiles, 1, 128, 96};
    ProStillInput in = {{1,1,128,96}, {0,0}, 0, &hevc};
    ProStillFile files[2];
    uint8_t *out = still_work.heif.package;
    for (unsigned i = 0; i < 2; ++i) {
        if (i) {
            /* Second tile is dark. The grid trims right and bottom edges. */
            hevc.count = 2;
            in.frame.render_id = hevc.frame.render_id = 2;
            in.frame.width = hevc.frame.width = 240;
            in.frame.height = hevc.frame.height = 88;
        }
        if (pro_still_export(&in, mode, 0, out, sizeof still_work.heif.package, files) != 1 ||
            files[0].bytes.data != out || files[0].mode != mode) return 0;
        uint32_t n = files[0].bytes.length;
        d[4 + 2*i + pq] = n;
        if (n > sizeof still_work.heif.package || checksum(out, n) != expected[pq][i]) return 0;
    }
    return 1;
}

/* HLG then PQ for each pair: 1% gray luma, mixed-color Cr, single-image
 * HEIF bytes and two-tile HEIF bytes. Also check all P010 low bits. */
static __attribute__((noinline)) uint32_t trial_heif(uint32_t *d) {
    static const uint16_t rgb[] = {
        0,0,0,             655,655,655,       65535,0,0, 65535,32768,0,
        32768,32768,32768, 65535,65535,65535, 0,0,65535, 16384,0,0
    };
    static const uint16_t expected[2][12] = {
        {0,177,575,895,892,1023,284,338,512,512,470,656},
        {0,520,783,951,948,1023,599,632,512,512,480,597}
    };
    uint16_t *y = still_work.heif.y, *uv = still_work.heif.uv;
    for (unsigned pq = 0; pq < 2; ++pq) {
        uint32_t n = pq ? gfx_linear16_to_pq10_p010(rgb, 4, 2, y, uv) :
                         gfx_neon_linear16_to_hlg10_p010(rgb, 4, 2, 65535, y, uv);
        d[pq] = y[1] >> 6;
        d[2+pq] = uv[3] >> 6;
        if (n != 8) return 0;
        for (unsigned i = 0; i < 12; ++i) {
            unsigned value = i < 8 ? y[i] : uv[i-8];
            if (value != 64u*expected[pq][i]) return 0;
        }
        if (!trial_hif_files(pq, d)) return 0;
    }
    return d[4] == 457 && d[5] == 482 && d[6] == 626 && d[7] == 650;
}

/* Lifted red, green, blue, softened red, protected red, shadow red,
 * Clarity crop offset and remaining image size in bytes. */
static __attribute__((noinline)) uint32_t trial_iq(uint32_t *d) {
    IqWork *w = &still_work.iq;
    static const ProIqFrame frame = {
        still_work.iq.src, still_work.iq.dst, 16, 12, 48, 576, 576, still_work.iq.mask, 192
    };
    for (unsigned i = 0; i < 3; ++i) w->linear[i] = 128u >> i;
    if (pro_iq_lift_3ev(w->linear, 3, -200) || pro_iq_lift_3ev(w->linear, 3, -300) != 1)
        return 0;
    for (unsigned i = 0; i < 3; ++i) d[i] = w->linear[i];
    for (unsigned i = 0; i < sizeof w->src; ++i) w->src[i] = 32;
    for (unsigned i = 0; i < sizeof w->mask; ++i) w->mask[i] = 255;
    enum { CENTER = 16*6 + 8 };
    w->src[CENTER*3] = 50;
    if (pro_iq_render_rgb8(&frame, 0, 0) != 192) return 0;
    d[3] = w->dst[CENTER*3];
    w->mask[CENTER] = 0;
    if (pro_iq_render_rgb8(&frame, 0, 0) != 192) return 0;
    d[4] = w->dst[CENTER*3];
    if (pro_iq_render_rgb8(&frame, 255, &w->grid) != 192) return 0;
    d[5] = w->dst[0];

    /* Simulate ownership on a private state. The pool address is only
     * used in layout arithmetic. Never enqueue a copy or submit a job. */
    ProClarityAsyncState *pool = &w->pool;
    if (pro_clarity_async_init(pool, PRO_CLARITY_UPPER_BASE, PRO_CLARITY_SLOT_BYTES) != 1 ||
        pro_clarity_acquire_slot(pool, 7, 2, 0) != 0 ||
        pro_clarity_set_preshot_active(pool, 1) != PRO_CLARITY_ERR_BUSY ||
        pro_clarity_hook_early_unlock(pool, 2, 0, 7) ||
        pro_clarity_mark_slot_running(pool, 0, 7) != PRO_CLARITY_OK ||
        pro_clarity_release_slot(pool, 0, 6) != PRO_CLARITY_ERR_CONFLICT ||
        !pro_clarity_hook_early_unlock(pool, 2, 0, 7) ||
        pro_clarity_release_slot(pool, 0, 7) != PRO_CLARITY_OK ||
        pro_clarity_free_slots(pool) != 1 || pool->stat_async_completed != 1) return 0;

    /* Metadata arithmetic only. No frame access, cache operation or DMA. */
    ProClarityYcDesc *yc = &w->yc;
    *yc = (ProClarityYcDesc){.pa_lo=4, .width_bytes=40, .height_lines=14,
                             .stride_bytes=48, .total_bytes=14*48};
    if (pro_clarity_try_elide_lsize_resize(pool, yc, 16, 12, 0) != PRO_CLARITY_RESIZE_SKIP_CROP)
        return 0;
    d[6] = yc->pa_lo - 4;
    d[7] = yc->total_bytes;
    return d[0] == 1011 && d[1] == 506 && d[2] == 253 && d[3] == 34 &&
           d[4] == 50 && d[5] == 53 && d[6] == 52 && d[7] == 576 &&
           yc->width_bytes == 32 && yc->height_lines == 12 && yc->flags == 0x01000000;
}

uint32_t pro_trial_stills(uint32_t option, uint32_t detail[8]) {
    if (!detail || option < 1 || option > 3) return 0;
    /* Never accept bytes left by a previous invocation. */
    for (unsigned i = 0; i < sizeof still_work; ++i) ((uint8_t *)&still_work)[i] = 0xa5;
    if (option == 1) return trial_jpeg(detail);
    if (option == 2) return trial_heif(detail);
    return trial_iq(detail);
}

/* Both private sinks consume the entire HDR and fallback SDR streams
 * independently, in deliberately different chunk sizes. */
static uint32_t mirror_check(const ProStillFile *files, unsigned chunk, uint32_t *hashes) {
    uint32_t total=0;
    for (unsigned f=0;f<2;++f) {
        const ProUhdrFragment *part=&files[f].bytes;
        uint32_t sum=0;
        for (unsigned i=0;i<part->length;) {
            unsigned end=i+chunk;
            if (end>part->length) end=part->length;
            while (i<end) sum=33u*sum+part->data[i++];
        }
        hashes[f]=sum;
        total+=part->length;
    }
    return total;
}

uint32_t pro_trial_image_extra(uint32_t opt,uint32_t *d) {
    if (!d) return 0;
    if (opt==1) {
        uint8_t rgb[3]={32,128,224};
        ProRecipe recipe={2,-1,4,1};
        if (!pro_recipe_apply(&recipe,rgb)) return 0;
        for (unsigned i=0;i<3;++i) d[i]=rgb[i];
        recipe.shadow=5;
        return d[0]==42 && d[1]==129 && d[2]==218 && !pro_recipe_apply(&recipe,rgb);
    }
    if (opt==2)
        return pro_adapted_profile(80,28,140,d) && pro_adapted_profile(50,20,70,d+3)
            && d[0]==1120 && d[1]==39 && d[2]==112 && d[3]==350 && d[4]==14 && d[5]==35
            && !pro_adapted_profile(0,28,100,d);
    if (opt!=3 || !pro_trial_stills(1,d)) return 0;
    const ProStillFile *files=still_work.jpeg.files;
    d[4]=mirror_check(files,64,d);
    d[5]=mirror_check(files,127,d+2);
    return d[4]==2353 && d[4]==d[5] && d[0]==d[7] && d[0]==d[2] &&
           d[1]==d[3] && d[1]==checksum(still_work.jpeg.base,320);
}

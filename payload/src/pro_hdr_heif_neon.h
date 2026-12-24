/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro — ISO 21496-1 Ultra HDR Gain Map JPEG & P010/HEIF Helper Header
 *
 * Strictly ARMv7 Cortex-A7 VFPv4-D16 (ZERO NEON 0xF2/F3/F4, ZERO D16..D31,
 * ZERO div64, ZERO libc/malloc, ZERO flash/BKUP writes).
 */

#ifndef GFX100S_PRO_HDR_HEIF_NEON_H
#define GFX100S_PRO_HDR_HEIF_NEON_H

#include "pro_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Verified GFX100S 2.13 recbfSaveToMedia still-capture file writer sites */
#define PRO_UHDR_HOOK_SAVE_MEDIA_ENTRY  0x0229951Cu /* exp_orig 0xE92D4FF0 (r1=0 .JPG, r1=2 .RAF) */
#define PRO_UHDR_HOOK_SAVE_MEDIA_RESUME 0x02299520u
#define PRO_UHDR_HOOK_SAVE_SD1_WRITE    0x02299E50u /* exp_orig 0xEBC0682D bl 0x012B3F0C */
#define PRO_UHDR_HOOK_SAVE_SD2_WRITE    0x02299EE4u /* exp_orig 0xEBC06808 bl 0x012B3F0C */

/* Legacy paired-plane test selector. Production JPEG quality has values 0..2. */
#define PRO_UHDR_MENU_VAL_ULTRA_HDR     3u

/* Why a photo taken with JPEG QUALITY HDR has a gain map or not. One place per photo, read over USB.
 * Codes below 32 come from the step at the RAW release, from 32 on from the step at the JPEG save. */
enum {
    UHDR_NONE, UHDR_MADE,                       /* 1: codes are ready, the JPEG has not been saved yet */
    UHDR_DARK,                                  /* 2, and 45 for the part that the JPEG shows: nothing is brighter than its white. Only these two mean that */
    UHDR_ADAPTER, UHDR_COMPUTER, UHDR_SENSOR, UHDR_GEOMETRY, UHDR_FLAG_935, UHDR_FLAG_4171, UHDR_FLAG_4197,
    UHDR_FLAG_4198, UHDR_FLAG_E64, UHDR_DRIVE, UHDR_GROUP, UHDR_ROW, UHDR_SHAPE, UHDR_DEPTH, UHDR_BLACK, UHDR_LENS,
    UHDR_NO_BLOCK, UHDR_NO_WINDOW, UHDR_LOW, UHDR_GONE, UHDR_MARK,   /* 23: low memory without stock's mark of a photo in work */
    UHDR_LOCK,                                  /* 24, and 51 at the save: the lock of stock's memory list was not free in time */
    UHDR_DONE=32,                               /* the file has its gain map */
    UHDR_LATE_JOB, UHDR_LATE_PART, UHDR_LATE_BLOCK, UHDR_LATE_JPEG, UHDR_LATE_LOW, UHDR_LATE_SIZE, UHDR_LATE_WINDOW,
    UHDR_LATE_HEAD, UHDR_LATE_JPEG_WINDOW, UHDR_LATE_SPAN, UHDR_LATE_HEADER, UHDR_LATE_FORMAT, UHDR_LATE_DARK,
    UHDR_LATE_ENCODE, UHDR_LATE_ROOM, UHDR_LATE_XMP, UHDR_LATE_GONE, UHDR_LATE_MARK,
    UHDR_LATE_LOCK                              /* 45: DARK, 49: GONE, 50: MARK, 51: LOCK */
};
typedef struct { u32 tag, made, saved, value, lit, group, bytes, stop; } ProUhdrShot;   /* value: what was not as wanted */
/* When each step was over, in stock's 10 ms ticks like stop, or 0. At the RAW release: begin, codes made. At the save: begin,
 * windows open, gray picture made, gain JPEG made, all of it behind the image, header changed. stop: caches and windows done. */
enum { UHDR_T_RAW, UHDR_T_MADE, UHDR_T_SAVE, UHDR_T_OPEN, UHDR_T_GRAY, UHDR_T_JPEG, UHDR_T_TAIL, UHDR_T_HEAD, UHDR_TIMES };
typedef struct { u32 magic, photos, skipped, dark; ProUhdrShot shot[8]; u32 time[8][UHDR_TIMES]; } ProUhdrLog;   /* photo n is in shot[(n-1)&7] and time[(n-1)&7] */
extern volatile ProUhdrLog g_pro_uhdr_log;

typedef struct {
    i32 gain_min_q16;       /* log2(min_boost), Q16 signed (usually 0 = 1.0x) */
    i32 gain_max_q16;       /* log2(max_boost), Q16 signed (e.g. 3.5 EV = 0x38000) */
    u32 gamma_q16;          /* Gain map encoding gamma, Q16 (default 1.0 = 0x10000) */
    u32 offset_sdr_q16;     /* 1/64 = 1024 in Q16 */
    u32 offset_hdr_q16;     /* 1/64 = 1024 in Q16 */
    i32 hdr_cap_min_q16;    /* 0.0 EV */
    i32 hdr_cap_max_q16;    /* log2(headroom), matches gain_max_q16 */
    u16 gm_w;               /* Gain map width */
    u16 gm_h;               /* Gain map height */
    u32 hdr_pixel_count;    /* Pixels > 1.05x SDR white */
} UltraHdrGainMapMeta;

/* Caller-supplied bounded scratch & optional paired luma plane for Ultra HDR hook */
typedef struct {
    u8        *out_buf;         /* Packaged Ultra HDR JPEG output buffer */
    u32        out_cap;         /* Capacity of out_buf in bytes */
    u8        *gm_gray_buf;     /* 1/8-res u8 grayscale gain map buffer */
    u8        *gm_jpg_buf;      /* Encoded baseline grayscale JPEG buffer */
    u32        gm_jpg_cap;      /* Capacity of gm_jpg_buf in bytes */
    const u8  *hdr_y;           /* Optional HDR Y plane (W*H) */
    const u8  *sdr_y;           /* Optional SDR Y plane (W*H) */
    u16        src_w;
    u16        src_h;
    u32        gm_gray_cap;     /* Writable bytes, never inferred from image dimensions */
    u32        hdr_y_bytes;     /* Readable bytes of tightly packed HDR Y */
    u32        sdr_y_bytes;     /* Readable bytes of tightly packed SDR Y */
    u32        last_out_len;    /* Telemetry: last packaged JPEG length */
    u32        packaged_count;  /* Telemetry: successful Ultra HDR packages */
    u32        skip_count;      /* Telemetry: fail-closed skips back to stock SDR */
} ProUhdrRuntimeCtx;

extern ProUhdrRuntimeCtx g_pro_uhdr_ctx;

/* Per-render HDR export. The provider owns the buffers for the duration of
 * each call and keeps the encoded map immutable until the last save. A new
 * crop, orientation or look must receive a new nonzero render_id. */
typedef struct {
    u32 capture_id, render_id;
    u16 width, height; /* stored JPEG dimensions, before Exif rotation */
} ProUhdrFrame;

typedef struct {
    ProUhdrFrame frame;
    const u16 *linear_y; /* registered, black-subtracted linear luminance */
    u32 bytes, pitch_bytes;
    u16 diffuse_white;
    u16 scale; /* source reduction in each axis, 1, 2, 4 or 8 */
} ProUhdrSource;

/* A mapped Bayer16 view beginning at the active rectangle's first pixel.
 * The four black levels follow its 2x2 raster order, including any phase
 * change caused by a margin. Green occupies (x+y) % 2 == green_parity. */
typedef struct {
    u32 capture_id;
    const u16 *active;
    u32 bytes, pitch_bytes;
    u16 width, height;
    u16 black[4];
    u32 green_parity;
} ProUhdrBayer;

/* Per-render inverse registration, from stored JPEG to active Bayer.
 * Offsets in pixels are dot([1,x,y,x*r^2,y*r^2], coeff_q8 / 256)
 * with x and y centered and normalized by half the JPEG width. */
typedef struct {
    ProUhdrFrame frame;
    u16 left, top;
    i16 coeff_q8[5][2];
} ProUhdrRegistration;

/* A green-channel proxy for linear luminance. The caller supplies a
 * reference in matching black-subtracted units to gfx_pro_uhdr_prepare
 * with scale 8. Returns the cell count. Discard the grid on zero. */
u32 gfx_pro_uhdr_bayer_grid(const ProUhdrBayer *raw, const ProUhdrRegistration *fit,
                            u16 *grid, u32 grid_bytes);

typedef struct {
    ProUhdrFrame frame;
    UltraHdrGainMapMeta meta;
    const u8 *jpeg;
    u32 length;
} ProUhdrMap;

typedef struct {
    const u8 *data; /* mapped CPU views, never physical addresses */
    u32 length;
} ProUhdrFragment;

u32 gfx_pro_uhdr_validate_base(const ProUhdrFrame *frame, const ProUhdrFragment *base);

/* Zero means keep the stock SDR file. No global state or camera I/O. */
u32 gfx_pro_uhdr_prepare(const ProUhdrSource *src, u8 *gray, u32 gray_cap,
                         u8 *jpeg, u32 jpeg_cap, ProUhdrMap *map);
u32 gfx_pro_uhdr_finish(const ProUhdrFrame *frame, const ProUhdrMap *map,
                        const ProUhdrFragment *parts, u32 count,
                        u8 *output, u32 capacity);

/* Core kernels */
u32 gfx_neon_ultrahdr_gainmap_compute(
    const u16 *hdr_rgb16, const u8 *sdr_rgb8, int W, int H,
    u16 sdr_white_lin, i32 max_boost_ev_q16,
    float *scratch_f, u8 *gm_out, UltraHdrGainMapMeta *meta);

u32 gfx_ultrahdr_encode_gray_jpeg(
    const u8 *gray, int W, int H, u8 *out_buf, u32 out_cap);

u32 gfx_ultrahdr_package_jpeg(
    const u8 *primary_jpg, u32 primary_len,
    const u8 *gainmap_jpg, u32 gainmap_len,
    const UltraHdrGainMapMeta *meta,
    u8 *out_buf, u32 out_cap);

/* Fast pure-integer 1/8-res grayscale gain map builder from HDR/SDR Y planes */
u32 gfx_ultrahdr_compute_gainmap_y_1_8(
    const u8 *hdr_y, const u8 *sdr_y, int W, int H,
    u8 *gm_out, u32 gm_cap, UltraHdrGainMapMeta *meta);

/* Configure runtime scratch/output buffers (zero static huge .bss in Slot A/B) */
void gfx_pro_uhdr_set_scratch(const ProUhdrRuntimeCtx *cfg);

/* Legacy paired-plane helper. The stock writer uses the registered map below. */
u32 gfx_pro_uhdr_save_hook(u32 file_kind, const u8 *sdr_jpg, u32 sdr_len,
                           const u8 **out_jpg_ptr, u32 *out_jpg_len);

#if defined(__arm__)
/* All three scratch regions must be private to this save. The provider
 * obtains the four black levels for this exposure in active raster order.
 * Reference white is in the same black-subtracted green units. */
typedef struct {
    ProUhdrBayer raw;
    ProUhdrRegistration fit;
    u32 levels_capture_id, reference_white;
    u16 *grid;
    u32 grid_bytes;
    u8 *gray;
    u32 gray_bytes;
    u8 *gain;
    u32 gain_bytes;
} ProUhdrBayerJob;

/* Produce the registered gain JPEG while the mapped Bayer view is still
 * owned. Use a fresh, disjoint map for each capture and render. Only a
 * nonzero return grants a result. Once this returns, the owner may drop
 * the Bayer, grid and gray mappings and retain only the map and gain JPEG. */
u32 gfx_pro_uhdr_produce(const ProUhdrBayerJob *source, ProUhdrMap *map);

/* Exclusive per-render lease. The provider must verify the job's identity,
 * all mapped extents and non-aliasing (including physical aliases), and
 * that stock return ends ownership on all paths. A source is an opaque
 * writer value, never a cast of the corresponding CPU pointer. */
typedef struct ProUhdrWriter {
    const u8 *job;
    u32 job_bytes;
    const u8 *media;
    u32 media_bytes;
    const u8 *control;
    u32 control_bytes;
    ProUhdrFrame frame;
    ProUhdrFragment base;
    const ProUhdrMap *map;
    u64 source, output_source;
    u8 *output;
    u32 capacity;
    /* Complete the cache handoff before returning 1. Do not submit I/O. */
    u32 (*publish)(const struct ProUhdrWriter *, u32 length);
    void (*release)(const struct ProUhdrWriter *);
    const ProUhdrBayerJob *bayer; /* supply exactly one of map or bayer */
    const u8 *status; /* four-argument handoff only, exact stock status byte */
} ProUhdrWriter;

/* AAPCS dispatch entry. Call once in place of the stock writer. The lease
 * and all its mappings remain valid through release. Declined jobs still
 * run the stock writer, so the caller must never submit a second time. */
u32 gfx_pro_uhdr_save_job(u8 *job, u32 kind, u8 *media, u8 *status,
                          const ProUhdrWriter *lease);

/* Offer one mapped, immutable, prepared render before the ordinary stock
 * call. On success keep the lease and all its objects alive through release.
 * Cancel an unconsumed offer before recycling the job or leaving the slot.
 * A successful cancellation releases once. A rejected offer stays with
 * its caller. Serialise the owner's operations with its stock save call. */
u32 gfx_pro_uhdr_writer_offer(const ProUhdrWriter *lease);
u32 gfx_pro_uhdr_writer_cancel(const ProUhdrWriter *lease);
/* Empty by default. No writer patch is installed. */
const ProUhdrWriter *gfx_pro_uhdr_writer_acquire(u8 *job, u8 *media, u8 *status);
u32 gfx_pro_tramp_uhdr_save(u8 *job, u32 kind, u8 *media, u8 *status);
#endif

/* Packed linear RGB16 with BT.709/sRGB primaries to full-range BT.2020 NCL.
 * Even W,H. Supply W*H luma and W*H/2 interleaved chroma words. Returns
 * pixels written, or zero for invalid input. HLG peak_lin defaults to 32768. */
u32 gfx_neon_linear16_to_hlg10_p010(
    const u16 *hdr_rgb16, int W, int H, u16 peak_lin, u16 *y_p010, u16 *uv_p010);
/* PQ input represents absolute display luminance, 65535 = 10000 cd/m². */
u32 gfx_linear16_to_pq10_p010(const u16 *rgb, int W, int H, u16 *y, u16 *uv);

/* Full-range BT.2020 HEIF Main 10, 4:2:0, even dimensions. Supply the
 * hvcC payload with complete VPS/SPS/PPS arrays and one length-prefixed
 * random-access picture matching geometry and transfer. The muxer checks
 * framing, single-temporal-layer SPS geometry and explicit VUI colour.
 * Use distinct output storage of 258 + hvcc_len + hevc_len
 * bytes. Returns the bytes written, or zero on invalid input. */
u32 gfx_heif_write_hlg_hif(
    u16 width, u16 height,
    const u8 *hvcc_payload, u32 hvcc_len,
    const u8 *hevc_item, u32 hevc_len,
    u8 *out_buf, u32 out_cap);

u32 gfx_heif_write_pq_hif(
    u16 width, u16 height,
    const u8 *hvcc_payload, u32 hvcc_len,
    const u8 *hevc_item, u32 hevc_len,
    u8 *out_buf, u32 out_cap);

/* One independently encoded Main 10 picture per tile in row-major order.
 * Edge tiles must be padded to tile_width x tile_height. The grid crops
 * the right and bottom edges to width x height. transfer is 18 (HLG) or
 * 16 (PQ). Capacity is 309 + 44*tile_count + cfg_len + sum(tile lengths)
 * bytes. A single exact-size tile uses the ordinary single-image layout. */
u32 gfx_heif_write_grid_hif(
    u16 width, u16 height, u16 tile_width, u16 tile_height,
    const u8 *cfg, u32 cfg_len, const ProUhdrFragment *tiles, u32 tile_count,
    u8 *out, u32 cap, u32 transfer);

#ifdef __cplusplus
}
#endif

/* NAL length size of a valid hvcC payload, or 0. Then one tile's picture. */
u32 gfx_heif_check_config(const u8 *cfg, u32 n, u32 width, u32 height, u32 transfer);
int gfx_heif_check_picture(u32 prefix, const u8 *item, u32 size);

#endif /* GFX100S_PRO_HDR_HEIF_NEON_H */

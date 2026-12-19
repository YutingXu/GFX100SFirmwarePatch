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

/* PRO_MENU_PRO_JPEG_HDR value enabling ISO 21496-1 Ultra HDR JPEG */
#define PRO_UHDR_MENU_VAL_ULTRA_HDR     3u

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
    u32        last_out_len;    /* Telemetry: last packaged JPEG length */
    u32        packaged_count;  /* Telemetry: successful Ultra HDR packages */
    u32        skip_count;      /* Telemetry: fail-closed skips back to stock SDR */
} ProUhdrRuntimeCtx;

extern ProUhdrRuntimeCtx g_pro_uhdr_ctx;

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

/* Pre-SD-write fail-closed hook called by gfx_pro_tramp_uhdr_save on r1==0 (.JPG).
 * Returns packaged byte length on success, 0 on fail-closed stock passthrough. */
u32 gfx_pro_uhdr_save_hook(u32 file_kind, const u8 *sdr_jpg, u32 sdr_len,
                           const u8 **out_jpg_ptr, u32 *out_jpg_len);

/* Naked ARMv7 entry trampoline for 0x0229951C (exp_orig 0xE92D4FF0) */
void gfx_pro_tramp_uhdr_save(void);

/* 10-bit HLG P010 & .HIF muxer helpers (note: GFX100S 2.13 has no still HEVC encoder) */
u32 gfx_neon_linear16_to_hlg10_p010(
    const u16 *hdr_rgb16, int W, int H, u16 peak_lin, u16 *y_p010, u16 *uv_p010);

u32 gfx_heif_write_hlg_hif(
    u16 width, u16 height,
    const u8 *hvcc_payload, u32 hvcc_len,
    const u8 *hevc_item, u32 hevc_len,
    u8 *out_buf, u32 out_cap);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_HDR_HEIF_NEON_H */

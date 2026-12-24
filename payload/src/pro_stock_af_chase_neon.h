/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 Pro AF-C & System Accelerators — Drop-In ABI Replacements
 *
 * Strictly disjoint module targeting the two highest-ROI scalar bottlenecks
 * discovered in GFX100S 2.13 beyond Eye-AF (`0x025A7840`):
 *
 *  1. `TSK_CHASE` AF-C 2D KCF/MOSSE Correlation-Filter Tracker (6 KB stack):
 *       - `0x0253CB10` -> `gfx_chase_crop_yuv2rgb_neon`   (128x128 YYCbCr422 -> planar RGB888)
 *       - `0x0253CFD0` -> `gfx_chase_feat_pool_32x32_neon` (4x4 pool + hoisted mean + Hann)
 *       - `0x0253D304` -> `gfx_chase_fft1d_32_neon`        (32-pt Q8 DIF Radix-2 FFT)
 *       - `0x0253D5A0` -> `gfx_chase_fft2d_32_fwd_neon`    (32x32 2D FFT -> 32x17 half-spec)
 *       - `0x0253DA40` -> `gfx_chase_ifft2d_32_neon`       (32x17 Hermitian -> 32x32 2D IFFT)
 *       - `0x0253DD0C` -> `gfx_chase_kcf_train_q10_neon`   (Q10 KCF filter train + windowing)
 *
 *     Real-Silicon Topaz XP4 Hardware Law Contract:
 *       Real GFX100S X-Processor 4 Cortex-A7 silicon is VFPv4-D16 ONLY (no NEON,
 *       no D16..D31). All 6 `gfx_chase_*` kernels and all 3 `gfx_fast_param_get_*`
 *       getters below are 100% ARMv7-A core integer SIMD (`usad8`, `usada8`,
 *       `smulbb`, `smlabb`, `smuad`, `smusdx`, `pkhbt`, `usat`, `ssat`, `pld`)
 *       with ZERO NEON (`0xF2/F3/F4`), ZERO `D16..D31`, and ZERO VFP register
 *       touches — safe on `TSK_CHASE` and any other ThreadX task or ISR!
 *
 *  2. D16-Safe Fast EEPROM-Mirror Word/Halfword/Byte Getters (8,000+ callers):
 *       - `0x0129D568` -> `gfx_fast_param_get_u8`
 *       - `0x0129D578` -> `gfx_fast_param_get_u16`
 *       - `0x0129D5C4` -> `gfx_fast_param_get_u32`
 *     Preserves exact sync-window callbacks (`0x012CD960`) for
 *     `0x00720000..0x007417FF` and `0x00760000..0x0078FFBF`, with unaligned-safe
 *     direct RAM-mirror (`*(u8 **)0x018C3CF0`) loads outside those windows and
 *     ZERO VFP/NEON register touches (safe from any D16 task or ISR).
 */

#ifndef PRO_STOCK_AF_CHASE_NEON_H
#define PRO_STOCK_AF_CHASE_NEON_H

typedef unsigned char u8;
typedef signed char i8;
typedef unsigned short u16;
typedef signed short i16;
typedef unsigned int u32;
typedef signed int i32;
typedef unsigned long long u64;
typedef signed long long i64;

/* Stock GFX100S 2.13 target addresses */
#define GFX_STOCK_CHASE_CROP_YUV2RGB_ADDR   0x0253CB10u
#define GFX_STOCK_CHASE_FEAT_POOL_ADDR      0x0253CFD0u
#define GFX_STOCK_CHASE_FFT1D_32_ADDR       0x0253D304u
#define GFX_STOCK_CHASE_FFT2D_32_FWD_ADDR   0x0253D5A0u
#define GFX_STOCK_CHASE_IFFT2D_32_ADDR      0x0253DA40u
#define GFX_STOCK_CHASE_KCF_TRAIN_Q10_ADDR  0x0253DD0Cu

#define GFX_STOCK_PARAM_GET_U8_ADDR         0x0129D568u
#define GFX_STOCK_PARAM_GET_U16_ADDR        0x0129D578u
#define GFX_STOCK_PARAM_GET_U32_ADDR        0x0129D5C4u
#define GFX_STOCK_PARAM_MIRROR_PTR_ADDR     0x018C3CF0u
#define GFX_STOCK_PARAM_SYNC_CB_ADDR        0x012CD960u

/* ============================================================================
 * 1. TSK_CHASE AF-C 2D KCF/MOSSE Correlation-Filter Tracker (NEON Drop-Ins)
 * ============================================================================ */

/* Drop-in for stock 0x0253CB10: 128x128 YYCbCr422 -> planar RGB888 crop */
void gfx_chase_crop_yuv2rgb_neon(
    const u8 *src_yuv,
    u8 *dst_rgb_planar,
    i32 cx_q8,
    i32 cy_q8,
    i32 rect_w,
    i32 rect_h,
    i32 out_h,
    i32 out_w,
    i32 img_h,
    i32 img_w,
    i32 y_min,
    i32 y_max,
    i32 x_min,
    i32 x_max
);

/* Drop-in for stock 0x0253CFD0: 3-ch 128x128 RGB888 -> 32x32 s16 zero-mean Hann */
void gfx_chase_feat_pool_32x32_neon(
    const u8 *rgb_planar,
    i16 *out_feat,
    const i16 *hann2d,
    i32 grid_h,
    i32 grid_w,
    i32 cell_sz
);

/* Drop-in for stock 0x0253D304: 32-pt Q8 DIF Radix-2 1D FFT (interleaved s32 re,im) */
void gfx_chase_fft1d_32_neon(i32 *buf_re_im, i32 dir, i32 n);

/* Drop-in for stock 0x0253D5A0: 32x32 s16 -> 32x17 complex s16 (stride 68 B) */
void gfx_chase_fft2d_32_fwd_neon(
    const i16 *in_real,
    i16 *out_half_spec,
    i32 *work_buf,
    i32 n
);

/* Drop-in for stock 0x0253DA40: 32x17 complex s16 -> 32x32 s16 real */
void gfx_chase_ifft2d_32_neon(
    const i16 *in_half_spec,
    i16 *out_real,
    i32 *work_buf,
    i32 n
);

/* Drop-in for stock 0x0253DD0C: Q10 KCF filter training + spatial windowing */
void gfx_chase_kcf_train_q10_neon(
    const i16 *g_spec,
    const i16 *f_spec,
    i16 *unused_r2,
    i16 *unused_r3,
    const i16 *win2d,
    i16 *h_out_spec,
    i16 *tmp_real,
    i32 *fft_work,
    i32 num_ch,
    i32 n
);

/* ============================================================================
 * 2. D16-Safe Fast EEPROM-Mirror Getters (ZERO VFP/NEON register touches!)
 * ============================================================================ */

u32 gfx_fast_param_get_u8(u32 addr);
u32 gfx_fast_param_get_u16(u32 addr);
u32 gfx_fast_param_get_u32(u32 addr);

#ifdef GFX_CHASE_HOST_TEST
/* Host test hooks for injecting mock 8 MiB EEPROM mirror and sync callback */
void gfx_fast_param_host_configure(const u8 *mirror_base, void (*sync_cb)(u32 addr));
#endif

#endif /* PRO_STOCK_AF_CHASE_NEON_H */

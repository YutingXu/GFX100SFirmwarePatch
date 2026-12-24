/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 Pro 3A (AE/AWB) & PDAF (`paf_sub0/1` + RANSAC) NEON Accelerators
 *
 * Section 2A — AE 256x64 Temporal Metering & AWB 256-Zone Stats NEON:
 *   - 0x02402cf0 : gfx_3a_gain_scale_u32_neon / gfx_3a_gain_scale_02402cf0_neon
 *   - 0x0246a154 : gfx_ae_temporal_256x64_neon (stateless row-major drop-in for 0x0246aa08)
 *                  gfx_ae_temporal_sliding_init / gfx_ae_temporal_sliding_step_neon (O(1) running sum)
 *   - 0x0249f200 : gfx_awb_zone256_pack_div_neon (replaces 0x0249f2a4 & 0x024a31c8/0x024a3254)
 *   - 0x024a2f34 : gfx_awb_zone256_accum_neon (replaces 0x024a312c)
 *                  gfx_awb_flash_diff_accum_neon (replaces 0x024a2fe8 + 1024x 0x0249eb8c!)
 *
 * Section 2B — PDAF `paf_sub0/1` Curves & AF-C `f64` RANSAC Predictor NEON:
 *   - 0x02548ab4 : gfx_pdaf_curve_accum_div_neon (replaces 0x02548f60..0x0254908c + __aeabi_uldivmod)
 *   - 0x0254650c : gfx_pdaf_curve_argmin_neon    (replaces 0x02546540..0x02546574)
 *   - 0x02559bb0 : gfx_pdaf_ransac_02559bb0_neon (full drop-in ABI replacement using origin-shifted
 *                  NEON f32 WLS + 4-wide NEON inlier scoring + division-free tolerance check)
 *
 * Stack Safety:
 *   - Fits comfortably inside TSK_SACLAC (10 KB), paf_sub0/1 (4 KB), and TSK_PHASE_AF (3 KB)
 *     including the 264 B ThreadX VFP-D32 IRQ context frame.
 */

#ifndef PRO_STOCK_3A_PDAF_NEON_H
#define PRO_STOCK_3A_PDAF_NEON_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   i8;
typedef int16_t  i16;
typedef int32_t  i32;
typedef int64_t  i64;

/* Stock GFX100S 2.13 addresses */
#define GFX_STOCK_3A_GAIN_SCALE_ADDR     0x02402CF0u
#define GFX_STOCK_AE_TEMPORAL_LOOP_ADDR  0x0246AA08u
#define GFX_STOCK_AWB_PACK_LOOP_ADDR     0x0249F2A4u
#define GFX_STOCK_AWB_FLASH_LOOP_ADDR    0x024A2FE8u
#define GFX_STOCK_AWB_ACCUM_LOOP_ADDR    0x024A312Cu
#define GFX_STOCK_AWB_DIV_LOOP1_ADDR     0x024A31C8u
#define GFX_STOCK_AWB_DIV_LOOP2_ADDR     0x024A3254u
#define GFX_STOCK_PDAF_ARGMIN_LOOP_ADDR  0x02546540u
#define GFX_STOCK_PDAF_ACCUM_LOOP_ADDR   0x02548F60u
#define GFX_STOCK_PDAF_RANSAC_ADDR       0x02559BB0u

/* ============================================================================
 * 2A. AE 256x64 Temporal Metering & AWB 256-Zone Stats NEON
 * ============================================================================ */

/* Bit-exact NEON in-place channel gain scale matching stock 0x02402cf0:
 *   buf_1024[0..1023] *= gain; buf_192[0..191] *= gain; buf_256[0..255] *= gain; */
void gfx_3a_gain_scale_u32_neon(
    u32 *buf_1024,
    u32 *buf_192,
    u32 *buf_256,
    u32 gain
);

/* Exact drop-in for stock 0x02402cf0 (reads stock gain via 0x023f124c/0x0238fd08
 * and scales 0x2C546000 / 0x2C548000 / 0x2C548650). */
void gfx_3a_gain_scale_02402cf0_neon(void);

/* Stateless bit-exact row-major NEON replacement for stock 0x0246aa08..0x0246ab18:
 *   For each channel c in 0..3 and zone z in 0..255:
 *     out[c][z] = (i16)((sum_{k=0..n_frames-1} ring[c][(head - k) & 63][z]
 *                        + weight * cur[c][z]) / denom)
 *   Zero sdiv instructions; 100% L1D-resident row-major streaming! */
void gfx_ae_temporal_256x64_neon(
    const i16 *const ring[4],
    const i16 *const cur[4],
    i16 *const out[4],
    u32 head,
    u32 n_frames,
    i32 weight,
    i32 denom
);

/* O(1) per-frame incremental sliding-window state (4,112 B, 100% L1D-resident) */
typedef struct GfxAeTemporalState {
    i32 running_sum[4][256];
    u32 valid_frames;
    u32 last_head;
    u32 initialized;
    u32 reserved;
} GfxAeTemporalState;

void gfx_ae_temporal_sliding_reset(GfxAeTemporalState *st);

/* O(1) sliding-window update: adds `new_row[4]` and (if window full) subtracts
 * `evict_row[4]`, then outputs bit-exact `(running_sum + weight*cur) / denom`! */
void gfx_ae_temporal_sliding_step_neon(
    GfxAeTemporalState *st,
    const i16 *const new_row[4],
    const i16 *const evict_row[4],
    const i16 *const cur[4],
    i16 *const out[4],
    i32 weight,
    i32 denom
);

/* Bit-exact NEON replacement for stock 0x0249f2a4 (inside 0x0249f200) and
 * 0x024a31c8 / 0x024a3254 (inside 0x024a2f34):
 *   - Copies src_4x256[1024] -> dst_4x256[1024] (32 B/iter NEON)
 *   - Divides strided_20b[i].word_at_off16 / div -> dst_div[i] for i=0..255
 *     using a single hoisted 32-bit reciprocal (ZERO udiv, 0 LSB bit-exact!) */
void gfx_awb_zone256_pack_div_neon(
    const u32 *src_4x256,
    u32 *dst_4x256,
    const u8 *strided_20b_base,
    u32 *dst_div_256,
    u32 div_val
);

/* Bit-exact NEON replacement for stock 0x024a312c..0x024a3170 (inside 0x024a2f34):
 *   dst_4x256[i] += src_4x256[i] for i = 0..1023 */
void gfx_awb_zone256_accum_neon(
    u32 *dst_4x256,
    const u32 *src_4x256
);

/* Bit-exact NEON replacement for stock 0x024a2fe8..0x024a305c + 1,024x 0x0249eb8c:
 *   Hoists scale64 = stock_0238fe28(ev_diff) ONCE and replaces 1,024 calls to
 *   64-bit __aeabi_ldivmod(x, 10000) with exact 64-bit magic reciprocal multiply!
 *   For i = 0..1023:
 *     diff = (flash[i] > amb[i]) ? (flash[i] - amb[i]) : 1
 *     dst[i] += (u32)(((i64)diff * scale64) / 10000LL) */
void gfx_awb_flash_diff_accum_neon(
    u32 *dst_4x256,
    const u32 *flash_4x256,
    const u32 *amb_4x256,
    i64 scale64
);

/* ============================================================================
 * 2B. PDAF `paf_sub0/1` Curves & AF-C RANSAC Predictor NEON
 * ============================================================================ */

/* Bit-exact NEON replacement for stock 0x02546540..0x02546574 (inside 0x0254650c):
 *   Finds first (lowest-index) strict minimum of curve[0..n_lags-1].
 *   Writes minimum value to *out_min_val (if non-NULL) and returns min index. */
u32 gfx_pdaf_curve_argmin_neon(
    const u32 *curve,
    u32 n_lags,
    u32 *out_min_val
);

/* Bit-exact NEON replacement for stock 0x02549030..0x02549088 (inside 0x02548ab4):
 *   For lag k = 0..n_lags-1 (n_lags <= 102):
 *     out_curve[k] = (u32)((sum_{m=0..n_valid-1} curves_base[valid_idx[m] * 102 + k]) / n_valid)
 *   Eliminates 102 calls to 64-bit __aeabi_uldivmod (0x025b5298)! */
void gfx_pdaf_curve_accum_div_neon(
    const u32 *curves_base,
    const u8 *valid_idx,
    u32 n_valid,
    u32 n_lags,
    u32 *out_curve
);

/* Stock 0x02559bb0 AF-C RANSAC sample & result layouts (exact byte-for-byte match) */
typedef struct GfxPdafSample {
    u32 time_ms;         /* +0x00 */
    u16 pos_u16;         /* +0x04 (used when y_mode == 0) */
    i16 pos_s16;         /* +0x06 (used when y_mode != 0 & residual target) */
    u32 weight;          /* +0x08 */
    u32 reserved;        /* +0x0C */
    const u8 *meta_ptr;  /* +0x10 (*(const u16 *)(meta_ptr + 52) == tol_div) */
} GfxPdafSample;         /* sizeof == 20 B */

typedef struct GfxPdafRansacResult {
    double a;            /* +0x00: quadratic coeff (0.0 for degree == 2) */
    double b;            /* +0x08: linear coeff */
    i32    c;            /* +0x10: rounded constant coeff */
    u32    mean_err_x100;/* +0x14: (100*err_sum + n_inliers/2) / n_inliers */
    u32    score;        /* +0x18: weighted inlier score */
    u8     n_inliers;    /* +0x1C */
    u8     best_seed;    /* +0x1D */
    u8     valid;        /* +0x1E */
    u8     degree;       /* +0x1F (2 = linear, 3 = quadratic) */
    u8     y_mode;       /* +0x20 */
    u8     pad[3];       /* +0x21..0x23 (36 B total) */
} GfxPdafRansacResult;

typedef struct GfxPdafRansacParams {
    u8     max_seeds;        /* stock EEPROM 0x4f2d (clamped <= 7) */
    u8     err_tight_thresh; /* 0x02b39958 + 0xa4 */
    u8     err_max_thresh;   /* 0x02b39958 + 0xa5 */
    u8     score_w_tight;    /* 0x02b39958 + 0xa7 */
    u8     score_w_loose;    /* 0x02b39958 + 0xa8 */
    u8     max_refine_iters; /* 0x02b39958 + 0xa9 */
    u8     seed_pct;         /* 0x02b39958 + 0xaa */
    u8     min_score_pct;    /* 0x02b39958 + 0xb8 */
    u8     early_stop_pct;   /* 0x02b39958 + 0xb9 */
    u8     pad[7];
    double max_vertex_dt;    /* 0x02b39958 + 0xb0 */
} GfxPdafRansacParams;

/* Origin-shifted NEON f32 WLS + 4-wide NEON inlier scoring engine (core of 0x02559bb0).
 * Accepts explicit params so it can be unit-tested on host AND called by the drop-in hook! */
GfxPdafRansacResult *gfx_pdaf_ransac_core_neon(
    GfxPdafRansacResult *out,
    u32 n_samples,
    const GfxPdafSample *samples,
    u32 degree,
    u32 y_mode,
    const GfxPdafRansacParams *params
);

/* Exact drop-in ABI replacement for stock 0x02559bb0 (reads stock 0x02b39958 & EEPROM 0x4f2d) */
GfxPdafRansacResult *gfx_pdaf_ransac_02559bb0_neon(
    GfxPdafRansacResult *out,
    u32 n_samples,
    const GfxPdafSample *samples,
    u32 degree,
    u32 y_mode
);

#ifdef __cplusplus
}
#endif

#endif /* PRO_STOCK_3A_PDAF_NEON_H */

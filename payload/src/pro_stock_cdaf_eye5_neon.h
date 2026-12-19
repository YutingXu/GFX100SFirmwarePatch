/*
 * GFX100S 2.13 Pro Section 2C + 2D Accelerators — Drop-In ABI Replacements
 *
 * Strictly disjoint module accelerating 6 verified hot functions across
 * CDAF 117-Zone Slope & Peak Fit (2C) and Eye-AF Stage 5 / TSK_FACE (2D):
 *
 *   2C. CDAF 117-Zone Slope, Peak Fit & Buffer Init:
 *     - 0x024740C4 -> gfx_cdaf_5pt_peak_fit_fast
 *         Translation-invariant exact int64 quadratic vertex + inline CLZ
 *         ev_log2 (eliminates 112 FP64 insns, 5 stack f64 spills, 2 vdiv.f64,
 *         5x bit-loop 0x0238f9e8 calls, and 0x024731c8 call).
 *     - 0x02476398 -> gfx_cdaf_117zone_slope_peak_neon
 *         Eliminates 3x memset, 6x 64-bit SW __aeabi_ldivmod (0x014108b4)
 *         slope divides, 3x udiv-by-100, and N x double log(double) (0x0238fbd8)
 *         via 4-wide NEON fast ln(u32) + shifted-x NEON moment accumulation.
 *     - 0x02477194 -> gfx_cdaf_117zone_init_bufs_neon
 *         Hoisted pointer-increment sentinel loops + NEON 64B/iter memset/memcpy
 *         + inlined NEON 117-zone struct & 0x7FFFFFFF fills.
 *
 *   2D. Eye-AF Stage 5 & TSK_FACE Division-Free Q16 NEON (TSK_EYES 3 KB stack!):
 *     - 0x025A53CC -> gfx_eye5_classify_pair_q16 (+ gfx_eye5_classify_pairs4_neon)
 *         Zero stack spills, register-accumulated flags, division-free Q16 /
 *         exact integer ratio checks replacing all 6 sdiv instructions; D16-safe.
 *     - 0x025A72E4 -> gfx_eye5_refine_validate_neon
 *         Fused single-lookup Q12 sin/cos 2D rotation (replaces 2x rot calls =
 *         4x sin/cos while-loop reductions) + NEON label-map zeroing.
 *     - 0x025B2858 -> gfx_tsk_face_smooth_project_neon
 *         Hoists 4x per-face EEPROM reads + loop-invariant W/H/LUT Q32 exact
 *         reciprocals (eliminates 5*N udiv stalls), fuses temporal pos+size
 *         history walk with 51-entry Q32 reciprocal LUT (eliminates 3*N udiv),
 *         and uses NEON bbox clamp/commit.
 */

#ifndef PRO_STOCK_CDAF_EYE5_NEON_H
#define PRO_STOCK_CDAF_EYE5_NEON_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t  u8;
typedef int8_t   i8;
typedef uint16_t u16;
typedef int16_t  i16;
typedef uint32_t u32;
typedef int32_t  i32;
typedef uint64_t u64;
typedef int64_t  i64;

/* Stock GFX100S 2.13 target addresses */
#define GFX_STOCK_CDAF_5PT_PEAK_ADDR        0x024740C4u
#define GFX_STOCK_CDAF_SLOPE_PEAK_ADDR      0x02476398u
#define GFX_STOCK_CDAF_INIT_BUFS_ADDR       0x02477194u
#define GFX_STOCK_EYE5_CLASSIFY_PAIR_ADDR   0x025A53CCu
#define GFX_STOCK_EYE5_REFINE_VAL_ADDR      0x025A72E4u
#define GFX_STOCK_TSK_FACE_SMOOTH_ADDR      0x025B2858u

/* ============================================================================
 * 2C. CDAF 117-Zone Slope, Peak Fit & Buffer Init (Drop-In ABI Replacements)
 * ============================================================================ */

/* Drop-in for stock 0x024740C4: 5-point parabolic CDAF peak fit */
i32 gfx_cdaf_5pt_peak_fit_fast(const u8 *in_5pt, i32 *out_peak);

/* Drop-in for stock 0x02476398: 117-zone CDAF slope validation + Gaussian peak fit */
void gfx_cdaf_117zone_slope_peak_neon(
    u8 *ctx,
    u8  zone_idx,
    i32 pos_a,
    i32 pos_b,
    u8 *out_res
);

/* Standalone Gaussian log-parabolic peak fit kernel (used by 0x02476398):
 * Fits y = ln(val[i]) vs x = pos[i] over n points (n <= 8) via NEON fast ln +
 * shifted-dx normal equations, returns peak vertex clamped to [min,max] neighbors. */
i16 gfx_cdaf_gauss_peak_fit_neon(
    const i32 *pos_arr,
    const u32 *val_arr,
    u32 start_idx,
    u32 count,
    i32 peak_idx
);

/* Drop-in for stock 0x02477194: 117-zone CDAF buffer & sentinel initialization */
void gfx_cdaf_117zone_init_bufs_neon(const u32 *cfg, const void *src_176);

/* ============================================================================
 * 2D. Eye-AF Stage 5 & TSK_FACE Division-Free Q16 NEON (TSK_EYES 3 KB Stack)
 * ============================================================================ */

/* Drop-in for stock 0x025A53CC: Eye-AF Stage 5 blob-pair geometric & intensity classifier.
 * D16-safe (0 VFP/NEON regs, tiny stack, division-free Q16/cross-multiply). */
void gfx_eye5_classify_pair_q16(
    const u8 *blob_a,
    const u8 *blob_b,
    u16      *out_flags,
    i32       img_dim
);

/* 4-pair NEON batch classifier for Stage 5 candidate pairs (division-free Q16) */
void gfx_eye5_classify_pairs4_neon(
    const u8 *const blobs_a[4],
    const u8 *const blobs_b[4],
    u16             out_flags[4][2],
    i32             img_dim
);

/* Drop-in for stock 0x025A72E4: Eye-AF Stage 5 candidate refinement & re-segmentation */
i32 gfx_eye5_refine_validate_neon(
    u16       *out_xy,
    const u16 *face_center,
    i32        scale_q10,
    const u16 *roi_info,
    i16        angle_deg,
    u16        thresh_param,
    const i16 *reseg_cfg,
    u8        *blob_arr
);

/* Drop-in for stock 0x025B2858: TSK_FACE temporal smoothing & coordinate projection */
void gfx_tsk_face_smooth_project_neon(
    void     *ctx,
    u8       *face_list,
    u8       *face_hist,
    const u8 *face_cfg
);

#ifdef GFX_HOST_BUILD
/* Host ASan/UBSan dependency-injection table (zero overhead on ARMv7 target) */
typedef struct ProCdafEye5HostHooks {
    u32 (*param_get_u8)(u32 addr);
    i32 (*cdaf_slope_metric)(const u8 *in_5pt);
    void (*cdaf_fetch_curve)(const u8 *req, u8 *curve_out);
    i32 (*cdaf_check_mono)(const u8 *curve, i8 param, const u8 *meta);
    i32 (*cdaf_check_peak_shape)(const u8 *req, const u8 *curve, const u8 *cfg_blk);
    u8  *cdaf_global_state;   /* replaces 0x03455f2c */
    const u8 *log2_frac_lut;  /* replaces 0x0275a9f8 */
    const u32 *cdaf_init_8b;  /* replaces 0x02810a3c */

    i32 (*eye5_pick_best)(i16 *out_score, u16 *out_xy, const u16 *roi, u16 thr, u8 *blobs);
    void (*eye5_score_blob)(i16 *out_score, const u8 *blob, const u16 *roi, u16 thr);
    i32 (*eye5_reseg)(u8 *blobs, u16 *cnt_out, u16 *label_map, u8 *work_buf,
                      u32 w, u32 h, const i16 *cfg);
    u16 *eye5_label_map;      /* replaces 0x03ad8504 */
    u8  *eye5_work_buf;       /* replaces 0x03ab9644 */
    const i16 *cos_q12_lut;   /* replaces 0x02874ea8 */
    const i16 *sin_q12_lut;   /* replaces 0x02874edc */

    void (*face_prep)(const u8 *cfg, void *ctx, u32 a2, u32 a3, u8 *out_tmp);
    void (*face_copy_unmatched)(u8 *hist, u32 slot, u32 idx, u8 *p1, u8 *p2, i32 dx, i32 dy);
    void (*face_query_flags)(u8 *f0, u8 *f1, u32 slot, u32 idx, u8 *hist);
    u32 (*face_track_step)(u32 ch, void *ctx, u8 *cur, u8 *prev, u32 age,
                           i32 dx, i32 dy, u32 flag, u32 f0, u32 f1, const u8 *cfg);
    void (*face_smooth_sz)(u32 ch, void *ctx, u16 *sz_ptr, u32 prev_sz, const u8 *cfg);
    void (*face_smooth_pos)(u16 *sz_dst, u8 *hist_cur, u8 *hist_prev, const u8 *cfg,
                            u32 flag, u32 a5, u32 a6);
    void (*face_filter_axis)(u8 *dst_cur, u8 *flag_cur, u32 *val_io, u32 prev_val,
                             u32 prev_flag, u32 prev_sz, u32 thresh, const u8 *cfg,
                             u32 jump_flag, u8 *p1, u8 *p2, u8 *p3, u8 *p4, u32 mode_byte);
    void (*face_commit_hist)(u8 *hist, u32 slot, u32 idx, u8 *p1, u8 *p2);
    u8  *face_mode_ptr;       /* replaces 0x03adedbc */
    const u8 *face_w_scale;   /* replaces 0x0287646c */
    const u8 *face_h_scale;   /* replaces 0x02876b18 */
    const u16 *face_lut_scale;/* replaces 0x02876374 */
} ProCdafEye5HostHooks;

extern ProCdafEye5HostHooks g_pro_cdaf_eye5_host_hooks;
#endif

#ifdef __cplusplus
}
#endif

#endif /* PRO_STOCK_CDAF_EYE5_NEON_H */

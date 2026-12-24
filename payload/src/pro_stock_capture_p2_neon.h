/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_STOCK_CAPTURE_P2_NEON_H
#define GFX100S_PRO_STOCK_CAPTURE_P2_NEON_H

#include <stdint.h>

/*
 * GFX100S 2.13 Stock Capture Pipeline Phase-2 Accelerators (Section 2E)
 *
 * Strictly disjoint standalone module targeting 3 verified capture bottlenecks:
 *   1. recbfDetectFP 102 MP NEON (0x021e0d30 -> 0x021decf0 & 0x021dfc54):
 *      - 16x16 Bayer block average over 11664x8736 (101.9M px): replaces
 *        per-pixel smull + stack-spill + RMW with NEON vpadal.u16 (64 B/iter).
 *      - Masked 4096-bin histogram + boxcar + peak/tail threshold (0x021dfc54):
 *        NEON 16-px masked shift + all-zero block skip + exact stock post-pass.
 *   2. Hoisted recbfCorrectPreDefect (0x022a2e44 [12-bit] & 0x022a4ac8 [10-bit]):
 *      - Pure D16-safe integer hoisted stride/row pointers + bulk word fills,
 *        eliminating 24x/iter stride reloads, mul/mla, and divide-by-3 umull.
 *   3. Adaptive Single-Pass HW JPEG Rate-Control (0x0233c470 / 0x021cdc34 /
 *      0x021cdba8 / 0x021cd898 / 0x021cd834):
 *      - Strictly D16-safe (ZERO VFP/NEON/D16..D31): zero-ldivmod exact power
 *        estimator, fast unrolled quant-table scaler, and burst scene-history
 *        Q predictor + 2-point log-secant updater collapsing 2-3 HW passes -> 1.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. recbfDetectFP (0x021e0d30 / 0x021decf0 / 0x021dfc54)
 * ========================================================================= */

#define PRO_DETECTFP_FULL_W        11664u
#define PRO_DETECTFP_FULL_H        8736u
#define PRO_DETECTFP_BLOCK_W       729u    /* 11664 / 16 */
#define PRO_DETECTFP_BLOCK_H       546u    /* 8736 / 16 */
#define PRO_DETECTFP_HIST_BINS     4096u
#define PRO_DETECTFP_ERR_REJECT    (-255)  /* stock 0xFFFFFF01 (mvn #254) */

/* Stock 0x021decf0 ctx prefix (r0): raw_ptr at +0x04, stride_bytes u16 at +0x08 */
typedef struct ProDetectFpCtx {
    uint32_t reserved_00;
    uint32_t raw_ptr;          /* +0x04: byte address of raw Bayer u16 frame */
    uint16_t raw_stride_bytes; /* +0x08: row stride in bytes (stock masks & ~1) */
    uint16_t reserved_0a;
} ProDetectFpCtx;

/* Stock 0x021dfc54 stage descriptor (r2), byte-exact offsets */
typedef struct ProDetectFpStageDesc {
    uint32_t pass_idx;         /* +0x00 */
    uint32_t w;                /* +0x04 */
    uint32_t h;                /* +0x08 */
    uint32_t stride_src;       /* +0x0c (in uint16_t pixels) */
    uint32_t stride_mask;      /* +0x10 (in uint16_t pixels) */
    uint16_t out_thresh;       /* +0x14 (output threshold << 4) */
    uint16_t reserved_16;
    uint32_t reserved_18;
    uint32_t reserved_1c;
    uint32_t reserved_20;
    uint32_t reserved_24;
    const uint16_t *src_ptr;   /* +0x28 */
    const uint16_t *mask_ptr;  /* +0x2c */
} ProDetectFpStageDesc;

/* Stock cfgdata scalars read by 0x021dfc54 */
typedef struct ProDetectFpHistCfg {
    uint8_t  smooth_win;       /* cfg[0x1d99] */
    uint8_t  c_mul;            /* cfg[0x1d9c] */
    uint8_t  c_div;            /* cfg[0x1d9d] */
    uint8_t  pad0;
    uint16_t min_peak;         /* cfg_u16[0x1d9a] */
    int16_t  c_off;            /* cfg_s16[0x1d9e] */
    uint16_t tail_lim;         /* cfg_u16[0x1da1 + 2 * pass_idx] */
    uint16_t pad1;
} ProDetectFpHistCfg;

/*
 * 100% bit-exact NEON replacement for stock 0x021decf0 (11664x8736 16x16 block avg).
 * Writes 256 normalized uint32_t block averages to grid_256.
 * Returns 0 if max_thresh > max(grid_256), else -255 (0xFFFFFF01).
 */
int32_t gfx_pro_detectfp_grid16_neon(const uint8_t *raw_base,
                                     uint32_t raw_stride_bytes,
                                     uint32_t *grid_256,
                                     uint32_t max_thresh);

/* Parameterized 16x16 block average for arbitrary block_w x block_h (unit/host testing). */
int32_t gfx_pro_detectfp_grid16_rect_neon(const uint8_t *start_ptr,
                                          uint32_t stride_bytes,
                                          uint32_t block_w,
                                          uint32_t block_h,
                                          uint32_t *grid_256,
                                          uint32_t max_thresh);

/* Stock-ABI drop-in wrapper for 0x021decf0 (takes stock ctx + grid_256 + thresh).
 * NOTE: Stock 0x021decf0 is 2-arg (ctx, grid_256) and reads max_thresh from 0x0129D578(0x1D95)
 *       at 0x021DEF74 — any live trampoline at 0x021decf0 MUST fetch max_thresh first! */
int32_t gfx_pro_detectfp_grid16_stock_hook(const ProDetectFpCtx *ctx,
                                           uint32_t *grid_256,
                                           uint32_t max_thresh);

/*
 * 100% bit-exact NEON replacement for stock 0x021dfc54:
 *   - hist_8192: caller scratch of 8192 uint32_t (hist[0..4095], smooth[0..4095])
 *   - desc: stock stage descriptor (writes desc->out_thresh on success)
 *   - cfg: stock cfgdata parameters
 * Returns 0 on success, -255 (0xFFFFFF01) on reject.
 */
int32_t gfx_pro_detectfp_hist_neon(uint32_t *hist_8192,
                                   ProDetectFpStageDesc *desc,
                                   const ProDetectFpHistCfg *cfg);

/* =========================================================================
 * 2. Hoisted recbfCorrectPreDefect (0x022a2e44 [12-bit] & 0x022a4ac8 [10-bit])
 * ========================================================================= */

/* Stock buf descriptor (r1) layout for 0x022a2e44 and 0x022a4ac8 */
typedef struct ProPreDefectBuf {
    uint32_t reserved_00;
    uint32_t va;               /* +0x04 */
    uint32_t off;              /* +0x08 */
    uint32_t reserved_0c;
    uint32_t base_off;         /* +0x10 */
    uint32_t reserved_14;
    uint32_t reserved_18;
    uint32_t stride;           /* +0x1c (bytes per row; 10-bit masks & ~3) */
    uint32_t w_field;          /* +0x20 (12-bit: byte width; 10-bit: byte width /4*3) */
    uint32_t buf_h;            /* +0x24 */
} ProPreDefectBuf;

/*
 * 100% bit-exact, D16-safe hoisted replacement for stock 0x022a2e44 (12-bit packed).
 * base = (uint8_t*)(buf->va + buf->off - buf->base_off), act_w = ctx[+0x860], act_h = ctx[+0x864].
 */
void gfx_pro_predefect_12bit_hoisted(uint8_t *base,
                                     uint32_t stride,
                                     uint32_t w_field,
                                     uint32_t buf_h,
                                     uint32_t act_w,
                                     uint32_t act_h);

/* Stock-ABI drop-in wrapper for 0x022a2e44(const void *ctx, const ProPreDefectBuf *buf). */
void gfx_pro_predefect_12bit_stock_hook(const void *ctx,
                                        const ProPreDefectBuf *buf);

/*
 * 100% bit-exact, D16-safe hoisted replacement for stock 0x022a4ac8 (10-bit packed 3 px/word).
 */
void gfx_pro_predefect_10bit_hoisted(uint8_t *base,
                                     uint32_t stride,
                                     uint32_t w_field,
                                     uint32_t buf_h,
                                     uint32_t act_w,
                                     uint32_t act_h);

/* Stock-ABI drop-in wrapper for 0x022a4ac8(const void *ctx, const ProPreDefectBuf *buf). */
void gfx_pro_predefect_10bit_stock_hook(const void *ctx,
                                        const ProPreDefectBuf *buf);

/* =========================================================================
 * 3. Adaptive Single-Pass HW JPEG Rate-Control (0x0233c470 / 0x021cdc34 /
 *    0x021cdba8 / 0x021cd898 / 0x021cd834) — STRICTLY D16-SAFE (ZERO VFP/NEON)
 * ========================================================================= */

#define PRO_JPEG_RC_HIST_SLOTS     8u
#define PRO_JPEG_RC_BURST_WIN_MS   2500u
#define PRO_JPEG_RC_ALPHA_MIN_Q10  512
#define PRO_JPEG_RC_ALPHA_MAX_Q10  1536

/* 0% CPU SUPER FINE / JPEG ULTRA (4:2:2 Q~98-99 inside stock 40 MiB SDRAM / 36 MiB HW cap) */
#define PRO_JPEG_ULTRA_Q98_INIT     48u                     /* Q~98 */
#define PRO_JPEG_ULTRA_Q_INIT       36u                     /* Q~98-99: Luma AC 1..4, Chroma AC 1..3 */
#define PRO_JPEG_ULTRA_LIMIT_BYTES  (35u * 1024u * 1024u)   /* 36,700,160 B (< 36 MiB 0.9x40MiB HW cap) */
#define PRO_JPEG_ULTRA_MIN_STILL_W  4000u                   /* skip 160x120 thumb & 640x480 preview */
#define PRO_JPEG_ULTRA_MIN_STILL_H  1480u

/* Matches gfx_pro_native_menus_get_jpeg_hdr() 1:1 (PRO_MENU_PRO_JPEG_HDR) */
#define PRO_JPEG_HDR_MODE_STOCK       0u
#define PRO_JPEG_HDR_MODE_ULTRA_Q98   1u
#define PRO_JPEG_HDR_MODE_MAX_Q99     2u
#define PRO_JPEG_HDR_MODE_ULTRA_HDR   3u
#define PRO_JPEG_HDR_MODE_HLG_HIF     4u
#define PRO_JPEG_HDR_MODE_PQ_HIF 5u

/* Stock 0x03adfd7c / 0x03ae0ac0 20-byte RC parameter entry returned by 0x042f4de8 */
typedef struct ProJpegRcStockParam20 {
    uint32_t q_init;           /* +0x00 */
    uint32_t cur_limit;        /* +0x04 */
    uint32_t alpha_q10;        /* +0x08 (stock default 2560 = 2.50) */
    uint32_t reserved_0c;      /* +0x0c */
    uint32_t limit_bytes;      /* +0x10 */
} ProJpegRcStockParam20;

typedef struct ProJpegRcHistEntry {
    uint32_t key;              /* hash of (w, h, quality_mode, iso_bucket) */
    uint32_t last_ms;          /* timestamp of last converged shot */
    int32_t  last_q;           /* converged Q scale factor */
    int32_t  last_target;      /* target byte budget of last shot */
    int32_t  alpha_q10;        /* learned empirical elasticity in Q10 */
    uint8_t  valid;
    uint8_t  consecutive_hits;
    uint16_t pad;
} ProJpegRcHistEntry;

typedef struct ProJpegRcHistory {
    ProJpegRcHistEntry slots[PRO_JPEG_RC_HIST_SLOTS];
    uint32_t lru_clock;
    uint32_t total_frames;
    uint32_t single_pass_hits;
    uint32_t saved_hw_passes;
} ProJpegRcHistory;

typedef enum ProJpegRcDecision {
    PRO_JPEG_RC_ACCEPT   = 0,  /* pass accepted, stop encoding */
    PRO_JPEG_RC_RETRY    = 1,  /* re-encode with sess->next_q */
    PRO_JPEG_RC_FAIL_MAX = 2   /* exceeded max retries (stock returns 512) */
} ProJpegRcDecision;

typedef struct ProJpegRcSession {
    uint32_t key;
    int32_t  target_bytes;     /* stock [r4, #0x304][0] (95% of limit) */
    int32_t  limit_bytes;      /* stock [r4, #0x3d8] (hard HW buffer cap) */
    int32_t  max_retries;      /* >0: overflow-only; <0: +-5% convergence */
    int32_t  alpha_q10;        /* stock param[+0x04] */
    int32_t  bias;             /* stock param[+0x08] */
    int32_t  min_q;            /* >= 1 (or cfg[0x261]) */
    int32_t  max_q;            /* upper Q clamp (e.g. 65535) */
    int32_t  iter;             /* current pass count (1-based after pass 1) */
    int32_t  cur_q;            /* Q used for current pass */
    int32_t  prev_q;           /* Q from previous pass (for 2-pt secant) */
    int32_t  prev_bytes;       /* bytes from previous pass */
    int32_t  next_q;           /* output: next Q if PRO_JPEG_RC_RETRY */
    uint8_t  has_prev;
    uint8_t  warm_started;
    uint16_t pad;
} ProJpegRcSession;

/*
 * 100% bit-exact D16-safe replacement for stock 0x021cd898 (6-term Q13 binomial
 * series for (ratio_q10/1024)^(alpha_q10/1024) * 1024) with ZERO __aeabi_ldivmod!
 */
int32_t gfx_pro_jpeg_rc_pow_q10(int32_t ratio_q10, int32_t alpha_q10);

/*
 * 100% bit-exact D16-safe replacement for stock 0x021cdba8 / 0x021cdc34
 * next-Q calculation with ZERO __aeabi_ldivmod!
 */
int32_t gfx_pro_jpeg_rc_next_q_stock(int32_t target_bytes,
                                     int32_t actual_bytes,
                                     int32_t prev_q,
                                     int32_t alpha_q10,
                                     int32_t bias,
                                     int32_t min_q);

/* 4-arg stock-ABI drop-in hook matching 0x021cdc34(iter, actual, prev_q, param3). */
int32_t gfx_pro_jpeg_rc_next_q_stock_hook(uint32_t iter,
                                          int32_t actual_bytes,
                                          int32_t prev_q,
                                          const int32_t *param3);

/*
 * 100% bit-exact D16-safe replacement for stock 0x021cd834 (64-byte zigzag
 * quantization table scaler; dst[0]=1, dst[1..63]=clamp((src[zz[i]]*q*f)>>10,1,255)).
 * shadow_qt_64 may be NULL if caller does not need stock's 0x0354cac0 mirror.
 */
void gfx_pro_jpeg_scale_qtable_fast(const uint8_t *base_qt_64,
                                    uint8_t *out_qt_64,
                                    uint8_t *shadow_qt_64,
                                    uint32_t q_scale,
                                    uint32_t factor);

/* Build compact scene key from (width, height, quality_mode, iso_bucket). */
uint32_t gfx_pro_jpeg_rc_make_key(uint16_t width,
                                  uint16_t height,
                                  uint8_t quality_mode,
                                  uint8_t iso_bucket);

/* Initialize adaptive history table (zero-alloc, safe in BSS). */
void gfx_pro_jpeg_rc_hist_init(ProJpegRcHistory *hist);

/*
 * Begin a JPEG encode session (replacement for stock 0x0233c470 pass-1 q_init).
 * Warm-starts Q from recent burst/scene history with +3% overflow safety margin
 * to hit 1 single HW JPEG pass; falls back to stock_q_init on cold start.
 */
int32_t gfx_pro_jpeg_rc_begin(ProJpegRcHistory *hist,
                              ProJpegRcSession *sess,
                              uint32_t key,
                              int32_t stock_q_init,
                              int32_t target_bytes,
                              int32_t limit_bytes,
                              int32_t max_retries,
                              int32_t alpha_q10,
                              int32_t bias,
                              int32_t min_q,
                              int32_t max_q,
                              uint32_t now_ms);

/*
 * Evaluate HW JPEG pass completion (replacement for stock 0x0233c470 loop tail).
 * Updates scene history on accept, or computes adaptive next_q (2-pt secant or
 * learned-alpha power update) on retry.
 */
ProJpegRcDecision gfx_pro_jpeg_rc_step(ProJpegRcHistory *hist,
                                       ProJpegRcSession *sess,
                                       int32_t actual_bytes,
                                       uint8_t hw_overflow,
                                       uint32_t now_ms);

/*
 * 0% CPU SUPER FINE / JPEG ULTRA parameter override (strictly D16-safe).
 * Applies q_init = 36 (Q~98-99 on stock 4:2:2 quant tables) and limit_bytes =
 * min(35 MiB, 0.9 * sdram_buf_bytes) for full/medium/small stills (>= 4000x1480),
 * leaving thumbnails/previews untouched. Pair with gfx_pro_jpeg_rc_begin/step so
 * extreme high-ISO frames overflow-backoff safely inside the 36 MiB HW cap.
 * Returns 1 if ULTRA was applied, 0 if left at stock settings.
 */
uint8_t gfx_pro_jpeg_ultra_apply_params(ProJpegRcStockParam20 *param,
                                        uint16_t width,
                                        uint16_t height,
                                        uint32_t sdram_buf_bytes,
                                        uint8_t ultra_enabled);

/*
 * Real-silicon SAFE Copy-On-Write override for 0x042F4DE8 (global 0x03ADFD7C) & 0x0233C7DC:
 *   - NEVER mutates src_param (global 0x03ADFD7C)! Copies into out_cow_param.
 *   - Supports all PRO_MENU_PRO_JPEG_HDR modes (0..5; Q98=48, Q99=36).
 *   - Always outputs *out_safe_hard_cap <= 0.9 * sdram_buf_bytes (prevents 0x0233C7DC
 *     `limit_bytes * 2` from turning 35 MiB into 70 MiB on a 40 MiB SDRAM buffer!).
 * Returns 1 if ULTRA Q98/Q99 override was applied, 0 if left at stock copy.
 */
uint8_t gfx_pro_jpeg_ultra_apply_mode_cow(const ProJpegRcStockParam20 *src_param,
                                          ProJpegRcStockParam20 *out_cow_param,
                                          uint16_t width,
                                          uint16_t height,
                                          uint32_t sdram_buf_bytes,
                                          uint8_t jpeg_hdr_mode,
                                          uint32_t *out_safe_hard_cap);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_STOCK_CAPTURE_P2_NEON_H */

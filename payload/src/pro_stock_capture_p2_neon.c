#include "pro_stock_capture_p2_neon.h"

/*
 * HARDWARE LAW (Topaz XP4 Cortex-A7 = VFPv4-D16 ONLY: ZERO NEON, ZERO D16..D31):
 * Force strict no-neon,no-d32 across the ENTIRE translation unit so even builds
 * invoked with -mfpu=neon emit ZERO NEON (0xF2/F3/F4) and ZERO D16..D31!
 */
#if defined(__arm__) && defined(__clang__)
#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))), apply_to = function)
#define PRO_P2_NO_NEON __attribute__((target("no-neon,no-d32")))
#else
#define PRO_P2_NO_NEON
#endif

/* =========================================================================
 * 1. recbfDetectFP 102 MP ARMv7 Core SIMD (0x021decf0 & 0x021dfc54)
 *    Uses 4-byte aligned ldmia + uxtah/uxtah ror #16 (16 px/iter, ~1.1 insn/px),
 *    ZERO NEON, ZERO VFP, 100% bit-exact uint32 wrap semantics!
 * ========================================================================= */

static inline uint32_t detectfp_sum_aligned_u16_armv7(const uint16_t *row, uint32_t count) {
    uint32_t a0 = 0u, a1 = 0u;
    uint32_t i = 0u;
#if defined(__arm__)
    for (; i + 16u <= count; i += 16u) {
        const uint32_t *wp = (const uint32_t *)(const void *)(row + i);
        __asm__ volatile(
            "pld [%[wp], #64]\n\t"
            "ldmia %[wp], {r2, r3, r4, r5, r6, r7, r8, r9}\n\t"
            "uxtah %[a0], %[a0], r2\n\t"
            "uxtah %[a1], %[a1], r2, ror #16\n\t"
            "uxtah %[a0], %[a0], r3\n\t"
            "uxtah %[a1], %[a1], r3, ror #16\n\t"
            "uxtah %[a0], %[a0], r4\n\t"
            "uxtah %[a1], %[a1], r4, ror #16\n\t"
            "uxtah %[a0], %[a0], r5\n\t"
            "uxtah %[a1], %[a1], r5, ror #16\n\t"
            "uxtah %[a0], %[a0], r6\n\t"
            "uxtah %[a1], %[a1], r6, ror #16\n\t"
            "uxtah %[a0], %[a0], r7\n\t"
            "uxtah %[a1], %[a1], r7, ror #16\n\t"
            "uxtah %[a0], %[a0], r8\n\t"
            "uxtah %[a1], %[a1], r8, ror #16\n\t"
            "uxtah %[a0], %[a0], r9\n\t"
            "uxtah %[a1], %[a1], r9, ror #16\n\t"
            : [a0] "+r"(a0), [a1] "+r"(a1)
            : [wp] "r"(wp)
            : "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "memory"
        );
    }
    for (; i + 8u <= count; i += 8u) {
        const uint32_t *wp = (const uint32_t *)(const void *)(row + i);
        __asm__ volatile(
            "ldmia %[wp], {r2, r3, r4, r5}\n\t"
            "uxtah %[a0], %[a0], r2\n\t"
            "uxtah %[a1], %[a1], r2, ror #16\n\t"
            "uxtah %[a0], %[a0], r3\n\t"
            "uxtah %[a1], %[a1], r3, ror #16\n\t"
            "uxtah %[a0], %[a0], r4\n\t"
            "uxtah %[a1], %[a1], r4, ror #16\n\t"
            "uxtah %[a0], %[a0], r5\n\t"
            "uxtah %[a1], %[a1], r5, ror #16\n\t"
            : [a0] "+r"(a0), [a1] "+r"(a1)
            : [wp] "r"(wp)
            : "r2", "r3", "r4", "r5", "memory"
        );
    }
#endif
    uint32_t sum = a0 + a1;
    for (; i < count; ++i) {
        sum += row[i];
    }
    return sum;
}

static inline uint32_t detectfp_sum_row_u16_neon(const uint16_t *row, uint32_t count) {
    uint32_t sum = 0u;
    if (count == 0u) {
        return 0u;
    }
    /* Peel 1 halfword if row is only 2-byte aligned (ldmia strictly requires 4-byte align!) */
    if (((uintptr_t)row & 3u) != 0u) {
        sum += *row++;
        --count;
    }
    if (((uintptr_t)row & 3u) == 0u) {
        return sum + detectfp_sum_aligned_u16_armv7(row, count);
    }
    for (uint32_t i = 0u; i < count; ++i) {
        sum += row[i];
    }
    return sum;
}

/*
 * Fast specialized 729-pixel block row sum (11664 / 16 = 729 = 1 + 45*16 + 8).
 * Handles both even (4-byte aligned) and odd (2-byte aligned) block columns safely!
 * Matches stock 0x021ded68..0x021ded98 uint32_t wrap semantics identically.
 */
static inline uint32_t detectfp_sum_729_u16_neon(const uint16_t *row) {
    uint32_t sum = 0u;
    const uint16_t *p = row;
    if (((uintptr_t)p & 2u) != 0u) {
        sum = *p++;
        return sum + detectfp_sum_aligned_u16_armv7(p, 728u);
    }
    return detectfp_sum_aligned_u16_armv7(p, 728u) + (uint32_t)p[728];
}

int32_t gfx_pro_detectfp_grid16_neon(const uint8_t *raw_base,
                                     uint32_t raw_stride_bytes,
                                     uint32_t *grid_256,
                                     uint32_t max_thresh) {
    if (!raw_base || !grid_256) {
        return PRO_DETECTFP_ERR_REJECT;
    }

    /* Exact stock 0x021ded24..0x021ded44 stride & 6-row optical-black skip */
    uint32_t half = (raw_stride_bytes & 0xFFFFu) >> 1;
    const uint8_t *row_ptr = raw_base + (12u * half);
    uint32_t stride_bytes = half << 1;

    uint32_t max_val = 0u;
    for (uint32_t by = 0u; by < 16u; ++by) {
        uint32_t acc[16];
        for (uint32_t bx = 0u; bx < 16u; ++bx) {
            acc[bx] = 0u;
        }
        for (uint32_t dy = 0u; dy < PRO_DETECTFP_BLOCK_H; ++dy) {
            const uint16_t *src = (const uint16_t *)row_ptr;
            for (uint32_t bx = 0u; bx < 16u; ++bx) {
                acc[bx] += detectfp_sum_729_u16_neon(src);
                src += PRO_DETECTFP_BLOCK_W;
            }
            row_ptr += stride_bytes;
        }
        /* Exact stock 0x021dedb0..0x021def70 normalization: (sum * 0xA899D033) >> 50 */
        uint32_t *dst = grid_256 + (by << 4);
        for (uint32_t bx = 0u; bx < 16u; ++bx) {
            uint32_t norm = (uint32_t)(((uint64_t)acc[bx] * 0xA899D033ULL) >> 50);
            dst[bx] = norm;
            if (norm > max_val) {
                max_val = norm;
            }
        }
    }

    /* Stock 0x021def80: cmp r0, max_val; movhi r0, #0; mvnls r0, #254 */
    return (max_thresh > max_val) ? 0 : PRO_DETECTFP_ERR_REJECT;
}

int32_t gfx_pro_detectfp_grid16_rect_neon(const uint8_t *start_ptr,
                                          uint32_t stride_bytes,
                                          uint32_t block_w,
                                          uint32_t block_h,
                                          uint32_t *grid_256,
                                          uint32_t max_thresh) {
    if (!start_ptr || !grid_256 || block_w == 0u || block_h == 0u) {
        return PRO_DETECTFP_ERR_REJECT;
    }

    const uint8_t *row_ptr = start_ptr;
    uint32_t area = block_w * block_h;
    uint32_t max_val = 0u;

    for (uint32_t by = 0u; by < 16u; ++by) {
        uint32_t acc[16];
        for (uint32_t bx = 0u; bx < 16u; ++bx) {
            acc[bx] = 0u;
        }
        for (uint32_t dy = 0u; dy < block_h; ++dy) {
            const uint16_t *src = (const uint16_t *)row_ptr;
            for (uint32_t bx = 0u; bx < 16u; ++bx) {
                acc[bx] += detectfp_sum_row_u16_neon(src, block_w);
                src += block_w;
            }
            row_ptr += stride_bytes;
        }
        uint32_t *dst = grid_256 + (by << 4);
        for (uint32_t bx = 0u; bx < 16u; ++bx) {
            uint32_t norm = (area == 398034u)
                ? (uint32_t)(((uint64_t)acc[bx] * 0xA899D033ULL) >> 50)
                : (acc[bx] / area);
            dst[bx] = norm;
            if (norm > max_val) {
                max_val = norm;
            }
        }
    }

    return (max_thresh > max_val) ? 0 : PRO_DETECTFP_ERR_REJECT;
}

int32_t gfx_pro_detectfp_grid16_stock_hook(const ProDetectFpCtx *ctx,
                                           uint32_t *grid_256,
                                           uint32_t max_thresh) {
    if (!ctx || !grid_256) {
        return PRO_DETECTFP_ERR_REJECT;
    }
    const uint8_t *raw_base = (const uint8_t *)(uintptr_t)ctx->raw_ptr;
    return gfx_pro_detectfp_grid16_neon(raw_base, (uint32_t)ctx->raw_stride_bytes,
                                        grid_256, max_thresh);
}

/*
 * Fast zeroing of 8192 uint32_t (32 KiB) using ARMv7 stmia (32 B/iter, ZERO NEON).
 */
static inline void detectfp_zero_u32_neon(uint32_t *dst, uint32_t count) {
    uint32_t i = 0u;
#if defined(__arm__)
    if (((uintptr_t)dst & 3u) == 0u && count >= 8u) {
        uint32_t *p = dst;
        uint32_t blocks = count >> 3;
        i = blocks << 3;
        __asm__ volatile(
            "mov r2, #0\n\t"
            "mov r3, #0\n\t"
            "mov r4, #0\n\t"
            "mov r5, #0\n\t"
            "mov r6, #0\n\t"
            "mov r7, #0\n\t"
            "mov r8, #0\n\t"
            "mov r9, #0\n\t"
            "1:\n\t"
            "stmia %[p]!, {r2, r3, r4, r5, r6, r7, r8, r9}\n\t"
            "subs %[n], %[n], #1\n\t"
            "bne 1b\n\t"
            : [p] "+r"(p), [n] "+r"(blocks)
            :
            : "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "cc", "memory"
        );
    }
#endif
    for (; i < count; ++i) {
        dst[i] = 0u;
    }
}

static inline uint32_t detectfp_load_u32(const void *p) {
    uint32_t v;
    __builtin_memcpy(&v, p, 4);
    return v;
}

int32_t gfx_pro_detectfp_hist_neon(uint32_t *hist_8192,
                                   ProDetectFpStageDesc *desc,
                                   const ProDetectFpHistCfg *cfg) {
    if (!hist_8192 || !desc || !cfg) {
        return PRO_DETECTFP_ERR_REJECT;
    }

    uint32_t *hist = hist_8192;
    uint32_t *smooth = hist_8192 + PRO_DETECTFP_HIST_BINS;

    /* Zero both 16 KiB tables (replaces 2x stock 0x012ba1b4 memset calls) */
    detectfp_zero_u32_neon(hist_8192, PRO_DETECTFP_HIST_BINS * 2u);

    uint32_t w = desc->w;
    uint32_t h = desc->h;

    /* Stock 0x021dfcb8..0x021dfcc8: skip when h <= 4 or w <= 4 (safe guard) */
    if (h >= 5u && w >= 5u && desc->src_ptr && desc->mask_ptr) {
        uint32_t inner_w = w - 4u;
        uint32_t inner_h = h - 4u;
        const uint16_t *src_row = desc->src_ptr + (desc->stride_src * 2u) + 2u;
        const uint16_t *msk_row = desc->mask_ptr + (desc->stride_mask * 2u) + 2u;

        for (uint32_t y = 0u; y < inner_h; ++y) {
            uint32_t x = 0u;
            /*
             * ARMv7 4-pixel packed fast path (ZERO NEON, ZERO stack bounce):
             * Tests mask bit 7 across 4 pixels simultaneously with `(m0 | m1) & 0x00800080u`.
             * When clear (common case), extracts 4x 12-bit bins via hardware `ubfx` directly!
             */
            for (; x + 4u <= inner_w; x += 4u) {
                if ((x & 15u) == 0u) {
                    __builtin_prefetch(src_row + x + 64u, 0, 0);
                    __builtin_prefetch(msk_row + x + 64u, 0, 0);
                }
                uint32_t m0 = detectfp_load_u32(msk_row + x);
                uint32_t m1 = detectfp_load_u32(msk_row + x + 2u);
                uint32_t s0 = detectfp_load_u32(src_row + x);
                uint32_t s1 = detectfp_load_u32(src_row + x + 2u);
                if (((m0 | m1) & 0x00800080u) == 0u) {
                    hist[(s0 >> 4)  & 0xFFFu]++;
                    hist[(s0 >> 20) & 0xFFFu]++;
                    hist[(s1 >> 4)  & 0xFFFu]++;
                    hist[(s1 >> 20) & 0xFFFu]++;
                } else {
                    hist[((m0 & 0x00000080u) == 0u) ? ((s0 >> 4)  & 0xFFFu) : 0u]++;
                    hist[((m0 & 0x00800000u) == 0u) ? ((s0 >> 20) & 0xFFFu) : 0u]++;
                    hist[((m1 & 0x00000080u) == 0u) ? ((s1 >> 4)  & 0xFFFu) : 0u]++;
                    hist[((m1 & 0x00800000u) == 0u) ? ((s1 >> 20) & 0xFFFu) : 0u]++;
                }
            }
            for (; x < inner_w; ++x) {
                uint32_t bin = ((msk_row[x] & 0x80u) == 0u)
                                   ? (((uint32_t)src_row[x] >> 4) & 0xFFFu)
                                   : 0u;
                hist[bin]++;
            }
            src_row += desc->stride_src;
            msk_row += desc->stride_mask;
        }
    }

    /* Step 3: Exact stock boxcar smoothing (0x021dfd4c..0x021dfe14) */
    uint32_t win = (uint32_t)cfg->smooth_win;
    if (win <= 1u) {
        uint32_t i = 0u;
#if defined(__arm__)
        if ((((uintptr_t)hist | (uintptr_t)smooth) & 3u) == 0u) {
            const uint32_t *sp = hist;
            uint32_t *dp = smooth;
            uint32_t blocks = PRO_DETECTFP_HIST_BINS >> 3;
            i = blocks << 3;
            __asm__ volatile(
                "1:\n\t"
                "ldmia %[sp]!, {r2, r3, r4, r5, r6, r7, r8, r9}\n\t"
                "stmia %[dp]!, {r2, r3, r4, r5, r6, r7, r8, r9}\n\t"
                "subs %[n], %[n], #1\n\t"
                "bne 1b\n\t"
                : [sp] "+r"(sp), [dp] "+r"(dp), [n] "+r"(blocks)
                :
                : "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "cc", "memory"
            );
        }
#endif
        for (; i < PRO_DETECTFP_HIST_BINS; ++i) {
            smooth[i] = hist[i];
        }
    } else {
        uint32_t half = win >> 1;
        for (uint32_t i = 0u; i < half; ++i) {
            smooth[i] = hist[i];
            smooth[PRO_DETECTFP_HIST_BINS - 1u - i] = hist[PRO_DETECTFP_HIST_BINS - 1u - i];
        }
        uint32_t acc = 0u;
        for (uint32_t i = 0u; i < win; ++i) {
            acc += hist[i];
        }
        smooth[half] = acc / win;
        for (uint32_t k = win; k < PRO_DETECTFP_HIST_BINS; ++k) {
            acc += hist[k] - hist[k - win];
            smooth[k - half] = acc / win;
        }
    }

    /* Step 4: Find argmax peak_bin of smooth[0..4095] (strict >) */
    uint32_t peak_bin = 0u;
    uint32_t peak_val = 0u;
    for (uint32_t i = 0u; i < PRO_DETECTFP_HIST_BINS; ++i) {
        uint32_t v = smooth[i];
        if (v > peak_val) {
            peak_val = v;
            peak_bin = i;
        }
    }

    /* Step 5: Exact stock half-width + tail-limit threshold (0x021dfe4c..0x021dffb4) */
    uint32_t min_peak = (uint32_t)cfg->min_peak;
    if (min_peak == 0u || peak_bin >= PRO_DETECTFP_HIST_BINS || smooth[peak_bin] < min_peak) {
        return PRO_DETECTFP_ERR_REJECT;
    }

    uint32_t hi = peak_bin + 1u;
    while (hi < PRO_DETECTFP_HIST_BINS && smooth[hi] >= min_peak) {
        ++hi;
    }
    if (hi <= peak_bin) {
        return PRO_DETECTFP_ERR_REJECT;
    }
    uint32_t width = hi - peak_bin;
    if ((width << 4) == 65536u) {
        return PRO_DETECTFP_ERR_REJECT;
    }
    if (cfg->c_div == 0u) {
        return PRO_DETECTFP_ERR_REJECT;
    }

    int32_t scaled_w = (int32_t)((uint32_t)cfg->c_mul * width) / (int32_t)cfg->c_div;
    int32_t off_bins = (int32_t)cfg->c_off / 16; /* C truncation toward zero matches stock */
    int32_t start_i = (int32_t)peak_bin + scaled_w + off_bins;
    if (start_i < 0 || (uint32_t)start_i >= PRO_DETECTFP_HIST_BINS) {
        return PRO_DETECTFP_ERR_REJECT;
    }
    uint32_t start_bin = (uint32_t)start_i;

    uint32_t tail_sum = 0u;
    for (uint32_t b = start_bin; b < PRO_DETECTFP_HIST_BINS; ++b) {
        tail_sum += hist[b];
    }

    uint32_t tail_lim = (uint32_t)cfg->tail_lim;
    if (tail_lim >= tail_sum) {
        desc->out_thresh = (uint16_t)(start_bin << 4);
        return 0;
    }

    if (start_bin == PRO_DETECTFP_HIST_BINS - 1u) {
        return PRO_DETECTFP_ERR_REJECT;
    }

    uint32_t acc = hist[PRO_DETECTFP_HIST_BINS - 1u];
    if (acc > tail_lim) {
        return PRO_DETECTFP_ERR_REJECT;
    }

    uint32_t b = PRO_DETECTFP_HIST_BINS - 2u;
    while (b > start_bin) {
        acc += hist[b];
        if (acc > tail_lim) {
            break;
        }
        --b;
    }
    desc->out_thresh = (uint16_t)((b + 1u) << 4);
    return 0;
}

/* =========================================================================
 * 2. Hoisted recbfCorrectPreDefect (0x022a2e44 [12-bit] & 0x022a4ac8 [10-bit])
 *    Strictly D16-safe integer hoisted pointers + bulk 32-bit fills
 * ========================================================================= */

PRO_P2_NO_NEON static inline void set12_fff(uint8_t *row, uint32_t x) {
    uint32_t b = (x >> 1) * 3u;
    if ((x & 1u) == 0u) {
        row[b] = 0xFFu;
        row[b + 1u] = (uint8_t)(row[b + 1u] | 0x0Fu);
    } else {
        row[b + 1u] = (uint8_t)(row[b + 1u] | 0xF0u);
        row[b + 2u] = 0xFFu;
    }
}

PRO_P2_NO_NEON static inline void set12_000_odd(uint8_t *row, uint32_t x) {
    uint32_t b = (x >> 1) * 3u;
    row[b + 1u] = (uint8_t)(row[b + 1u] & 0x0Fu);
    row[b + 2u] = 0x00u;
}

/* Bulk set all 12-bit pixels [x0, x1) on one row to 0xFFF */
PRO_P2_NO_NEON __attribute__((noinline))
static void fill12_fff_span(uint8_t *row, uint32_t x0, uint32_t x1) {
    if (x0 >= x1) {
        return;
    }
    uint32_t x = x0;
    if ((x & 1u) != 0u) {
        set12_fff(row, x);
        ++x;
    }
    uint32_t pairs = (x1 - x) >> 1;
    if (pairs > 0u) {
        uint8_t *p = row + (x >> 1) * 3u;
        uint32_t bytes = pairs * 3u;
        /* Align p to 4-byte boundary for 32-bit word stores */
        while (bytes > 0u && (((uintptr_t)p) & 3u) != 0u) {
            *p++ = 0xFFu;
            --bytes;
        }
        uint32_t *wp = (uint32_t *)(void *)p;
        while (bytes >= 16u) {
            wp[0] = 0xFFFFFFFFu;
            wp[1] = 0xFFFFFFFFu;
            wp[2] = 0xFFFFFFFFu;
            wp[3] = 0xFFFFFFFFu;
            wp += 4;
            bytes -= 16u;
        }
        while (bytes >= 4u) {
            *wp++ = 0xFFFFFFFFu;
            bytes -= 4u;
        }
        p = (uint8_t *)wp;
        while (bytes > 0u) {
            *p++ = 0xFFu;
            --bytes;
        }
        x += pairs * 2u;
    }
    if (x < x1) {
        set12_fff(row, x);
    }
}

/* Bulk set 12-bit pixels [x0, x1): even=0xFFF, odd=0x000 (pattern 0xFF, 0x0F, 0x00) */
PRO_P2_NO_NEON __attribute__((noinline))
static void fill12_alt_span(uint8_t *row, uint32_t x0, uint32_t x1) {
    if (x0 >= x1) {
        return;
    }
    uint32_t x = x0;
    if ((x & 1u) != 0u) {
        set12_000_odd(row, x);
        ++x;
    }
    uint32_t pairs = (x1 - x) >> 1;
    uint8_t *p = row + (x >> 1) * 3u;
    /* Peel up to 3 pairs (3, 6, or 9 B) to reach 4-byte alignment */
    while (pairs > 0u && (((uintptr_t)p) & 3u) != 0u) {
        p[0] = 0xFFu;
        p[1] = 0x0Fu;
        p[2] = 0x00u;
        p += 3;
        --pairs;
        x += 2u;
    }
    /* 4 pairs = 12 bytes = 3 aligned uint32_t words */
    while (pairs >= 4u) {
        uint32_t *wp = (uint32_t *)(void *)p;
        /* Little-endian bytes: FF 0F 00 FF | 0F 00 FF 0F | 00 FF 0F 00 */
        wp[0] = 0xFF000FFFu;
        wp[1] = 0x0FFF000Fu;
        wp[2] = 0x000FFF00u;
        p += 12;
        pairs -= 4u;
        x += 8u;
    }
    while (pairs > 0u) {
        p[0] = 0xFFu;
        p[1] = 0x0Fu;
        p[2] = 0x00u;
        p += 3;
        --pairs;
        x += 2u;
    }
    if (x < x1) {
        set12_fff(row, x);
    }
}

PRO_P2_NO_NEON void gfx_pro_predefect_12bit_hoisted(uint8_t *base,
                                                    uint32_t stride,
                                                    uint32_t w_field,
                                                    uint32_t buf_h,
                                                    uint32_t act_w,
                                                    uint32_t act_h) {
    if (!base || stride == 0u || buf_h == 0u) {
        return;
    }

    /* Exact stock 0x022a2e78..0x022a2eb0 geometry */
    uint32_t total_w = (uint32_t)(((uint64_t)(w_field << 5) * 0xAAAAAAABULL) >> 37);
    if (act_w < 44u || act_h < 482u || total_w < act_w || buf_h < act_h) {
        return;
    }
    uint32_t x0 = (total_w + 1u - act_w) >> 1;
    uint32_t x1 = x0 + act_w;
    uint32_t y0 = (buf_h + 1u - act_h) >> 1;
    uint32_t y1 = buf_h - y0;
    uint32_t mid_y = buf_h >> 1;
    uint32_t mid_x = x0 + (uint32_t)((int32_t)act_w / 2);

    /* Phase 1: 12 horizontal lines (8 solid 0xFFF, 4 alternating even=0xFFF/odd=0x000) */
    if (x0 < x1) {
        const uint32_t solid_rows[8] = {
            y0, y0 + 1u,
            mid_y - 2u, mid_y - 1u, mid_y, mid_y + 1u,
            buf_h - 2u - y0, buf_h - 1u - y0
        };
        const uint32_t alt_rows[4] = {
            y0 + 22u, y0 + 23u,
            buf_h - y0 - 24u, buf_h - y0 - 23u
        };
        for (uint32_t i = 0u; i < 8u; ++i) {
            fill12_fff_span(base + solid_rows[i] * stride, x0, x1);
        }
        for (uint32_t i = 0u; i < 4u; ++i) {
            fill12_alt_span(base + alt_rows[i] * stride, x0, x1);
        }
    }

    /* Phase 2: 8 vertical columns across [y0, y1) — hoisted offsets & single row step */
    if (y0 < y1) {
        const uint32_t cols[8] = {
            x0, x0 + 21u, x0 + 22u,
            mid_x - 1u, mid_x,
            x1 - 22u, x1 - 21u, x1 - 1u
        };
        uint32_t col_b[8];
        uint32_t col_odd[8];
        for (uint32_t i = 0u; i < 8u; ++i) {
            col_b[i] = (cols[i] >> 1) * 3u;
            col_odd[i] = cols[i] & 1u;
        }
        uint8_t *row = base + y0 * stride;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t i = 0u; i < 8u; ++i) {
                uint32_t b = col_b[i];
                if (col_odd[i] == 0u) {
                    row[b] = 0xFFu;
                    row[b + 1u] = (uint8_t)(row[b + 1u] | 0x0Fu);
                } else {
                    row[b + 1u] = (uint8_t)(row[b + 1u] | 0xF0u);
                    row[b + 2u] = 0xFFu;
                }
            }
            row += stride;
        }
    }

    /* Phase 3: 19 horizontal tick groups (k=1..19, step 24) */
    {
        uint32_t tx0 = mid_x - 10u;
        uint32_t tx1 = mid_x + 10u;
        uint32_t r_top = y0 + 25u;
        uint32_t r_bot1 = buf_h - 25u - y0;
        uint32_t r_bot0 = buf_h - 26u - y0;
        uint32_t r_end = y0 + 481u;
        uint32_t k = 1u;
        while (r_top != r_end) {
            uint8_t *p0 = base + (r_top - 1u) * stride;
            uint8_t *p1 = base + r_top * stride;
            uint8_t *p2 = base + r_bot1 * stride;
            uint8_t *p3 = base + r_bot0 * stride;
            fill12_fff_span(p0, tx0, tx1);
            fill12_fff_span(p1, tx0, tx1);
            fill12_fff_span(p2, tx0, tx1);
            fill12_fff_span(p3, tx0, tx1);
            if ((k % 10u) == 0u) {
                /* Exact stock 0x022a3920..0x022a3bb8: loop-exit x = (tx0 < tx1) ? tx1 : tx0 */
                uint32_t x_after = (tx0 < tx1) ? tx1 : tx0;
                uint32_t xa = x_after - 10u;
                uint32_t xb = x_after + 10u;
                set12_fff(p0, xa); set12_fff(p0, xb);
                set12_fff(p1, xa); set12_fff(p1, xb);
                set12_fff(p2, xa); set12_fff(p2, xb);
                set12_fff(p3, xa); set12_fff(p3, xb);
            }
            ++k;
            r_top += 24u;
            r_bot1 -= 24u;
            r_bot0 -= 24u;
        }
    }

    /* Phase 4: 19 vertical tick groups (k=1..19, step 16) */
    {
        uint32_t ty0 = mid_y - 10u;
        uint32_t ty1 = mid_y + 10u;
        uint32_t xl = x0 + 16u;
        uint32_t xr = x1 - 17u;
        for (uint32_t k = 1u; k < 20u; ++k) {
            if (ty0 < ty1) {
                uint32_t bl = (xl >> 1) * 3u, ol = xl & 1u;
                uint32_t br = (xr >> 1) * 3u, or_ = xr & 1u;
                uint32_t is_k10 = ((k % 10u) == 0u);
                uint8_t *row = base + ty0 * stride;
                for (uint32_t y = ty0; y < ty1; ++y) {
                    if (ol == 0u) {
                        row[bl] = 0xFFu;
                        row[bl + 1u] = (uint8_t)(row[bl + 1u] | 0x0Fu);
                    } else {
                        row[bl + 1u] = (uint8_t)(row[bl + 1u] | 0xF0u);
                        row[bl + 2u] = 0xFFu;
                    }
                    if (or_ == 0u) {
                        row[br] = 0xFFu;
                        row[br + 1u] = (uint8_t)(row[br + 1u] | 0x0Fu);
                    } else {
                        row[br + 1u] = (uint8_t)(row[br + 1u] | 0xF0u);
                        row[br + 2u] = 0xFFu;
                    }
                    if (is_k10) {
                        uint8_t *row_m10 = base + (y - 10u) * stride;
                        uint8_t *row_p10 = base + (y + 10u) * stride;
                        if (ol == 0u) {
                            row_m10[bl] = 0xFFu;
                            row_m10[bl + 1u] = (uint8_t)(row_m10[bl + 1u] | 0x0Fu);
                            row_p10[bl] = 0xFFu;
                            row_p10[bl + 1u] = (uint8_t)(row_p10[bl + 1u] | 0x0Fu);
                        } else {
                            row_m10[bl + 1u] = (uint8_t)(row_m10[bl + 1u] | 0xF0u);
                            row_m10[bl + 2u] = 0xFFu;
                            row_p10[bl + 1u] = (uint8_t)(row_p10[bl + 1u] | 0xF0u);
                            row_p10[bl + 2u] = 0xFFu;
                        }
                        if (or_ == 0u) {
                            row_m10[br] = 0xFFu;
                            row_m10[br + 1u] = (uint8_t)(row_m10[br + 1u] | 0x0Fu);
                            row_p10[br] = 0xFFu;
                            row_p10[br + 1u] = (uint8_t)(row_p10[br + 1u] | 0x0Fu);
                        } else {
                            row_m10[br + 1u] = (uint8_t)(row_m10[br + 1u] | 0xF0u);
                            row_m10[br + 2u] = 0xFFu;
                            row_p10[br + 1u] = (uint8_t)(row_p10[br + 1u] | 0xF0u);
                            row_p10[br + 2u] = 0xFFu;
                        }
                    }
                    row += stride;
                }
            }
            xl += 16u;
            xr -= 16u;
        }
    }

    /* Phase 5: Diagonal grid lines (0..5500 step 500 + lower-left 500..3000) */
    {
        uint32_t m_lim = buf_h;
        uint8_t *row = base;
        for (uint32_t y = 0u; y < buf_h; ++y) {
            uint32_t b = (y >> 1) * 3u;
            if ((y & 1u) == 0u) {
                /* Even y: pair (y+d, y+d+1) fills 3 contiguous bytes (0xFF, 0xFF, 0xFF)! */
                uint8_t *p = row + b;
#if defined(__clang__)
#pragma clang loop unroll(disable)
#endif
                for (uint32_t d = 0u; d < 12u; ++d) {
                    p[0] = 0xFFu;
                    p[1] = 0xFFu;
                    p[2] = 0xFFu;
                    p += 750u;
                }
            } else {
                /* Odd y: y+d is odd (b+1|=0xF0, b+2=0xFF), y+d+1 is even (b+3=0xFF, b+4|=0x0F) */
                uint8_t *p = row + b;
#if defined(__clang__)
#pragma clang loop unroll(disable)
#endif
                for (uint32_t d = 0u; d < 12u; ++d) {
                    p[1] = (uint8_t)(p[1] | 0xF0u);
                    p[2] = 0xFFu;
                    p[3] = 0xFFu;
                    p[4] = (uint8_t)(p[4] | 0x0Fu);
                    p += 750u;
                }
            }
            if (m_lim > 500u) {
                uint32_t m = 500u;
                uint32_t ry = y + 500u;
#if defined(__clang__)
#pragma clang loop unroll(disable)
#endif
                while (m <= 3000u && m < m_lim) {
                    if (ry >= buf_h) {
                        m_lim = m;
                        break;
                    }
                    uint8_t *r1 = base + ry * stride;
                    uint8_t *r0 = r1 - stride;
                    if ((y & 1u) == 0u) {
                        r1[b] = 0xFFu;
                        r1[b + 1u] = (uint8_t)(r1[b + 1u] | 0x0Fu);
                        r0[b] = 0xFFu;
                        r0[b + 1u] = (uint8_t)(r0[b + 1u] | 0x0Fu);
                    } else {
                        r1[b + 1u] = (uint8_t)(r1[b + 1u] | 0xF0u);
                        r1[b + 2u] = 0xFFu;
                        r0[b + 1u] = (uint8_t)(r0[b + 1u] | 0xF0u);
                        r0[b + 2u] = 0xFFu;
                    }
                    m += 500u;
                    ry += 500u;
                }
            }
            row += stride;
        }
    }
}

PRO_P2_NO_NEON void gfx_pro_predefect_12bit_stock_hook(const void *ctx,
                                                       const ProPreDefectBuf *buf) {
    if (!ctx || !buf) {
        return;
    }
    const uint8_t *cb = (const uint8_t *)ctx;
    uint32_t act_w = *(const uint32_t *)(const void *)(cb + 0x860u);
    uint32_t act_h = *(const uint32_t *)(const void *)(cb + 0x864u);
    uint8_t *base = (uint8_t *)(uintptr_t)(buf->va + buf->off - buf->base_off);
    gfx_pro_predefect_12bit_hoisted(base, buf->stride, buf->w_field, buf->buf_h, act_w, act_h);
}

/* ---------- 10-bit packed (3 pixels per uint32_t word, 0x022a4ac8) ---------- */

static const uint32_t k_mask10[3] = { 0x000003FFu, 0x000FFC00u, 0x3FF00000u };

PRO_P2_NO_NEON static inline void set10_fff(uint32_t *row, uint32_t x) {
    uint32_t w = x / 3u;
    uint32_t l = x - w * 3u;
    row[w] |= k_mask10[l];
}

/* Bulk OR 0x3FFFFFFF across 10-bit pixels [x0, x1) */
PRO_P2_NO_NEON __attribute__((noinline))
static void fill10_fff_span(uint32_t *row, uint32_t x0, uint32_t x1) {
    if (x0 >= x1) {
        return;
    }
    uint32_t x = x0;
    uint32_t w = x / 3u;
    uint32_t l = x - w * 3u;
    if (l != 0u) {
        uint32_t m = 0u;
        while (l < 3u && x < x1) {
            m |= k_mask10[l++];
            ++x;
        }
        row[w++] |= m;
    }
    uint32_t full_words = (x1 - x) / 3u;
    uint32_t *wp = row + w;
    while (full_words >= 4u) {
        wp[0] |= 0x3FFFFFFFu;
        wp[1] |= 0x3FFFFFFFu;
        wp[2] |= 0x3FFFFFFFu;
        wp[3] |= 0x3FFFFFFFu;
        wp += 4;
        full_words -= 4u;
        x += 12u;
    }
    while (full_words > 0u) {
        *wp++ |= 0x3FFFFFFFu;
        --full_words;
        x += 3u;
    }
    if (x < x1) {
        uint32_t m = 0u;
        uint32_t tl = 0u;
        while (x < x1) {
            m |= k_mask10[tl++];
            ++x;
        }
        *wp |= m;
    }
}

/* Bulk alternating 10-bit pixels [x0, x1): even=OR mask, odd=AND ~mask */
PRO_P2_NO_NEON __attribute__((noinline))
static void fill10_alt_span(uint32_t *row, uint32_t x0, uint32_t x1) {
    if (x0 >= x1) {
        return;
    }
    uint32_t x = x0;
    uint32_t w = x / 3u;
    uint32_t l = x - w * 3u;

    /* Align to a 6-pixel (2-word) boundary where x % 6 == 0 (l == 0 and x even) */
    while (x < x1 && (l != 0u || (x & 1u) != 0u)) {
        uint32_t m = k_mask10[l];
        if ((x & 1u) == 0u) {
            row[w] |= m;
        } else {
            row[w] &= ~m;
        }
        ++x;
        if (++l == 3u) {
            l = 0u;
            ++w;
        }
    }

    /*
     * 6-pixel repeating period across 2 words (x % 6 == 0):
     *   word 0: lane0(even)=1, lane1(odd)=0,  lane2(even)=1 -> (v & ~0x000FFC00) | 0x3FF003FF
     *   word 1: lane0(odd)=0,  lane1(even)=1, lane2(odd)=0  -> (v & ~0x3FF003FF) | 0x000FFC00
     */
    uint32_t *wp = row + w;
    while (x + 6u <= x1) {
        wp[0] = (wp[0] & 0xFFF003FFu) | 0x3FF003FFu;
        wp[1] = (wp[1] & 0xC00FFC00u) | 0x000FFC00u;
        wp += 2;
        x += 6u;
    }
    w = (uint32_t)(wp - row);
    l = 0u;
    while (x < x1) {
        uint32_t m = k_mask10[l];
        if ((x & 1u) == 0u) {
            row[w] |= m;
        } else {
            row[w] &= ~m;
        }
        ++x;
        if (++l == 3u) {
            l = 0u;
            ++w;
        }
    }
}

PRO_P2_NO_NEON void gfx_pro_predefect_10bit_hoisted(uint8_t *base,
                                                    uint32_t stride,
                                                    uint32_t w_field,
                                                    uint32_t buf_h,
                                                    uint32_t act_w,
                                                    uint32_t act_h) {
    uint32_t stride_w = stride >> 2; /* stock: bic stride, #3 -> words per row */
    if (!base || (((uintptr_t)base & 3u) != 0u) || stride_w == 0u || buf_h == 0u) {
        return;
    }

    uint32_t *wbase = (uint32_t *)(void *)base;
    /* Exact stock 0x022a4af8..0x022a4b28 geometry */
    uint32_t total_w = 3u * (w_field >> 2);
    if (act_w < 44u || act_h < 482u || total_w < act_w || buf_h < act_h) {
        return;
    }
    uint32_t x0 = (total_w + 1u - act_w) >> 1;
    uint32_t x1 = x0 + act_w;
    uint32_t y0 = (buf_h + 1u - act_h) >> 1;
    uint32_t y1 = buf_h - y0;
    uint32_t mid_y = buf_h >> 1;
    uint32_t mid_x = x0 + (uint32_t)((int32_t)act_w / 2);

    /* Phase 1: 12 horizontal lines */
    if (x0 < x1) {
        const uint32_t solid_rows[8] = {
            y0, y0 + 1u,
            mid_y - 2u, mid_y - 1u, mid_y, mid_y + 1u,
            buf_h - 2u - y0, buf_h - 1u - y0
        };
        const uint32_t alt_rows[4] = {
            y0 + 22u, y0 + 23u,
            buf_h - y0 - 24u, buf_h - y0 - 23u
        };
        for (uint32_t i = 0u; i < 8u; ++i) {
            fill10_fff_span(wbase + solid_rows[i] * stride_w, x0, x1);
        }
        for (uint32_t i = 0u; i < 4u; ++i) {
            fill10_alt_span(wbase + alt_rows[i] * stride_w, x0, x1);
        }
    }

    /* Phase 2: 8 vertical columns across [y0, y1) — zero div3/mla in loop */
    if (y0 < y1) {
        const uint32_t cols[8] = {
            x0, x0 + 21u, x0 + 22u,
            mid_x - 1u, mid_x,
            x1 - 22u, x1 - 21u, x1 - 1u
        };
        uint32_t cw[8], cm[8];
        for (uint32_t i = 0u; i < 8u; ++i) {
            uint32_t w = cols[i] / 3u;
            cw[i] = w;
            cm[i] = k_mask10[cols[i] - w * 3u];
        }
        uint32_t *row = wbase + y0 * stride_w;
        for (uint32_t y = y0; y < y1; ++y) {
            row[cw[0]] |= cm[0];
            row[cw[1]] |= cm[1];
            row[cw[2]] |= cm[2];
            row[cw[3]] |= cm[3];
            row[cw[4]] |= cm[4];
            row[cw[5]] |= cm[5];
            row[cw[6]] |= cm[6];
            row[cw[7]] |= cm[7];
            row += stride_w;
        }
    }

    /* Phase 3: 19 horizontal tick groups (k=1..19, step 24) */
    {
        uint32_t tx0 = mid_x - 10u;
        uint32_t tx1 = mid_x + 10u;
        uint32_t r_top = y0 + 25u;
        uint32_t r_bot1 = buf_h - 25u - y0;
        uint32_t r_bot0 = buf_h - 26u - y0;
        uint32_t r_end = y0 + 481u;
        uint32_t k = 1u;
        while (r_top != r_end) {
            uint32_t *p0 = wbase + (r_top - 1u) * stride_w;
            uint32_t *p1 = wbase + r_top * stride_w;
            uint32_t *p2 = wbase + r_bot1 * stride_w;
            uint32_t *p3 = wbase + r_bot0 * stride_w;
            fill10_fff_span(p0, tx0, tx1);
            fill10_fff_span(p1, tx0, tx1);
            fill10_fff_span(p2, tx0, tx1);
            fill10_fff_span(p3, tx0, tx1);
            if ((k % 10u) == 0u) {
                uint32_t x_after = (tx0 < tx1) ? tx1 : tx0;
                uint32_t xa = x_after - 10u;
                uint32_t xb = x_after + 10u;
                set10_fff(p0, xa); set10_fff(p0, xb);
                set10_fff(p1, xa); set10_fff(p1, xb);
                set10_fff(p2, xa); set10_fff(p2, xb);
                set10_fff(p3, xa); set10_fff(p3, xb);
            }
            ++k;
            r_top += 24u;
            r_bot1 -= 24u;
            r_bot0 -= 24u;
        }
    }

    /* Phase 4: 19 vertical tick groups (k=1..19, step 16) */
    {
        uint32_t ty0 = mid_y - 10u;
        uint32_t ty1 = mid_y + 10u;
        uint32_t xl = x0 + 16u;
        uint32_t xr = x1 - 17u;
        for (uint32_t k = 1u; k < 20u; ++k) {
            if (ty0 < ty1) {
                uint32_t wl = xl / 3u, ml = k_mask10[xl - wl * 3u];
                uint32_t wr = xr / 3u, mr = k_mask10[xr - wr * 3u];
                uint32_t is_k10 = ((k % 10u) == 0u);
                uint32_t *row = wbase + ty0 * stride_w;
                for (uint32_t y = ty0; y < ty1; ++y) {
                    row[wl] |= ml;
                    row[wr] |= mr;
                    if (is_k10) {
                        uint32_t *row_m10 = wbase + (y - 10u) * stride_w;
                        uint32_t *row_p10 = wbase + (y + 10u) * stride_w;
                        row_m10[wl] |= ml;
                        row_p10[wl] |= ml;
                        row_m10[wr] |= mr;
                        row_p10[wr] |= mr;
                    }
                    row += stride_w;
                }
            }
            xl += 16u;
            xr -= 16u;
        }
    }

    /* Phase 5: Diagonal grid lines — incremental mod-3 stepping (ZERO div3!) */
    {
        /* Precompute (word_off, lane_off) for d = 0, 500, 1000, ..., 5500 */
        static const uint16_t k_diag_w[12] = {
            0u, 166u, 333u, 500u, 666u, 833u, 1000u, 1166u, 1333u, 1500u, 1666u, 1833u
        };
        static const uint8_t k_diag_l[12] = {
            0u, 2u, 1u, 0u, 2u, 1u, 0u, 2u, 1u, 0u, 2u, 1u
        };
        /* Combined 2-pixel (x, x+1) masks by starting lane (0, 1, 2):
         *   lane 0 -> word[w] |= 0x000FFFFF
         *   lane 1 -> word[w] |= 0x3FFFFC00
         *   lane 2 -> word[w] |= 0x3FF00000; word[w+1] |= 0x000003FF
         */
        uint32_t m_lim = buf_h;
        uint32_t *row = wbase;
        uint32_t wy = 0u;
        uint32_t ly = 0u;

        for (uint32_t y = 0u; y < buf_h; ++y) {
#if defined(__clang__)
#pragma clang loop unroll(disable)
#endif
            for (uint32_t d = 0u; d < 12u; ++d) {
                uint32_t w = wy + k_diag_w[d];
                uint32_t l = ly + k_diag_l[d];
                if (l >= 3u) {
                    l -= 3u;
                    ++w;
                }
                if (l == 0u) {
                    row[w] |= 0x000FFFFFu;
                } else if (l == 1u) {
                    row[w] |= 0x3FFFFC00u;
                } else {
                    row[w] |= 0x3FF00000u;
                    row[w + 1u] |= 0x000003FFu;
                }
            }
            if (m_lim > 500u) {
                uint32_t mask_y = k_mask10[ly];
                uint32_t m = 500u;
                uint32_t ry = y + 500u;
                while (m <= 3000u && m < m_lim) {
                    if (ry >= buf_h) {
                        m_lim = m;
                        break;
                    }
                    uint32_t *r1 = wbase + ry * stride_w;
                    r1[wy] |= mask_y;
                    (r1 - stride_w)[wy] |= mask_y;
                    m += 500u;
                    ry += 500u;
                }
            }
            row += stride_w;
            if (++ly == 3u) {
                ly = 0u;
                ++wy;
            }
        }
    }
}

PRO_P2_NO_NEON void gfx_pro_predefect_10bit_stock_hook(const void *ctx,
                                                       const ProPreDefectBuf *buf) {
    if (!ctx || !buf) {
        return;
    }
    const uint8_t *cb = (const uint8_t *)ctx;
    uint32_t act_w = *(const uint32_t *)(const void *)(cb + 0x860u);
    uint32_t act_h = *(const uint32_t *)(const void *)(cb + 0x864u);
    uint8_t *base = (uint8_t *)(uintptr_t)(buf->va + buf->off - buf->base_off);
    gfx_pro_predefect_10bit_hoisted(base, buf->stride, buf->w_field, buf->buf_h, act_w, act_h);
}

/* =========================================================================
 * 3. Adaptive Single-Pass HW JPEG Rate-Control (STRICTLY D16-SAFE)
 * ========================================================================= */

/*
 * Exact signed 64-bit division by small compile-time constants (3, 5, 6)
 * with ZERO __aeabi_ldivmod calls!
 * Exact for |v| < 2^46 (binomial intermediates are well within +-2^40).
 */
PRO_P2_NO_NEON static inline int64_t div_s64_by_3_exact(int64_t v) {
    int32_t neg = (v < 0);
    uint64_t a = neg ? (uint64_t)(-v) : (uint64_t)v;
    /* Split into 32-bit limbs: a = hi * 2^32 + lo */
    uint32_t hi = (uint32_t)(a >> 32);
    uint32_t lo = (uint32_t)a;
    uint32_t qh = hi / 3u;
    uint32_t rh = hi - qh * 3u;
    /* Remainder rh in {0,1,2}; combine with lo:
     * 2^32 = 3 * 0x55555555 + 1 -> rh * 2^32 + lo = 3*(rh*0x55555555) + (lo + rh) */
    uint32_t ql = lo / 3u;
    uint32_t rl = lo - ql * 3u;
    uint32_t carry = (rl + rh >= 3u) ? 1u : 0u;
    uint64_t q = ((uint64_t)qh << 32) + (uint64_t)ql + (uint64_t)rh * 0x55555555ULL + carry;
    return neg ? -(int64_t)q : (int64_t)q;
}

PRO_P2_NO_NEON static inline int64_t div_s64_by_5_exact(int64_t v) {
    int32_t neg = (v < 0);
    uint64_t a = neg ? (uint64_t)(-v) : (uint64_t)v;
    uint32_t hi = (uint32_t)(a >> 32);
    uint32_t lo = (uint32_t)a;
    uint32_t qh = hi / 5u;
    uint32_t rh = hi - qh * 5u;
    /* 2^32 = 5 * 0x33333333 + 1 */
    uint32_t ql = lo / 5u;
    uint32_t rl = lo - ql * 5u;
    uint32_t carry = (rl + rh >= 5u) ? 1u : 0u;
    uint64_t q = ((uint64_t)qh << 32) + (uint64_t)ql + (uint64_t)rh * 0x33333333ULL + carry;
    return neg ? -(int64_t)q : (int64_t)q;
}

PRO_P2_NO_NEON static inline int64_t div_s64_by_6_exact(int64_t v) {
    int32_t neg = (v < 0);
    uint64_t a = neg ? (uint64_t)(-v) : (uint64_t)v;
    a >>= 1; /* floor(|v|/2) */
    uint32_t hi = (uint32_t)(a >> 32);
    uint32_t lo = (uint32_t)a;
    uint32_t qh = hi / 3u;
    uint32_t rh = hi - qh * 3u;
    uint32_t ql = lo / 3u;
    uint32_t rl = lo - ql * 3u;
    uint32_t carry = (rl + rh >= 3u) ? 1u : 0u;
    uint64_t q = ((uint64_t)qh << 32) + (uint64_t)ql + (uint64_t)rh * 0x55555555ULL + carry;
    return neg ? -(int64_t)q : (int64_t)q;
}

/*
 * Exact unsigned 42-bit / 32-bit quotient for (target_bytes << 10) / actual_bytes
 * with ZERO __aeabi_ldivmod (uses only 32-bit hardware UDIV!).
 */
PRO_P2_NO_NEON static inline uint32_t udiv_shl10_by_u32(uint32_t num, uint32_t den) {
    if (den == 0u) {
        return 0xFFFFFFFFu;
    }
    /* Fast path when num << 10 fits in 32 bits (< 4 MiB) */
    if (num < (1u << 22)) {
        return (num << 10) / den;
    }
    /*
     * Exact split: num = q0 * den + r0, where r0 < den.
     * Then (num << 10) / den = (q0 << 10) + ((r0 << 10) / den).
     * If r0 < 2^22, (r0 << 10) fits in u32! Otherwise split 5 + 5 bits.
     */
    uint32_t q0 = num / den;
    uint32_t r0 = num - q0 * den;
    if (r0 < (1u << 22)) {
        return (q0 << 10) + ((r0 << 10) / den);
    }
    /* Split into two 5-bit shifts (safe for all num, den < 2^27 = 134 MiB!) */
    uint32_t hi5 = r0 << 5;
    uint32_t q1 = hi5 / den;
    uint32_t r1 = hi5 - q1 * den;
    uint32_t q2 = (r1 << 5) / den;
    return (q0 << 10) + (q1 << 5) + q2;
}

/*
 * 100% bit-exact D16-safe replacement for stock 0x021cd898(ratio_q10, alpha_q10).
 * Computes 6-term Q13 binomial series: 1 + sum_{k=1..6} C(a,k) * (r-1)^k,
 * returns result in Q10 clamped >= 3.
 */
PRO_P2_NO_NEON __attribute__((noinline))
int32_t gfx_pro_jpeg_rc_pow_q10(int32_t ratio_q10, int32_t alpha_q10) {
    /* Stock 0x021cd8a4..0x021cd8bc: x = (ratio_q10 << 3) - 8192 in Q13 */
    int64_t x1 = ((int64_t)ratio_q10 << 3) - 8192LL;
    int64_t x2 = (x1 * x1) >> 13;
    int64_t x3 = (x1 * x2) >> 13;
    int64_t x4 = (x1 * x3) >> 13;
    int64_t x5 = (x1 * x4) >> 13;
    int64_t x6 = (x1 * x5) >> 13;

    /* Stock 0x021cd948..0x021cdb38: C(a, k) in Q13 */
    int64_t a = (int64_t)alpha_q10 << 3;
    int64_t c1 = a;
    int64_t t2 = (a - 8192LL) * a;
    /* Stock 0x021cd980..0x021cd99c: signed / 2 (trunc toward 0) then >> 13 */
    int64_t c2 = ((t2 + ((t2 < 0) ? 1LL : 0LL)) >> 1) >> 13;
    int64_t c3 = div_s64_by_3_exact((a - 16384LL) * c2) >> 13;
    int64_t t4 = (a - 24576LL) * c3;
    int64_t c4 = ((t4 + ((t4 < 0) ? 3LL : 0LL)) >> 2) >> 13;
    int64_t c5 = div_s64_by_5_exact((a - 32768LL) * c4) >> 13;
    int64_t c6 = div_s64_by_6_exact((a - 40960LL) * c5) >> 13;

    /* Accumulate Q26 sum (stock 0x021cda5c..0x021cdb9c) */
    int64_t acc = x1 * c1 + x2 * c2 + x3 * c3 + x4 * c4 + x5 * c5 + x6 * c6;
    int64_t res_q13 = (acc >> 13) + 8192LL;
    int64_t res_q10 = res_q13 >> 3;
    if (res_q10 < 3LL) {
        return 3;
    }
    return (int32_t)res_q10;
}

/*
 * 100% bit-exact D16-safe replacement for stock 0x021cdba8 / 0x021cdc34.
 * ZERO __aeabi_ldivmod!
 */
PRO_P2_NO_NEON int32_t gfx_pro_jpeg_rc_next_q_stock(int32_t target_bytes,
                                                    int32_t actual_bytes,
                                                    int32_t prev_q,
                                                    int32_t alpha_q10,
                                                    int32_t bias,
                                                    int32_t min_q) {
    if (actual_bytes <= 0 || target_bytes <= 0) {
        return (min_q > 1) ? min_q : 1;
    }
    uint32_t ratio_u = udiv_shl10_by_u32((uint32_t)target_bytes, (uint32_t)actual_bytes);
    int32_t ratio_q10 = (ratio_u >= 2848u) ? 2848 : (int32_t)ratio_u;
    int32_t pow_q10 = gfx_pro_jpeg_rc_pow_q10(ratio_q10, alpha_q10);
    int32_t floor_q = (min_q > 1) ? min_q : 1;
    if (prev_q <= 0) {
        return floor_q;
    }
    uint32_t q_div = udiv_shl10_by_u32((uint32_t)prev_q, (uint32_t)pow_q10);
    int32_t next_q = ((q_div > 0x7FFFFFFFu) ? 0x7FFFFFFF : (int32_t)q_div);
    if (bias > 0 && next_q > 0x7FFFFFFF - bias) {
        next_q = 0x7FFFFFFF;
    } else if (bias < 0 && next_q < (-0x7FFFFFFF - 1) - bias) {
        next_q = -0x7FFFFFFF - 1;
    } else {
        next_q += bias;
    }
    if (next_q < floor_q) {
        next_q = floor_q;
    }
    return next_q;
}

PRO_P2_NO_NEON int32_t gfx_pro_jpeg_rc_next_q_stock_hook(uint32_t iter,
                                                         int32_t actual_bytes,
                                                         int32_t prev_q,
                                                         const int32_t *param3) {
    (void)iter;
    if (!param3) {
        return 1;
    }
    return gfx_pro_jpeg_rc_next_q_stock(param3[0], actual_bytes, prev_q,
                                        param3[1], param3[2], 1);
}

/* Exact stock Stock zigzag table from 0x02706168 */
static const uint8_t k_fuji_zigzag_64[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

PRO_P2_NO_NEON static inline uint8_t clamp_qt_u8(uint32_t v) {
    if (v > 255u) {
        return 255u;
    }
    if (v == 0u) {
        return 1u;
    }
    return (uint8_t)v;
}

/*
 * 100% bit-exact D16-safe replacement for stock 0x021cd834.
 * Note stock sets dst[0] = 1 and scales zigzag entries 1..63 (writing shadow[1..63]).
 */
PRO_P2_NO_NEON void gfx_pro_jpeg_scale_qtable_fast(const uint8_t *base_qt_64,
                                                   uint8_t *out_qt_64,
                                                   uint8_t *shadow_qt_64,
                                                   uint32_t q_scale,
                                                   uint32_t factor) {
    if (!base_qt_64 || !out_qt_64) {
        return;
    }
    uint32_t mul = q_scale * factor;
    out_qt_64[0] = 1u;

    if (!shadow_qt_64) {
        for (uint32_t i = 1u; i < 4u; ++i) {
            uint32_t v = (mul * (uint32_t)base_qt_64[k_fuji_zigzag_64[i]]) >> 10;
            out_qt_64[i] = clamp_qt_u8(v);
        }
        for (uint32_t i = 4u; i < 64u; i += 4u) {
            uint32_t v0 = (mul * (uint32_t)base_qt_64[k_fuji_zigzag_64[i]]) >> 10;
            uint32_t v1 = (mul * (uint32_t)base_qt_64[k_fuji_zigzag_64[i + 1u]]) >> 10;
            uint32_t v2 = (mul * (uint32_t)base_qt_64[k_fuji_zigzag_64[i + 2u]]) >> 10;
            uint32_t v3 = (mul * (uint32_t)base_qt_64[k_fuji_zigzag_64[i + 3u]]) >> 10;
            uint32_t packed = (uint32_t)clamp_qt_u8(v0) |
                              ((uint32_t)clamp_qt_u8(v1) << 8) |
                              ((uint32_t)clamp_qt_u8(v2) << 16) |
                              ((uint32_t)clamp_qt_u8(v3) << 24);
            out_qt_64[i]      = (uint8_t)packed;
            out_qt_64[i + 1u] = (uint8_t)(packed >> 8);
            out_qt_64[i + 2u] = (uint8_t)(packed >> 16);
            out_qt_64[i + 3u] = (uint8_t)(packed >> 24);
        }
        return;
    }

    for (uint32_t i = 1u; i < 64u; ++i) {
        uint8_t raw = base_qt_64[k_fuji_zigzag_64[i]];
        shadow_qt_64[i] = raw;
        out_qt_64[i] = clamp_qt_u8((mul * (uint32_t)raw) >> 10);
    }
}

PRO_P2_NO_NEON uint32_t gfx_pro_jpeg_rc_make_key(uint16_t width,
                                                 uint16_t height,
                                                 uint8_t quality_mode,
                                                 uint8_t iso_bucket) {
    uint32_t k = ((uint32_t)width << 16) ^ ((uint32_t)height << 3) ^
                 ((uint32_t)quality_mode << 8) ^ (uint32_t)iso_bucket;
    /* Mix bits cleanly */
    k ^= k >> 16;
    k *= 0x7FEB352Du;
    k ^= k >> 15;
    return (k == 0u) ? 1u : k;
}

PRO_P2_NO_NEON void gfx_pro_jpeg_rc_hist_init(ProJpegRcHistory *hist) {
    if (!hist) {
        return;
    }
    for (uint32_t i = 0u; i < PRO_JPEG_RC_HIST_SLOTS; ++i) {
        hist->slots[i].key = 0u;
        hist->slots[i].last_ms = 0u;
        hist->slots[i].last_q = 0;
        hist->slots[i].last_target = 0;
        hist->slots[i].alpha_q10 = 1024;
        hist->slots[i].valid = 0u;
        hist->slots[i].consecutive_hits = 0u;
        hist->slots[i].pad = 0u;
    }
    hist->lru_clock = 0u;
    hist->total_frames = 0u;
    hist->single_pass_hits = 0u;
    hist->saved_hw_passes = 0u;
}

PRO_P2_NO_NEON static ProJpegRcHistEntry *rc_find_slot(ProJpegRcHistory *hist, uint32_t key) {
    for (uint32_t i = 0u; i < PRO_JPEG_RC_HIST_SLOTS; ++i) {
        if (hist->slots[i].valid && hist->slots[i].key == key) {
            return &hist->slots[i];
        }
    }
    return (ProJpegRcHistEntry *)0;
}

PRO_P2_NO_NEON static ProJpegRcHistEntry *rc_alloc_slot(ProJpegRcHistory *hist, uint32_t key) {
    ProJpegRcHistEntry *found = rc_find_slot(hist, key);
    if (found) {
        return found;
    }
    uint32_t victim = 0u;
    uint32_t oldest_ms = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < PRO_JPEG_RC_HIST_SLOTS; ++i) {
        if (!hist->slots[i].valid) {
            return &hist->slots[i];
        }
        if (hist->slots[i].last_ms < oldest_ms) {
            oldest_ms = hist->slots[i].last_ms;
            victim = i;
        }
    }
    return &hist->slots[victim];
}

PRO_P2_NO_NEON static inline int32_t clamp_q(int32_t q, int32_t lo, int32_t hi) {
    int32_t floor_q = (lo > 1) ? lo : 1;
    if (q < floor_q) {
        return floor_q;
    }
    if (hi > floor_q && q > hi) {
        return hi;
    }
    return q;
}

PRO_P2_NO_NEON int32_t gfx_pro_jpeg_rc_begin(ProJpegRcHistory *hist,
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
                                             uint32_t now_ms) {
    if (!sess) {
        return clamp_q(stock_q_init, min_q, max_q);
    }

    sess->key = key;
    sess->target_bytes = target_bytes;
    sess->limit_bytes = limit_bytes;
    sess->max_retries = max_retries;
    sess->alpha_q10 = (alpha_q10 > 0) ? alpha_q10 : 1024;
    sess->bias = bias;
    sess->min_q = (min_q > 1) ? min_q : 1;
    sess->max_q = (max_q > sess->min_q) ? max_q : 65535;
    sess->iter = 0;
    sess->prev_q = 0;
    sess->prev_bytes = 0;
    sess->has_prev = 0u;
    sess->warm_started = 0u;
    sess->pad = 0u;

    int32_t init_q = clamp_q(stock_q_init, sess->min_q, sess->max_q);

    if (hist) {
        ProJpegRcHistEntry *e = rc_find_slot(hist, key);
        if (e && e->last_q > 0 && (now_ms - e->last_ms) <= PRO_JPEG_RC_BURST_WIN_MS) {
            int32_t pred_q = e->last_q;
            /* Adjust if target_bytes changed slightly between shots */
            if (e->last_target > 0 && target_bytes > 0 && e->last_target != target_bytes) {
                pred_q = gfx_pro_jpeg_rc_next_q_stock(target_bytes, e->last_target,
                                                      pred_q, e->alpha_q10, 0, sess->min_q);
            }
            /*
             * In overflow-only mode (max_retries > 0), add a tiny +3% Q safety
             * margin (higher Q = smaller file) if pred_q > stock_q_init so bursts
             * don't oscillate across the hard buffer cap; never increase Q above
             * stock_q_init needlessly when stock_q_init already fits!
             */
            if (max_retries > 0) {
                if (pred_q > init_q) {
                    int32_t margin = (pred_q * 3) / 100;
                    if (margin < 1) {
                        margin = 1;
                    }
                    init_q = clamp_q(pred_q + margin, sess->min_q, sess->max_q);
                    sess->warm_started = 1u;
                }
            } else {
                /* Exact +-5% convergence mode: start right at learned scene Q! */
                init_q = clamp_q(pred_q, sess->min_q, sess->max_q);
                sess->warm_started = 1u;
            }
            sess->alpha_q10 = e->alpha_q10;
        }
    }

    sess->cur_q = init_q;
    sess->next_q = init_q;
    return init_q;
}

/*
 * Fast integer log2 approximation in Q10 (pure D16-safe, uses CLZ).
 * Accuracy ~0.5% — ideal for 2-point secant slope estimation in Q vs bytes.
 */
PRO_P2_NO_NEON static int32_t fast_log2_q10(uint32_t v) {
    if (v <= 1u) {
        return 0;
    }
    uint32_t lz = (uint32_t)__builtin_clz(v);
    uint32_t msb = 31u - lz;
    /* Normalize mantissa into [1024, 2047] (Q10) */
    uint32_t norm = (msb >= 10u) ? (v >> (msb - 10u)) : (v << (10u - msb));
    uint32_t frac = norm - 1024u; /* [0..1023] */
    /* Quadratic refinement: log2(1+f) ~= f + f*(1-f)/3 in Q10 */
    uint32_t corr = (frac * (1024u - frac)) / 3072u;
    return (int32_t)((msb << 10) + frac + corr);
}

PRO_P2_NO_NEON ProJpegRcDecision gfx_pro_jpeg_rc_step(ProJpegRcHistory *hist,
                                                      ProJpegRcSession *sess,
                                                      int32_t actual_bytes,
                                                      uint8_t hw_overflow,
                                                      uint32_t now_ms) {
    if (!sess) {
        return PRO_JPEG_RC_FAIL_MAX;
    }

    sess->iter++;

    /* Stock 0x0233c790: when actual_bytes == 0 (HW overflow), substitute limit_bytes */
    int32_t eff_bytes = actual_bytes;
    if (hw_overflow || eff_bytes <= 0) {
        eff_bytes = (sess->limit_bytes > 0) ? sess->limit_bytes : (sess->target_bytes * 2);
        hw_overflow = 1u;
    }

    int32_t abs_max = (sess->max_retries < 0) ? -sess->max_retries : sess->max_retries;
    if (abs_max < 1) {
        abs_max = 1;
    }

    /* Check acceptance exactly like stock 0x0233c8a8..0x0233c8cc */
    uint8_t accepted = 0u;
    if (!hw_overflow) {
        if (sess->max_retries >= 0) {
            /* Overflow-only mode: accept as soon as frame fits in buffer! */
            accepted = 1u;
        } else {
            /* Convergence mode: stock 0x0233c720..0x0233c754 -> |target - actual| <= 5% * target */
            int32_t diff = sess->target_bytes - eff_bytes;
            if (diff < 0) {
                diff = -diff;
            }
            int32_t tol = (sess->target_bytes * 5) / 100;
            if (diff <= tol || sess->iter >= abs_max) {
                accepted = 1u;
            }
        }
    } else if (sess->iter >= abs_max) {
        return PRO_JPEG_RC_FAIL_MAX;
    }

    /* Update empirical elasticity alpha_q10 if we have 2 distinct observations */
    int32_t use_alpha = sess->alpha_q10;
    if (sess->has_prev && sess->prev_q > 0 && sess->cur_q > 0 &&
        sess->prev_q != sess->cur_q && sess->prev_bytes > 0 && eff_bytes > 0 &&
        sess->prev_bytes != eff_bytes) {
        int32_t dlog_q = fast_log2_q10((uint32_t)sess->cur_q) -
                         fast_log2_q10((uint32_t)sess->prev_q);
        int32_t dlog_b = fast_log2_q10((uint32_t)sess->prev_bytes) -
                         fast_log2_q10((uint32_t)eff_bytes);
        /*
         * Since bytes ~= C * Q^(-1/alpha), Q_new/Q_old = (target/actual)^(-alpha)
         * => alpha = -dlog_q / (-dlog_b) = dlog_q / dlog_b (both positive when Q up -> bytes down).
         */
        if ((dlog_q > 16 && dlog_b > 16) || (dlog_q < -16 && dlog_b < -16)) {
            int32_t est_alpha = (dlog_q * 1024) / dlog_b;
            if (est_alpha < PRO_JPEG_RC_ALPHA_MIN_Q10) {
                est_alpha = PRO_JPEG_RC_ALPHA_MIN_Q10;
            } else if (est_alpha > PRO_JPEG_RC_ALPHA_MAX_Q10) {
                est_alpha = PRO_JPEG_RC_ALPHA_MAX_Q10;
            }
            use_alpha = est_alpha;
            sess->alpha_q10 = est_alpha;
        }
    }

    if (accepted) {
        if (hist) {
            hist->total_frames++;
            if (sess->iter == 1) {
                hist->single_pass_hits++;
                if (sess->warm_started) {
                    hist->saved_hw_passes++;
                }
            }
            ProJpegRcHistEntry *e = rc_alloc_slot(hist, sess->key);
            if (e) {
                if (e->valid && e->key == sess->key) {
                    /* Smooth EMA (3/4 new, 1/4 old) on alpha; exact latest Q */
                    e->alpha_q10 = (use_alpha * 3 + e->alpha_q10) >> 2;
                    if (e->consecutive_hits < 255u) {
                        e->consecutive_hits++;
                    }
                } else {
                    e->alpha_q10 = use_alpha;
                    e->consecutive_hits = 1u;
                }
                e->key = sess->key;
                e->last_ms = now_ms;
                e->last_q = sess->cur_q;
                e->last_target = sess->target_bytes;
                e->valid = 1u;
            }
        }
        return PRO_JPEG_RC_ACCEPT;
    }

    /* Compute next Q: use zero-ldivmod power update with learned elasticity */
    int32_t next_q = gfx_pro_jpeg_rc_next_q_stock(sess->target_bytes, eff_bytes,
                                                  sess->cur_q, use_alpha,
                                                  sess->bias, sess->min_q);

    /*
     * On HW overflow (actual_bytes == 0), stock only knows bytes > limit_bytes,
     * so target/limit = 0.95 inches Q up by only ~5.3%/pass (often needing 6-10
     * retries or failing with error 512!). Enforce an adaptive +37.5% Q backoff
     * on overflow so even a 2x-over-budget frame converges in 2-3 passes, and
     * subsequent burst frames warm-start in 1 single pass!
     */
    if (hw_overflow) {
        int32_t min_ovf_q = sess->cur_q + (sess->cur_q >> 2) + (sess->cur_q >> 3) + 4;
        if (next_q < min_ovf_q) {
            next_q = min_ovf_q;
        }
    }
    next_q = clamp_q(next_q, sess->min_q, sess->max_q);

    sess->prev_q = sess->cur_q;
    sess->prev_bytes = eff_bytes;
    sess->has_prev = 1u;
    sess->cur_q = next_q;
    sess->next_q = next_q;
    return PRO_JPEG_RC_RETRY;
}

PRO_P2_NO_NEON uint8_t gfx_pro_jpeg_ultra_apply_params(ProJpegRcStockParam20 *param,
                                                       uint16_t width,
                                                       uint16_t height,
                                                       uint32_t sdram_buf_bytes,
                                                       uint8_t ultra_enabled) {
    if (!param || !ultra_enabled ||
        width < PRO_JPEG_ULTRA_MIN_STILL_W || height < PRO_JPEG_ULTRA_MIN_STILL_H) {
        return 0u;
    }

    uint32_t target_limit = PRO_JPEG_ULTRA_LIMIT_BYTES;
    if (sdram_buf_bytes != 0u) {
        /* Stay strictly within stock 0x042f3908 90% HW buffer ceiling (0.9 * 40 MiB = 36 MiB) */
        uint32_t hw_cap = (sdram_buf_bytes / 10u) * 9u;
        if (hw_cap < target_limit) {
            target_limit = hw_cap;
        }
    }

    param->q_init = PRO_JPEG_ULTRA_Q_INIT;
    param->limit_bytes = target_limit;
    if (param->cur_limit > 0u && param->cur_limit < target_limit) {
        param->cur_limit = target_limit;
    }
    return 1u;
}

PRO_P2_NO_NEON uint8_t gfx_pro_jpeg_ultra_apply_mode_cow(
    const ProJpegRcStockParam20 *src_param,
    ProJpegRcStockParam20 *out_cow_param,
    uint16_t width,
    uint16_t height,
    uint32_t sdram_buf_bytes,
    uint8_t jpeg_hdr_mode,
    uint32_t *out_safe_hard_cap
) {
    if (!src_param || !out_cow_param) {
        if (out_safe_hard_cap) {
            *out_safe_hard_cap = 0u;
        }
        return 0u;
    }

    /* Copy global 0x03ADFD7C entry into caller-owned RAM so STOCK mode is never clobbered */
    *out_cow_param = *src_param;

    /* Strict 0.9 * sdram_buf_bytes hardware ceiling (matches 0x042F3908 & 0x0233C64C) */
    uint32_t hw_cap = (sdram_buf_bytes != 0u) ? ((sdram_buf_bytes / 10u) * 9u) : 0u;
    uint8_t applied = 0u;

    if (width >= PRO_JPEG_ULTRA_MIN_STILL_W && height >= PRO_JPEG_ULTRA_MIN_STILL_H) {
        uint32_t q_init = 0u;
        if (jpeg_hdr_mode == PRO_JPEG_HDR_MODE_ULTRA_Q98) {
            q_init = PRO_JPEG_ULTRA_Q98_INIT;
        } else if (jpeg_hdr_mode == PRO_JPEG_HDR_MODE_MAX_Q99 ||
                   jpeg_hdr_mode == PRO_JPEG_HDR_MODE_Q99_HDR_HIF) {
            q_init = PRO_JPEG_ULTRA_Q_INIT;
        }
        if (q_init != 0u) {
            uint32_t target_limit = PRO_JPEG_ULTRA_LIMIT_BYTES;
            if (hw_cap != 0u && hw_cap < target_limit) {
                target_limit = hw_cap;
            }
            out_cow_param->q_init = q_init;
            out_cow_param->limit_bytes = target_limit;
            if (out_cow_param->cur_limit > 0u && out_cow_param->cur_limit < target_limit) {
                out_cow_param->cur_limit = target_limit;
            }
            applied = 1u;
        }
    }

    /* Always enforce <= hw_cap on both cur_limit and returned hard cap (prevents 0x0233C7DC *2 overflow!) */
    if (hw_cap != 0u && out_cow_param->cur_limit > hw_cap) {
        out_cow_param->cur_limit = hw_cap;
    }
    if (out_safe_hard_cap) {
        uint32_t cap = out_cow_param->limit_bytes;
        if (hw_cap != 0u && (cap == 0u || cap > hw_cap)) {
            cap = hw_cap;
        }
        *out_safe_hard_cap = cap;
    }
    return applied;
}

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

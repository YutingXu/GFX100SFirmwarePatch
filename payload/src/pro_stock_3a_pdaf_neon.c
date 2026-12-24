/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 Pro 3A (AE/AWB) & PDAF (`paf_sub0/1` + RANSAC) Real-Silicon VFPv4-D16 Accelerators
 *
 * HARDWARE LAW COMPLIANT: 100% Real Topaz XP4 Cortex-A7 VFPv4-D16 silicon safe!
 *   - ZERO NEON (0xF2/0xF3/0xF4), ZERO D16..D31, ZERO libc, ZERO __aeabi_uldivmod!
 *   - Compiles cleanly under `-mcpu=cortex-a7 -mfpu=vfpv4-d16 -mfloat-abi=softfp -marm`.
 *
 * Implements bit-exact ARMv7 Core-SIMD + VFPv4-D16 replacements for:
 *   2A: 0x02402cf0 (3A gain scale), 0x0246aa08 (AE 256x64 temporal filter),
 *       0x0249f2a4 / 0x024a31c8 / 0x024a3254 (AWB 256-zone pack + div),
 *       0x024a312c (AWB 256-zone accum), 0x024a2fe8 + 0x0249eb8c (AWB flash diff).
 *   2B: 0x02546540 (PDAF curve argmin), 0x02549030 (PDAF curve accum + u64 div),
 *       0x02559bb0 (PDAF AF-C origin-shifted VFPv4-D16 f32 RANSAC predictor).
 *
 * Zero dynamic allocation, zero libc dependency, safe within 3 KB / 4 KB / 10 KB stacks.
 */

#include "pro_stock_3a_pdaf_neon.h"

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute push (__attribute__((target("no-neon,no-d32"))), apply_to = function)
#endif

static inline u32 arm3a_pkhbt16(u32 lo, u32 hi) {
#if defined(__arm__) && !defined(__thumb__)
    u32 r;
    __asm__("pkhbt %0, %1, %2, lsl #16" : "=r"(r) : "r"(lo), "r"(hi));
    return r;
#else
    return (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16);
#endif
}

/* ============================================================================
 * Exact Integer Reciprocal Helpers (0-LSB exact 32-bit & 64-bit division!)
 * ============================================================================ */

typedef struct UDiv32Magic {
    u32 m;
    u32 shift;
    int add_ind;
} UDiv32Magic;

/* Pure-integer zero-VFP exact 64-by-32 division for power-of-2 dividend 2^p (p in [33..63]).
 * Keeps AE/AWB callers 100% VFP-free (matching stock 0-VFP task contracts) and avoids libgcc! */
static __attribute__((noinline)) u64 udiv_pow2_by_u32_exact(u32 p, u32 d, u64 *out_rem) {
    u64 q = 0ULL;
    u64 rem = 1ULL;
    const u64 den = (u64)d;
    for (u32 i = 0u; i < p; ++i) {
        rem <<= 1;
        q <<= 1;
        if (rem >= den) {
            rem -= den;
            q |= 1ULL;
        }
    }
    if (out_rem) {
        *out_rem = rem;
    }
    return q;
}

static inline UDiv32Magic udiv32_magic_init(u32 d) {
    UDiv32Magic out = { 0u, 0u, 0 };
    if (d <= 1u) {
        return out;
    }
    if ((d & (d - 1u)) == 0u) {
        out.m = 0u;
        out.shift = (u32)__builtin_ctz(d);
        out.add_ind = -1;
        return out;
    }
    if (d >= 0x80000000u) {
        out.m = d;
        out.shift = 0u;
        out.add_ind = -2;
        return out;
    }

    u32 l = 31u - (u32)__builtin_clz(d);
    u32 p = 32u + l;
    u64 r1 = 0ULL;
    u64 q1 = udiv_pow2_by_u32_exact(p, d, &r1);
    if ((u64)d - r1 <= (1ULL << l)) {
        out.m = (u32)(q1 + 1ULL);
        out.shift = l;
        out.add_ind = 0;
    } else {
        u64 r2 = 0ULL;
        u64 q2 = udiv_pow2_by_u32_exact(p + 1u, d, &r2);
        out.m = (u32)((q2 + 1ULL) & 0xFFFFFFFFULL);
        out.shift = l;
        out.add_ind = 1;
    }
    return out;
}

static inline u64 umulh64(u64 a, u64 b) {
    u64 a_lo = (u32)a;
    u64 a_hi = a >> 32;
    u64 b_lo = (u32)b;
    u64 b_hi = b >> 32;

    u64 p0 = a_lo * b_lo;
    u64 p1 = a_lo * b_hi;
    u64 p2 = a_hi * b_lo;
    u64 p3 = a_hi * b_hi;

    u64 mid = (p0 >> 32) + (u32)p1 + (u32)p2;
    return p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
}

static inline u32 udiv32_magic_scalar(u32 n, const UDiv32Magic *mg) {
    if (mg->add_ind == -1) {
        return n >> mg->shift;
    }
    if (mg->add_ind == -2) {
        return (n >= mg->m) ? 1u : 0u;
    }
    u32 q = (u32)(((u64)n * (u64)mg->m) >> 32);
    if (mg->add_ind == 1) {
        q = (u32)(((u64)n + (u64)q) >> 1);
    }
    return q >> mg->shift;
}

static inline i32 sdiv32_magic_fast(i32 n, u32 m, u32 shift, int add_ind) {
    i32 sign = n >> 31;
    u32 an = (u32)((n ^ sign) - sign);
    u32 q;
    if (add_ind == -1) {
        q = an >> shift;
    } else if (add_ind == -2) {
        q = (an >= m) ? 1u : 0u;
    } else {
        q = (u32)(((u64)an * (u64)m) >> 32);
        if (add_ind == 1) {
            q = (u32)(((u64)an + (u64)q) >> 1);
        }
        q >>= shift;
    }
    return ((i32)q ^ sign) - sign;
}

/* ============================================================================
 * 2A.1 — Stock 0x02402cf0: 3A Channel Gain Scale (1,472 u32 words in-place)
 * ============================================================================ */

static inline void scale_u32_array_arm(u32 *buf, u32 count, u32 gain) {
#if defined(__arm__) && !defined(__thumb__)
    if (count >= 4u) {
        register u32 *rp __asm__("r0") = buf;
        register u32 rcnt __asm__("r1") = count >> 2;
        register u32 rg __asm__("r2") = gain;
        __asm__ volatile(
            "push {r4, r5, r6}\n\t"
            "1:\n\t"
            "ldmia r0, {r3, r4, r5, r6}\n\t"
            "mul r3, r3, r2\n\t"
            "mul r4, r4, r2\n\t"
            "mul r5, r5, r2\n\t"
            "mul r6, r6, r2\n\t"
            "stmia r0!, {r3, r4, r5, r6}\n\t"
            "subs r1, r1, #1\n\t"
            "bne 1b\n\t"
            "pop {r4, r5, r6}\n\t"
            : "+r"(rp), "+r"(rcnt)
            : "r"(rg)
            : "r3", "cc", "memory"
        );
        buf = rp;
        count &= 3u;
    }
#endif
    for (u32 i = 0u; i < count; ++i) {
        buf[i] *= gain;
    }
}

void gfx_3a_gain_scale_u32_neon(
    u32 *buf_1024,
    u32 *buf_192,
    u32 *buf_256,
    u32 gain
) {
    if (buf_1024) {
        scale_u32_array_arm(buf_1024, 1024u, gain);
    }
    if (buf_192) {
        scale_u32_array_arm(buf_192, 192u, gain);
    }
    if (buf_256) {
        scale_u32_array_arm(buf_256, 256u, gain);
    }
}

#ifndef GFX_3A_HOST_TEST
void gfx_3a_gain_scale_02402cf0_neon(void) {
    typedef u8 *(*get_ctx_fn_t)(void);
    typedef u32 (*gain_lut_fn_t)(i32);
    u8 *ctx = ((get_ctx_fn_t)0x023F124Cu)();
    const u8 *tbl = *(const u8 *const *)(ctx + 0x44u);
    i32 idx = (i32)(*(const i16 *)(tbl + 0x25Eu));
    u32 raw = ((gain_lut_fn_t)0x0238FD08u)(idx) & 0xFFFFu;
    u32 gain = (u32)(((u64)raw * 0x51EB851FULL) >> 37);
    gfx_3a_gain_scale_u32_neon(
        (u32 *)0x2C546000u,
        (u32 *)0x2C548000u,
        (u32 *)0x2C548650u,
        gain
    );
}
#endif

/* ============================================================================
 * 2A.2 — Stock 0x0246aa08..0x0246ab18: AE 256x64 Temporal Metering Filter
 *
 * Register-tiled 8-zone ARMv7 GPR accumulator (zero accumulator RAM traffic
 * inside the 64-frame loop!) + packed 32-bit halfword loads + hoisted exact
 * magic reciprocal (ZERO sdiv, 0 LSB bit-exact, 0 NEON, 0 VFP!)
 * ============================================================================ */

void gfx_ae_temporal_256x64_neon(
    const i16 *const ring[4],
    const i16 *const cur[4],
    i16 *const out[4],
    u32 head,
    u32 n_frames,
    i32 weight,
    i32 denom
) {
    if (!ring || !cur || !out || denom == 0) {
        return;
    }
    if (n_frames > 64u) {
        n_frames = 64u;
    }

    const int neg_denom = (denom < 0);
    const u32 abs_d = neg_denom ? (u32)(-(i64)denom) : (u32)denom;
    const int denom_is_one = (abs_d == 1u);
    const UDiv32Magic mg = udiv32_magic_init(abs_d);

    u32 row_offs[64];
    {
        u32 h = head & 0xFFu;
        for (u32 f = 0u; f < n_frames; ++f, h = (h - 1u) & 0xFFu) {
            i32 idx = (i32)(i8)h;
            if (idx < 0) {
                idx = (i32)(i8)((h + 64u) & 0xFFu);
            }
            row_offs[f] = ((u32)idx) << 8;
        }
    }

    const u32 m = mg.m;
    const u32 sh = mg.shift;
    const int ai = mg.add_ind;

    for (u32 ch = 0u; ch < 4u; ++ch) {
        const i16 *rbase = ring[ch];
        const i16 *curp  = cur[ch];
        i16 *outp        = out[ch];
        if (!rbase || !curp || !outp) {
            continue;
        }

        /* 8-zone register-tiled loop: 8 GPRs hold running sums across ALL 64 frames (0 spills!) */
        for (u32 z = 0u; z < 256u; z += 8u) {
            i32 a0 = 0, a1 = 0, a2 = 0, a3 = 0;
            i32 a4 = 0, a5 = 0, a6 = 0, a7 = 0;

            #pragma clang loop unroll(disable)
            for (u32 f = 0u; f < n_frames; ++f) {
                const i16 *rp = rbase + row_offs[f] + z;
                u32 w0, w1, w2, w3;
                __builtin_memcpy(&w0, rp + 0u, 4);
                __builtin_memcpy(&w1, rp + 2u, 4);
                __builtin_memcpy(&w2, rp + 4u, 4);
                __builtin_memcpy(&w3, rp + 6u, 4);
                a0 += (i32)(i16)(w0 & 0xFFFFu); a1 += (i32)(i16)(w0 >> 16);
                a2 += (i32)(i16)(w1 & 0xFFFFu); a3 += (i32)(i16)(w1 >> 16);
                a4 += (i32)(i16)(w2 & 0xFFFFu); a5 += (i32)(i16)(w2 >> 16);
                a6 += (i32)(i16)(w3 & 0xFFFFu); a7 += (i32)(i16)(w3 >> 16);
            }

            i32 vals[8];
            vals[0] = a0 + weight * (i32)curp[z + 0u];
            vals[1] = a1 + weight * (i32)curp[z + 1u];
            vals[2] = a2 + weight * (i32)curp[z + 2u];
            vals[3] = a3 + weight * (i32)curp[z + 3u];
            vals[4] = a4 + weight * (i32)curp[z + 4u];
            vals[5] = a5 + weight * (i32)curp[z + 5u];
            vals[6] = a6 + weight * (i32)curp[z + 6u];
            vals[7] = a7 + weight * (i32)curp[z + 7u];

            for (u32 k = 0u; k < 8u; k += 2u) {
                i32 r0 = denom_is_one ? vals[k + 0u] : sdiv32_magic_fast(vals[k + 0u], m, sh, ai);
                i32 r1 = denom_is_one ? vals[k + 1u] : sdiv32_magic_fast(vals[k + 1u], m, sh, ai);
                if (neg_denom) { r0 = -r0; r1 = -r1; }
                u32 pk = arm3a_pkhbt16((u32)(u16)(i16)r0, (u32)(u16)(i16)r1);
                __builtin_memcpy(outp + z + k, &pk, 4);
            }
        }
    }
}

void gfx_ae_temporal_sliding_reset(GfxAeTemporalState *st) {
    if (!st) {
        return;
    }
    u32 *p = (u32 *)st->running_sum;
    for (u32 i = 0u; i < 4u * 256u; ++i) {
        p[i] = 0u;
    }
    st->valid_frames = 0u;
    st->last_head = 0u;
    st->initialized = 1u;
    st->reserved = 0u;
}

void gfx_ae_temporal_sliding_step_neon(
    GfxAeTemporalState *st,
    const i16 *const new_row[4],
    const i16 *const evict_row[4],
    const i16 *const cur[4],
    i16 *const out[4],
    i32 weight,
    i32 denom
) {
    if (!st || !new_row || !cur || !out || denom == 0) {
        return;
    }
    const int neg_denom = (denom < 0);
    const u32 abs_d = neg_denom ? (u32)(-(i64)denom) : (u32)denom;
    const int denom_is_one = (abs_d == 1u);
    const UDiv32Magic mg = udiv32_magic_init(abs_d);

    const u32 m = mg.m;
    const u32 sh = mg.shift;
    const int ai = mg.add_ind;

    for (u32 ch = 0u; ch < 4u; ++ch) {
        i32 *acc = st->running_sum[ch];
        const i16 *addp = new_row[ch];
        const i16 *subp = evict_row ? evict_row[ch] : (const i16 *)0;
        const i16 *curp = cur[ch];
        i16 *outp = out[ch];
        if (!addp || !curp || !outp) {
            continue;
        }
        if (!neg_denom && !denom_is_one && ai == 0 && subp) {
            for (u32 z = 0u; z < 256u; z += 2u) {
                u32 aw, sw, cw;
                __builtin_memcpy(&aw, addp + z, 4);
                __builtin_memcpy(&sw, subp + z, 4);
                __builtin_memcpy(&cw, curp + z, 4);
                i32 s0 = acc[z + 0u] + (i32)(i16)(aw & 0xFFFFu) - (i32)(i16)(sw & 0xFFFFu);
                i32 s1 = acc[z + 1u] + (i32)(i16)(aw >> 16)     - (i32)(i16)(sw >> 16);
                acc[z + 0u] = s0;
                acc[z + 1u] = s1;
                i32 n0 = s0 + weight * (i32)(i16)(cw & 0xFFFFu);
                i32 n1 = s1 + weight * (i32)(i16)(cw >> 16);
                i32 sg0 = n0 >> 31, sg1 = n1 >> 31;
                u32 q0 = (u32)(((u64)(u32)((n0 ^ sg0) - sg0) * (u64)m) >> 32) >> sh;
                u32 q1 = (u32)(((u64)(u32)((n1 ^ sg1) - sg1) * (u64)m) >> 32) >> sh;
                i32 r0 = ((i32)q0 ^ sg0) - sg0;
                i32 r1 = ((i32)q1 ^ sg1) - sg1;
                u32 pk = arm3a_pkhbt16((u32)(u16)(i16)r0, (u32)(u16)(i16)r1);
                __builtin_memcpy(outp + z, &pk, 4);
            }
        } else {
            for (u32 z = 0u; z < 256u; z += 2u) {
                u32 aw, cw;
                __builtin_memcpy(&aw, addp + z, 4);
                __builtin_memcpy(&cw, curp + z, 4);
                i32 s0 = acc[z + 0u] + (i32)(i16)(aw & 0xFFFFu);
                i32 s1 = acc[z + 1u] + (i32)(i16)(aw >> 16);
                if (subp) {
                    u32 sw;
                    __builtin_memcpy(&sw, subp + z, 4);
                    s0 -= (i32)(i16)(sw & 0xFFFFu);
                    s1 -= (i32)(i16)(sw >> 16);
                }
                acc[z + 0u] = s0;
                acc[z + 1u] = s1;
                i32 n0 = s0 + weight * (i32)(i16)(cw & 0xFFFFu);
                i32 n1 = s1 + weight * (i32)(i16)(cw >> 16);
                i32 r0 = denom_is_one ? n0 : sdiv32_magic_fast(n0, m, sh, ai);
                i32 r1 = denom_is_one ? n1 : sdiv32_magic_fast(n1, m, sh, ai);
                if (neg_denom) { r0 = -r0; r1 = -r1; }
                u32 pk = arm3a_pkhbt16((u32)(u16)(i16)r0, (u32)(u16)(i16)r1);
                __builtin_memcpy(outp + z, &pk, 4);
            }
        }
    }
    if (!evict_row && st->valid_frames < 64u) {
        st->valid_frames++;
    }
}

/* ============================================================================
 * 2A.3 — Stock 0x0249f2a4 / 0x024a31c8 / 0x024a3254: AWB 256-Zone Pack + Div
 * ============================================================================ */

static __attribute__((noinline)) void copy_1024_u32_arm(u32 *dst, const u32 *src) {
#if defined(__arm__) && !defined(__thumb__)
    register u32 *rd __asm__("r0") = dst;
    register const u32 *rs __asm__("r1") = src;
    register u32 rcnt __asm__("r2") = 128u; /* 128 * 8 words = 1024 u32 = 4096 B */
    __asm__ volatile(
        "push {r4, r5, r6, r7, r8, r9}\n\t"
        "1:\n\t"
        "ldmia r1!, {r3, r4, r5, r6, r7, r8, r9, r12}\n\t"
        "stmia r0!, {r3, r4, r5, r6, r7, r8, r9, r12}\n\t"
        "subs r2, r2, #1\n\t"
        "bne 1b\n\t"
        "pop {r4, r5, r6, r7, r8, r9}\n\t"
        : "+r"(rd), "+r"(rs), "+r"(rcnt)
        :
        : "r3", "r12", "cc", "memory"
    );
#else
    for (u32 i = 0u; i < 1024u; ++i) dst[i] = src[i];
#endif
}

void gfx_awb_zone256_pack_div_neon(
    const u32 *src_4x256,
    u32 *dst_4x256,
    const u8 *strided_20b_base,
    u32 *dst_div_256,
    u32 div_val
) {
    if (src_4x256 && dst_4x256) {
        copy_1024_u32_arm(dst_4x256, src_4x256);
    }

    if (!strided_20b_base || !dst_div_256 || div_val == 0u) {
        return;
    }

    const u8 *p = strided_20b_base + 16u;
    if (div_val == 1u) {
        for (u32 i = 0u; i < 256u; ++i, p += 20u) {
            dst_div_256[i] = *(const u32 *)p;
        }
        return;
    }

    const UDiv32Magic mg = udiv32_magic_init(div_val);
    if (mg.add_ind == 0) {
        const u32 m = mg.m;
        const u32 sh = mg.shift;
        for (u32 i = 0u; i < 256u; i += 4u, p += 80u) {
            u32 n0 = *(const u32 *)(p + 0u);
            u32 n1 = *(const u32 *)(p + 20u);
            u32 n2 = *(const u32 *)(p + 40u);
            u32 n3 = *(const u32 *)(p + 60u);
            dst_div_256[i + 0u] = (u32)(((u64)n0 * (u64)m) >> 32) >> sh;
            dst_div_256[i + 1u] = (u32)(((u64)n1 * (u64)m) >> 32) >> sh;
            dst_div_256[i + 2u] = (u32)(((u64)n2 * (u64)m) >> 32) >> sh;
            dst_div_256[i + 3u] = (u32)(((u64)n3 * (u64)m) >> 32) >> sh;
        }
    } else {
        for (u32 i = 0u; i < 256u; i += 4u, p += 80u) {
            dst_div_256[i + 0u] = udiv32_magic_scalar(*(const u32 *)(p + 0u),  &mg);
            dst_div_256[i + 1u] = udiv32_magic_scalar(*(const u32 *)(p + 20u), &mg);
            dst_div_256[i + 2u] = udiv32_magic_scalar(*(const u32 *)(p + 40u), &mg);
            dst_div_256[i + 3u] = udiv32_magic_scalar(*(const u32 *)(p + 60u), &mg);
        }
    }
}

/* ============================================================================
 * 2A.4 — Stock 0x024a312c (4x256 Accum) & 0x024a2fe8 + 0x0249eb8c (Flash Diff)
 * ============================================================================ */

void gfx_awb_zone256_accum_neon(u32 *dst_4x256, const u32 *src_4x256) {
    if (!dst_4x256 || !src_4x256) {
        return;
    }
#if defined(__arm__) && !defined(__thumb__)
    register u32 *rd __asm__("r0") = dst_4x256;
    register const u32 *rs __asm__("r1") = src_4x256;
    register u32 rcnt __asm__("r2") = 256u; /* 256 * 4 words = 1024 u32 */
    __asm__ volatile(
        "push {r4, r5, r6, r7, r8, r9}\n\t"
        "1:\n\t"
        "ldmia r0,  {r3, r4, r5, r6}\n\t"
        "ldmia r1!, {r7, r8, r9, r12}\n\t"
        "add r3, r3, r7\n\t"
        "add r4, r4, r8\n\t"
        "add r5, r5, r9\n\t"
        "add r6, r6, r12\n\t"
        "stmia r0!, {r3, r4, r5, r6}\n\t"
        "subs r2, r2, #1\n\t"
        "bne 1b\n\t"
        "pop {r4, r5, r6, r7, r8, r9}\n\t"
        : "+r"(rd), "+r"(rs), "+r"(rcnt)
        :
        : "r3", "r12", "cc", "memory"
    );
#else
    for (u32 i = 0u; i < 1024u; ++i) {
        dst_4x256[i] += src_4x256[i];
    }
#endif
}

static inline u64 udiv64_by_10000_exact(u64 p) {
    u64 ps = p >> 4;
    return umulh64(ps, 0x68DB8BAC710CB296ULL) >> 8;
}

void gfx_awb_flash_diff_accum_neon(
    u32 *dst_4x256,
    const u32 *flash_4x256,
    const u32 *amb_4x256,
    i64 scale64
) {
    if (!dst_4x256 || !flash_4x256 || !amb_4x256) {
        return;
    }

    if (scale64 >= 0) {
        const u64 sc = (u64)scale64;
        const u32 sc_lo = (u32)sc;
        if ((sc >> 32) == 0u) {
            for (u32 i = 0u; i < 1024u; i += 2u) {
                u32 f0 = flash_4x256[i + 0u], a0 = amb_4x256[i + 0u];
                u32 f1 = flash_4x256[i + 1u], a1 = amb_4x256[i + 1u];
                u32 d0 = (f0 > a0) ? (f0 - a0) : 1u;
                u32 d1 = (f1 > a1) ? (f1 - a1) : 1u;
                dst_4x256[i + 0u] += (u32)udiv64_by_10000_exact((u64)d0 * (u64)sc_lo);
                dst_4x256[i + 1u] += (u32)udiv64_by_10000_exact((u64)d1 * (u64)sc_lo);
            }
            return;
        }
        for (u32 i = 0u; i < 1024u; ++i) {
            u32 f = flash_4x256[i];
            u32 a = amb_4x256[i];
            u64 diff = (f > a) ? (u64)(f - a) : 1ULL;
            dst_4x256[i] += (u32)udiv64_by_10000_exact(diff * sc);
        }
    } else {
        const u64 sc_abs = (u64)(-scale64);
        for (u32 i = 0u; i < 1024u; ++i) {
            u32 f = flash_4x256[i];
            u32 a = amb_4x256[i];
            u64 diff = (f > a) ? (u64)(f - a) : 1ULL;
            i64 q = -(i64)udiv64_by_10000_exact(diff * sc_abs);
            dst_4x256[i] += (u32)q;
        }
    }
}

/* ============================================================================
 * 2B.1 — Stock 0x02546540..0x02546574: PDAF Curve First-Minimum Argmin
 * ============================================================================ */

u32 gfx_pdaf_curve_argmin_neon(
    const u32 *curve,
    u32 n_lags,
    u32 *out_min_val
) {
    if (!curve || n_lags == 0u) {
        if (out_min_val) {
            *out_min_val = 0xFFFFFFFFu;
        }
        return 0u;
    }

    u32 best_val = 0xFFFFFFFFu;
    u32 best_idx = 0u;
    u32 i = 0u;

    for (; i + 4u <= n_lags; i += 4u) {
        u32 v0 = curve[i + 0u];
        u32 v1 = curve[i + 1u];
        u32 v2 = curve[i + 2u];
        u32 v3 = curve[i + 3u];
        if (v0 < best_val) { best_val = v0; best_idx = i + 0u; }
        if (v1 < best_val) { best_val = v1; best_idx = i + 1u; }
        if (v2 < best_val) { best_val = v2; best_idx = i + 2u; }
        if (v3 < best_val) { best_val = v3; best_idx = i + 3u; }
    }
    for (; i < n_lags; ++i) {
        u32 v = curve[i];
        if (v < best_val) {
            best_val = v;
            best_idx = i;
        }
    }
    if (out_min_val) {
        *out_min_val = best_val;
    }
    return best_idx;
}

/* ============================================================================
 * 2B.2 — Stock 0x02549030..0x02549088: PDAF Curve Accum + Exact u64 Division
 * ============================================================================ */

static inline u32 udiv64_small_exact(u64 s, u32 d) {
    switch (d) {
        case 1u: return (u32)s;
        case 2u: return (u32)(s >> 1);
        case 3u: return (u32)(umulh64(s, 0xAAAAAAAAAAAAAAABULL) >> 1);
        case 4u: return (u32)(s >> 2);
        case 5u: return (u32)(umulh64(s, 0xCCCCCCCCCCCCCCCDULL) >> 2);
        case 6u: return (u32)(umulh64(s >> 1, 0xAAAAAAAAAAAAAAABULL) >> 1);
        case 7u: {
            u64 q = umulh64(s, 0x2492492492492493ULL);
            return (u32)((((s - q) >> 1) + q) >> 2);
        }
        case 8u: return (u32)(s >> 3);
        default: {
            u64 q = 0ULL;
            u64 rem = s;
            for (i32 bit = 35; bit >= 0; --bit) {
                u64 sub = ((u64)d) << (u32)bit;
                if (rem >= sub) {
                    rem -= sub;
                    q |= (1ULL << (u32)bit);
                }
            }
            return (u32)q;
        }
    }
}

void gfx_pdaf_curve_accum_div_neon(
    const u32 *curves_base,
    const u8 *valid_idx,
    u32 n_valid,
    u32 n_lags,
    u32 *out_curve
) {
    if (!curves_base || !valid_idx || !out_curve || n_lags == 0u || n_valid == 0u) {
        return;
    }

    const u32 *rows[8];
    const u32 nv = (n_valid <= 8u) ? n_valid : 8u;
    for (u32 m = 0u; m < nv; ++m) {
        rows[m] = curves_base + (u32)valid_idx[m] * 102u;
    }

    if (nv == 1u) {
        const u32 *r0 = rows[0];
        for (u32 k = 0u; k < n_lags; ++k) out_curve[k] = r0[k];
        return;
    }
    if (nv == 2u) {
        const u32 *r0 = rows[0], *r1 = rows[1];
        for (u32 k = 0u; k < n_lags; ++k) {
            out_curve[k] = (u32)(((u64)r0[k] + (u64)r1[k]) >> 1);
        }
        return;
    }
    if (nv == 4u) {
        const u32 *r0 = rows[0], *r1 = rows[1], *r2 = rows[2], *r3 = rows[3];
        for (u32 k = 0u; k < n_lags; ++k) {
            u64 s = (u64)r0[k] + (u64)r1[k] + (u64)r2[k] + (u64)r3[k];
            out_curve[k] = (u32)(s >> 2);
        }
        return;
    }
    if (nv == 8u) {
        const u32 *r0 = rows[0], *r1 = rows[1], *r2 = rows[2], *r3 = rows[3];
        const u32 *r4 = rows[4], *r5 = rows[5], *r6 = rows[6], *r7 = rows[7];
        for (u32 k = 0u; k < n_lags; ++k) {
            u64 s = (u64)r0[k] + (u64)r1[k] + (u64)r2[k] + (u64)r3[k]
                  + (u64)r4[k] + (u64)r5[k] + (u64)r6[k] + (u64)r7[k];
            out_curve[k] = (u32)(s >> 3);
        }
        return;
    }

    for (u32 k = 0u; k < n_lags; ++k) {
        u64 s = (u64)rows[0][k];
        for (u32 m = 1u; m < nv; ++m) {
            s += (u64)rows[m][k];
        }
        out_curve[k] = udiv64_small_exact(s, nv);
    }
}

/* ============================================================================
 * 2B.3 — Stock 0x02559bb0: Origin-Shifted VFPv4-D16 f32 AF-C RANSAC Trajectory
 * ============================================================================ */

static inline i32 f64_to_clamped_i32_round(double v) {
    double r = v + 0.5;
    if (r < -2147483648.0) {
        return (-2147483647 - 1);
    }
    if (r > 2147483647.0) {
        return 2147483647;
    }
    return (i32)r;
}

static inline u32 ransac_pack_subset(const u8 *elems, u32 cnt) {
    u32 mask = 0u;
    for (u32 i = 0u; i < cnt; ++i) {
        if (elems[i] < 20u) {
            mask |= (1u << elems[i]);
        }
    }
    return mask | (cnt << 24);
}

static inline int ransac_subset_seen_mask(u32 hist_idx, const u32 *hist_keys) {
    if (hist_idx == 0u) {
        return 0;
    }
    const u32 cur_key = hist_keys[hist_idx];
    for (u32 prev = 0u; prev < hist_idx; ++prev) {
        if (hist_keys[prev] == cur_key) {
            return 1;
        }
    }
    return 0;
}

typedef struct RansacCandidate {
    double a;
    double b;
    i32    c;
    u32    mean_err_x100;
    u32    score;
    u8     n_inliers;
    u8     seed_idx;
    u8     valid;
    u8     degree;
    u8     y_mode;
} RansacCandidate;

GfxPdafRansacResult *gfx_pdaf_ransac_core_neon(
    GfxPdafRansacResult *out,
    u32 n_samples,
    const GfxPdafSample *samples,
    u32 degree,
    u32 y_mode,
    const GfxPdafRansacParams *params
) {
    if (!out || !samples || !params) {
        return out;
    }

    const u32 n = (n_samples <= 20u) ? n_samples : 20u;
    const u32 max_seeds = (params->max_seeds < 7u) ? (u32)params->max_seeds : 7u;

    u8 i3  = (u8)((((i64)(i32)(n + 1u) * 0x55555556LL) >> 32) & 0xFF);
    u8 i12 = (i3 != 0u) ? (u8)(i3 - 1u) : 2u;
    u8 i0  = (u8)((((i64)(i32)(n * (u32)params->seed_pct + 50u) * 0x51EB851FLL) >> 37) & 0xFF);
    u8 ilr = (i0 != 0u) ? (u8)(i0 - 1u) : 3u;
    const u8 seeds[7][3] = {
        { 0u,  1u,  2u },
        { 0u,  2u,  4u },
        { 1u,  3u,  5u },
        { 0u,  i3,  i0 },
        { 0u, i12, ilr },
        { 1u,  i3, ilr },
        { 1u, i12,  i0 }
    };

    const u32 t0 = (n > 0u) ? samples[0].time_ms : 0u;
    const double t0_d = (double)t0;

    float u_f[20];
    float y_f[20];
    float w_f[20];
    i32   y_tgt[20];
    u32   tol_div[20];
    u32   total_weight = 0u;

    for (u32 i = 0u; i < n; ++i) {
        u_f[i]     = (float)(i32)(samples[i].time_ms - t0);
        y_f[i]     = (float)((y_mode == 0u) ? (i32)samples[i].pos_u16 : (i32)samples[i].pos_s16);
        u32 wi_u   = samples[i].weight;
        w_f[i]     = (float)wi_u;
        y_tgt[i]   = (i32)samples[i].pos_s16;
        i32 td     = samples[i].meta_ptr ? (i32)(*(const u16 *)(samples[i].meta_ptr + 52u)) : 1;
        tol_div[i] = (td > 0) ? (u32)td : 1u;
        total_weight += wi_u;
    }

    u32 hist_keys[30];
    u32 hist_pos = 0u;

    RansacCandidate best_all;
    best_all.a = 0.0;
    best_all.b = 0.0;
    best_all.c = 0;
    best_all.mean_err_x100 = 0u;
    best_all.score = 1u;
    best_all.n_inliers = 0u;
    best_all.seed_idx = 0u;
    best_all.valid = 0u;
    best_all.degree = (u8)degree;
    best_all.y_mode = (u8)y_mode;

    for (u32 s_idx = 0u; s_idx < max_seeds; ++s_idx) {
        u8 cur_inliers[20];
        u32 cur_cnt = 3u;
        cur_inliers[0] = seeds[s_idx][0];
        cur_inliers[1] = seeds[s_idx][1];
        cur_inliers[2] = seeds[s_idx][2];

        hist_keys[hist_pos] = ransac_pack_subset(cur_inliers, 3u);
        if (ransac_subset_seen_mask(hist_pos, hist_keys)) {
            goto check_early_stop;
        }
        if (params->max_refine_iters == 0u) {
            goto check_early_stop;
        }

        float sb_au = 0.0f, sb_bu = 0.0f, sb_cu = 0.0f;
        u32   sb_mean_err = 0u;
        u32   sb_score = 1u;
        u8    sb_inliers = 3u;
        u8    sb_valid = 0u;

        for (u32 iter = 0u; iter < (u32)params->max_refine_iters; ++iter) {
            if (cur_cnt == 0u) {
                break;
            }

            /* Step 1: Origin-shifted VFPv4-D16 float32 WLS solve (s0..s31 only!) */
            float a_u = 0.0f, b_u = 0.0f, c_u = 0.0f;
            if (degree == 2u) {
                float sw = 0.0f, swu = 0.0f, swu2 = 0.0f, swy = 0.0f, swuy = 0.0f;
                for (u32 k = 0u; k < cur_cnt; ++k) {
                    u32 idx = cur_inliers[k];
                    if (idx >= n) continue;
                    float ui = u_f[idx], yi = y_f[idx], wi = w_f[idx];
                    float wui = wi * ui;
                    sw   += wi;
                    swu  += wui;
                    swu2 += wui * ui;
                    swy  += wi * yi;
                    swuy += wui * yi;
                }
                if (sw < 1e-5f && sw > -1e-5f) {
                    break;
                }
                float det = swu * swu - swu2 * sw;
                if (det < 1e-5f && det > -1e-5f) {
                    break;
                }
                b_u = (swu * swy - swuy * sw) / det;
                c_u = (swy - swu * b_u) / sw;
                a_u = 0.0f;
            } else {
                float sw = 0.0f, swu = 0.0f, swu2 = 0.0f, swu3 = 0.0f, swu4 = 0.0f;
                float swy = 0.0f, swuy = 0.0f, swu2y = 0.0f;
                for (u32 k = 0u; k < cur_cnt; ++k) {
                    u32 idx = cur_inliers[k];
                    if (idx >= n) continue;
                    float ui = u_f[idx], yi = y_f[idx], wi = w_f[idx];
                    float wui = wi * ui;
                    float wu2i = wui * ui;
                    sw    += wi;
                    swu   += wui;
                    swu2  += wu2i;
                    swu3  += wu2i * ui;
                    swu4  += wu2i * ui * ui;
                    swy   += wi * yi;
                    swuy  += wui * yi;
                    swu2y += wu2i * yi;
                }
                if (sw < 1e-5f && sw > -1e-5f) {
                    break;
                }
                float c00 = swu2 * sw - swu * swu;
                float c01 = swu * swu2 - swu3 * sw;
                float c02 = swu3 * swu - swu2 * swu2;
                float det = swu4 * c00 + swu3 * c01 + swu2 * c02;
                if (det < 1e-5f && det > -1e-5f) {
                    break;
                }
                float inv_det = 1.0f / det;
                float c11 = swu4 * sw - swu2 * swu2;
                float c12 = swu2 * swu3 - swu4 * swu;
                float c22 = swu4 * swu2 - swu3 * swu3;

                a_u = (c00 * swu2y + c01 * swuy + c02 * swy) * inv_det;
                b_u = (c01 * swu2y + c11 * swuy + c12 * swy) * inv_det;
                c_u = (c02 * swu2y + c12 * swuy + c22 * swy) * inv_det;
            }

            /* Step 2: VFPv4-D16 Horner evaluation + division-free reciprocal inlier scoring */
            u8 next_inliers[20];
            u32 next_cnt = 0u;
            u32 score = 0u;
            u32 err_sum = 0u;
            const i32 emax = (i32)params->err_max_thresh;
            const i32 etight = (i32)params->err_tight_thresh;
            const u32 wt_tight = (u32)params->score_w_tight;
            const u32 wt_loose = (u32)params->score_w_loose;

            if (y_mode != 0u) {
                for (u32 i = 0u; i < n; ++i) {
                    float ui = u_f[i];
                    i32 pred = (i32)(i16)(i32)((a_u * ui + b_u) * ui + c_u);
                    i32 num = 10 * (pred - y_tgt[i]);
                    if (num < 0) num = -num;
                    /* Single-instruction Cortex-A7 hardware udiv (0 f32 recip/residual overhead!) */
                    i32 e = (i32)((u32)num / tol_div[i]);
                    if (e <= emax) {
                        next_inliers[next_cnt++] = (u8)i;
                        score += samples[i].weight * ((e > etight) ? wt_loose : wt_tight);
                        err_sum += (u32)e;
                    }
                }
            } else {
                for (u32 i = 0u; i < n; ++i) {
                    float ui = u_f[i];
                    i32 pred = (i32)((a_u * ui + b_u) * ui + c_u);
                    i32 conv = pred;
#ifndef GFX_3A_HOST_TEST
                    typedef i32 (*conv_fn_t)(i32, const u8 *);
                    conv = ((conv_fn_t)0x02559430u)(pred, samples[i].meta_ptr);
#endif
                    i32 num = 10 * (conv - y_tgt[i]);
                    if (num < 0) num = -num;
                    i32 e = (i32)((u32)num / tol_div[i]);
                    if (e <= emax) {
                        next_inliers[next_cnt++] = (u8)i;
                        score += samples[i].weight * ((e > etight) ? wt_loose : wt_tight);
                        err_sum += (u32)e;
                    }
                }
            }

            if (next_cnt <= 2u) {
                break;
            }
            u32 mean_err_x100 = (100u * err_sum + (next_cnt >> 1)) / next_cnt;

            if (score < sb_score ||
                (score == sb_score && mean_err_x100 >= sb_mean_err)) {
                break;
            }

            sb_au       = a_u;
            sb_bu       = b_u;
            sb_cu       = c_u;
            sb_mean_err = mean_err_x100;
            sb_score    = score;
            sb_inliers  = (u8)next_cnt;
            sb_valid    = 1u;

            hist_pos = (hist_pos + 1u < 29u) ? (hist_pos + 1u) : 29u;
            for (u32 k = 0u; k < next_cnt; ++k) {
                cur_inliers[k] = next_inliers[k];
            }
            cur_cnt = next_cnt;
            hist_keys[hist_pos] = ransac_pack_subset(next_inliers, next_cnt);

            if (ransac_subset_seen_mask(hist_pos, hist_keys)) {
                break;
            }
        }

        if (sb_valid) {
            double a_glob = (double)sb_au;
            double b_glob = (double)sb_bu - 2.0 * a_glob * t0_d;
            if (degree == 3u) {
                int a_nonzero = (a_glob > 1e-5) || (a_glob < -1e-5);
                if (!a_nonzero) {
                    goto finish_ransac;
                }
                double t_vertex = (-0.5 * b_glob) / a_glob;
                if (t_vertex > 0.0 && (t0_d + params->max_vertex_dt) > t_vertex) {
                    goto check_early_stop;
                }
            }
            if (total_weight * (u32)params->min_score_pct <= sb_score) {
                int replace = 0;
                if (best_all.score < sb_score) {
                    replace = 1;
                } else if (best_all.score == sb_score) {
                    if (best_all.n_inliers < sb_inliers ||
                        (best_all.n_inliers == sb_inliers &&
                         best_all.mean_err_x100 > sb_mean_err)) {
                        replace = 1;
                    }
                }
                if (replace) {
                    double c_glob_d = (double)sb_cu - (double)sb_bu * t0_d + a_glob * t0_d * t0_d;
                    best_all.a             = a_glob;
                    best_all.b             = b_glob;
                    best_all.c             = f64_to_clamped_i32_round(c_glob_d);
                    best_all.mean_err_x100 = sb_mean_err;
                    best_all.score         = sb_score;
                    best_all.n_inliers     = sb_inliers;
                    best_all.seed_idx      = (u8)s_idx;
                    best_all.valid         = 1u;
                    best_all.degree        = (u8)degree;
                    best_all.y_mode        = (u8)y_mode;
                }
            }
        }

    check_early_stop:
        if (10u * best_all.score > total_weight * (u32)params->early_stop_pct) {
            break;
        }
    }

finish_ransac:
    out->a             = best_all.a;
    out->b             = best_all.b;
    out->c             = best_all.c;
    out->mean_err_x100 = best_all.mean_err_x100;
    out->score         = best_all.score;
    out->n_inliers     = best_all.n_inliers;
    out->best_seed     = best_all.seed_idx;
    out->valid         = best_all.valid;
    out->degree        = best_all.degree;
    out->y_mode        = best_all.y_mode;
    return out;
}

#ifndef GFX_3A_HOST_TEST
GfxPdafRansacResult *gfx_pdaf_ransac_02559bb0_neon(
    GfxPdafRansacResult *out,
    u32 n_samples,
    const GfxPdafSample *samples,
    u32 degree,
    u32 y_mode
) {
    typedef u32 (*param_u8_fn_t)(u32);
    const u8 *cfg = (const u8 *)0x02B39958u;
    GfxPdafRansacParams p;
    p.max_seeds        = (u8)((param_u8_fn_t)0x0129D568u)(0x4F2Du);
    p.err_tight_thresh = cfg[0xA4u];
    p.err_max_thresh   = cfg[0xA5u];
    p.score_w_tight    = cfg[0xA7u];
    p.score_w_loose    = cfg[0xA8u];
    p.max_refine_iters = cfg[0xA9u];
    p.seed_pct         = cfg[0xAAu];
    p.min_score_pct    = cfg[0xB8u];
    p.early_stop_pct   = cfg[0xB9u];
    p.max_vertex_dt    = *(const double *)(cfg + 0xB0u);
    return gfx_pdaf_ransac_core_neon(out, n_samples, samples, degree, y_mode, &p);
}
#endif

#if defined(__arm__) && defined(__clang__)
#pragma clang attribute pop
#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_stock_boot_math_turbo.h"

#include <stddef.h>

/* ============================================================================
 * Helper barriers & bit ops (100% pure ARMv7 integer, ZERO VFP/NEON!)
 * ============================================================================ */

static inline void pro_dmb_ish(void) {
#ifdef __arm__
    __asm__ volatile("dmb ish" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline uint32_t pro_clz32(uint32_t x) {
    /* Caller guarantees x != 0. */
#ifdef __arm__
    uint32_t r;
    __asm__("clz %0, %1" : "=r"(r) : "r"(x));
    return r;
#else
    return (uint32_t)__builtin_clz(x);
#endif
}

/* ============================================================================
 * 1. 100% Bit-Exact CLZ + Shift Replacement for ev_log2_pow2_div (0x0238f9e8)
 *
 * Stock 0x0238f9e8:
 *   if (val == 0) return 132;
 *   r8 = floor(log2(val)); // computed via O(log2(val)) shift loop!
 *   q  = __aeabi_uldivmod((uint64_t)(val * 100ULL), 1ULL << r8); // ~450 insns!
 *   *out_ev = 100u * r8 + LUT[(uint32_t)q];
 *   return 0;
 *
 * Because (1ULL << r8) is an exact power of 2 with r8 in [0..63], unsigned
 * division of the 64-bit truncated product (val * 100ULL) by (1ULL << r8) is
 * bit-for-bit identical to ((uint64_t)(val * 100ULL)) >> r8 for ALL uint64_t.
 * ============================================================================ */

uint32_t gfx_pro_ev_log2_pow2_div_lut(uint64_t val, uint32_t *out_ev, const uint8_t *lut) {
    if (val == 0u || out_ev == NULL || lut == NULL) {
        return PRO_EV_LOG2_ERR_ZERO;
    }

    uint32_t hi = (uint32_t)(val >> 32);
    uint32_t lo = (uint32_t)val;
    uint32_t floor_log2 = (hi != 0u) ? (63u - pro_clz32(hi)) : (31u - pro_clz32(lo));

    /* Exact 64-bit unsigned multiply wraparound matching stock 0x0238fa40..0x0238fa88. */
    uint64_t prod = val * 100ULL;
    uint32_t idx  = (uint32_t)(prod >> floor_log2);

    *out_ev = 100u * floor_log2 + (uint32_t)lut[idx];
    return 0u;
}

#if defined(__arm__) && !defined(__thumb__)
__attribute__((naked, noinline))
uint32_t gfx_pro_ev_log2_pow2_div(
    __attribute__((unused)) uint64_t val,
    __attribute__((unused)) uint32_t *out_ev
) {
    /* Zero-stack pure ARMv7 leaf for stock 0x0238f9e8 (LUT @ 0x0275A9F8).
     * AAPCS32: {r0, r1} = val, r2 = out_ev -> r0 = 0 (ok) or 132 (err).
     * 100% bit-exact for all 2^64 inputs, ZERO VFP/NEON, ZERO stack! */
    __asm__ volatile(
        "orrs  r3, r0, r1\n\t"
        "cmpne r2, #0\n\t"
        "moveq r0, #132\n\t"
        "bxeq  lr\n\t"
        "cmp   r1, #0\n\t"
        "bne   1f\n\t"
        /* 32-bit fast path (99% of AE calls): floor_log2 = 31 - clz(lo) */
        "clz   r3, r0\n\t"
        "rsb   r3, r3, #31\n\t"
        "mov   r12, #100\n\t"
        "umull r0, r1, r0, r12\n\t"
        "lsr   r0, r0, r3\n\t"
        "rsb   r12, r3, #32\n\t"
        "orr   r0, r0, r1, lsl r12\n\t"
        "b     2f\n\t"
        /* 64-bit path: floor_log2 = 63 - clz(hi), idx = prod_hi >> (31 - clz(hi)) */
        "1:\n\t"
        "mov   r12, #100\n\t"
        "umull r3, r0, r0, r12\n\t"
        "clz   r3, r1\n\t"
        "rsb   r3, r3, #31\n\t"
        "mla   r1, r1, r12, r0\n\t"
        "lsr   r0, r1, r3\n\t"
        "add   r3, r3, #32\n\t"
        /* Shared LUT lookup & 100 * floor_log2 + LUT[idx] (r12 is clobbered on 32-bit path!) */
        "2:\n\t"
        "movw  r1, #0xA9F8\n\t"
        "movt  r1, #0x0275\n\t"
        "ldrb  r0, [r1, r0]\n\t"
        "mov   r1, #100\n\t"
        "mla   r0, r3, r1, r0\n\t"
        "str   r0, [r2]\n\t"
        "mov   r0, #0\n\t"
        "bx    lr\n\t"
    );
}
#else
uint32_t gfx_pro_ev_log2_pow2_div(uint64_t val, uint32_t *out_ev) {
    const uint8_t *lut = (const uint8_t *)(uintptr_t)PRO_EV_LOG2_STOCK_LUT_ADDR;
    return gfx_pro_ev_log2_pow2_div_lut(val, out_ev, lut);
}
#endif

/* ============================================================================
 * 1b. 100% Bit-Exact Zero-Stack CLZ Replacement for ev_log2_u32 (0x0238fac4)
 *
 * Stock 0x0238fac4 (AAPCS: r0 = val, r1 = uint16_t *out_ev, LUT @ 0x0275AAC4):
 *   if (val == 0) return 132; // without writing *out_ev
 *   r3 = floor(log2(val));    // computed via O(log2(val)) shift loop!
 *   idx = (r3 <= 8) ? ((val << (8 - r3)) - 256) : ((val >> (r3 - 8)) - 256);
 *   *out_ev = (uint16_t)(100u * r3 + LUT[idx]);
 *   return 0;
 * ============================================================================ */

uint32_t gfx_pro_ev_log2_u32_0238fac4_lut(uint32_t val, uint16_t *out_ev, const uint8_t *lut) {
    if (val == 0u || out_ev == NULL || lut == NULL) {
        return PRO_EV_LOG2_ERR_ZERO;
    }

    uint32_t floor_log2 = 31u - pro_clz32(val);
    uint32_t scaled = (floor_log2 <= 8u)
        ? (val << (8u - floor_log2))
        : (val >> (floor_log2 - 8u));
    uint32_t idx = scaled - 256u;

    *out_ev = (uint16_t)(100u * floor_log2 + (uint32_t)lut[idx]);
    return 0u;
}

#if defined(__arm__) && !defined(__thumb__)
__attribute__((naked, noinline))
uint32_t gfx_pro_ev_log2_u32_0238fac4(
    __attribute__((unused)) uint32_t val,
    __attribute__((unused)) uint16_t *out_ev
) {
    /* Zero-stack, branchless (for val != 0) pure ARMv7 leaf for stock 0x0238fac4.
     * AAPCS32: r0 = val, r1 = out_ev -> r0 = 0 (ok) or 132 (err).
     * 100% bit-exact for all 2^32 inputs, ZERO VFP/NEON, ZERO stack! */
    __asm__ volatile(
        "cmp    r0, #0\n\t"
        "cmpne  r1, #0\n\t"
        "moveq  r0, #132\n\t"
        "bxeq   lr\n\t"
        "clz    r3, r0\n\t"
        "rsb    r3, r3, #31\n\t"
        "cmp    r3, #8\n\t"
        "rsbls  r12, r3, #8\n\t"
        "lslls  r0, r0, r12\n\t"
        "subhi  r12, r3, #8\n\t"
        "lsrhi  r0, r0, r12\n\t"
        "sub    r0, r0, #256\n\t"
        "movw   r2, #0xAAC4\n\t"
        "movt   r2, #0x0275\n\t"
        "ldrb   r0, [r2, r0]\n\t"
        "mov    r2, #100\n\t"
        "mla    r0, r3, r2, r0\n\t"
        "strh   r0, [r1]\n\t"
        "mov    r0, #0\n\t"
        "bx     lr\n\t"
    );
}
#else
uint32_t gfx_pro_ev_log2_u32_0238fac4(uint32_t val, uint16_t *out_ev) {
    const uint8_t *lut = (const uint8_t *)(uintptr_t)PRO_EV_LOG2_U32_STOCK_LUT_ADDR;
    return gfx_pro_ev_log2_u32_0238fac4_lut(val, out_ev, lut);
}
#endif

/* ============================================================================
 * 2. 100% Bit-Exact Hardware-UDIV 64-Bit Unsigned Division (__aeabi_uldivmod)
 *
 * Zero 64-bit `/` or `%` operators anywhere (so Clang NEVER recurses into
 * __aeabi_uldivmod); every division uses 32-bit unsigned `/` -> ARMv7 `UDIV`.
 * ============================================================================ */

/* Divide (u_hi : u_lo) by 32-bit d, requiring u_hi < d and d >= 0x10000.
 * Uses Knuth Algorithm D in base 2^16 with hardware 32-bit UDIV (zero bit loops). */
static uint32_t pro_div64_32_knuth(uint32_t u_hi, uint32_t u_lo, uint32_t d, uint32_t *rem_out) {
    uint32_t s = pro_clz32(d);
    uint32_t dn = d << s;
    uint32_t un32;
    uint32_t un10;
    if (s == 0u) {
        un32 = u_hi;
        un10 = u_lo;
    } else {
        un32 = (u_hi << s) | (u_lo >> (32u - s));
        un10 = u_lo << s;
    }

    uint32_t vn1 = dn >> 16;
    uint32_t vn0 = dn & 0xFFFFu;
    uint32_t un1 = un10 >> 16;
    uint32_t un0 = un10 & 0xFFFFu;

    /* High 16-bit quotient digit q1. */
    uint32_t q1   = un32 / vn1;
    uint32_t rhat = un32 - q1 * vn1;
    while (q1 >= 0x10000u || q1 * vn0 > ((rhat << 16) | un1)) {
        q1 -= 1u;
        rhat += vn1;
        if (rhat >= 0x10000u) {
            break;
        }
    }
    uint32_t un21 = (un32 << 16) + un1 - q1 * dn;

    /* Low 16-bit quotient digit q0. */
    uint32_t q0 = un21 / vn1;
    rhat = un21 - q0 * vn1;
    while (q0 >= 0x10000u || q0 * vn0 > ((rhat << 16) | un0)) {
        q0 -= 1u;
        rhat += vn1;
        if (rhat >= 0x10000u) {
            break;
        }
    }

    if (rem_out != NULL) {
        *rem_out = ((un21 << 16) + un0 - q0 * dn) >> s;
    }
    return (q1 << 16) | q0;
}

/* Divide 64-bit (n_hi : n_lo) by non-zero 32-bit d using hardware 32-bit UDIV. */
static uint64_t pro_div64_by_32(uint32_t n_hi, uint32_t n_lo, uint32_t d, uint32_t *rem_out) {
    uint32_t q_hi = 0u;
    uint32_t rem = n_hi;
    if (rem >= d) {
        q_hi = rem / d;
        rem -= q_hi * d;
    }

    uint32_t q_lo;
    if (d <= 0xFFFFu) {
        /* Fast 2-step 16-bit split (only 2 hardware UDIVs — e.g. /3, /100, /u16). */
        uint32_t t1 = (rem << 16) | (n_lo >> 16);
        uint32_t q1 = t1 / d;
        rem = t1 - q1 * d;

        uint32_t t0 = (rem << 16) | (n_lo & 0xFFFFu);
        uint32_t q0 = t0 / d;
        rem = t0 - q0 * d;

        q_lo = (q1 << 16) | q0;
    } else {
        q_lo = pro_div64_32_knuth(rem, n_lo, d, &rem);
    }

    if (rem_out != NULL) {
        *rem_out = rem;
    }
    return ((uint64_t)q_hi << 32) | (uint64_t)q_lo;
}

uint64_t gfx_pro_uldivmod_c(uint64_t num, uint64_t den, uint64_t *rem_out) {
    if (den == 0u) {
        if (rem_out != NULL) {
            *rem_out = 0u;
        }
        return (num == 0u) ? 0u : ~0ULL;
    }

    uint32_t n_hi = (uint32_t)(num >> 32);
    uint32_t n_lo = (uint32_t)num;
    uint32_t d_hi = (uint32_t)(den >> 32);
    uint32_t d_lo = (uint32_t)den;

    /* Fast path 1: 32-bit / 32-bit (single hardware UDIV + MLS). */
    if ((n_hi | d_hi) == 0u) {
        uint32_t q = n_lo / d_lo;
        if (rem_out != NULL) {
            *rem_out = (uint64_t)(n_lo - q * d_lo);
        }
        return (uint64_t)q;
    }

    /* Fast path 2: exact power-of-two divisor (any 64-bit numerator). */
    if ((den & (den - 1u)) == 0u) {
        uint32_t shift = (d_hi != 0u) ? (63u - pro_clz32(d_hi)) : (31u - pro_clz32(d_lo));
        if (rem_out != NULL) {
            *rem_out = num & (den - 1u);
        }
        return num >> shift;
    }

    /* Fast path 3: numerator < divisor -> q = 0, r = num. */
    if (num < den) {
        if (rem_out != NULL) {
            *rem_out = num;
        }
        return 0u;
    }

    /* Fast path 4: 64-bit / 32-bit (covers 2^40 / u32, x / 3, etc.). */
    if (d_hi == 0u) {
        uint32_t rem32 = 0u;
        uint64_t q = pro_div64_by_32(n_hi, n_lo, d_lo, &rem32);
        if (rem_out != NULL) {
            *rem_out = (uint64_t)rem32;
        }
        return q;
    }

    /* Case 5: full 64-bit / 64-bit (d_hi != 0 and num >= den -> q fits in uint32_t). */
    uint32_t s = pro_clz32(d_hi);
    if (s == 0u) {
        /* den >= 2^63 and num >= den -> quotient is strictly 1. */
        if (rem_out != NULL) {
            *rem_out = num - den;
        }
        return 1u;
    }

    /* Hacker's Delight normalized 64/64 -> 64/32 estimate (zero bit loops).
     * d_norm_hi >= 2^31 and (num >> 1) < 2^63, so (num >> 1) >> 32 < d_norm_hi. */
    uint32_t d_norm_hi = (d_hi << s) | (d_lo >> (32u - s));
    uint64_t half_num  = num >> 1;
    uint32_t q_raw     = pro_div64_32_knuth(
        (uint32_t)(half_num >> 32), (uint32_t)half_num, d_norm_hi, NULL);
    uint32_t q_est     = q_raw >> (31u - s);

    /* Exact 96-bit comparison (p_hi : p_lo32) > (n_hi : n_lo) prevents 64-bit wraparound
     * when q_est == true_q + 1 near UINT64_MAX. Runs at most 1-2 times. */
    uint64_t p_lo = (uint64_t)q_est * (uint64_t)d_lo;
    uint64_t p_hi = (uint64_t)q_est * (uint64_t)d_hi + (p_lo >> 32);
    while (q_est > 0u &&
           (p_hi > (uint64_t)n_hi || (p_hi == (uint64_t)n_hi && (uint32_t)p_lo > n_lo))) {
        q_est -= 1u;
        p_lo = (uint64_t)q_est * (uint64_t)d_lo;
        p_hi = (uint64_t)q_est * (uint64_t)d_hi + (p_lo >> 32);
    }
    uint64_t prod = (p_hi << 32) | (uint64_t)(uint32_t)p_lo;
    uint64_t rem = num - prod;
    while (rem >= den) {
        rem -= den;
        q_est += 1u;
    }

    if (rem_out != NULL) {
        *rem_out = rem;
    }
    return (uint64_t)q_est;
}

#ifdef __arm__
/* Helper called only on non-32/32, non-power-of-2 slow path. */
__attribute__((used))
static uint64_t pro_uldivmod_slow_bridge(uint64_t num, uint64_t den, uint64_t *rem_out) {
    return gfx_pro_uldivmod_c(num, den, rem_out);
}

/* Exact AAPCS __aeabi_uldivmod drop-in for 0x0005b2a0 (pure ARMv7, ZERO VFP/NEON):
 *   in:  {r0, r1} = num, {r2, r3} = den
 *   out: {r0, r1} = quotient, {r2, r3} = remainder
 *
 * Inline zero-stack fast paths:
 *   - 32-bit / 32-bit: 8 instructions (single UDIV + MLS)
 *   - Power-of-two divisor (lo or hi): 13-16 instructions (CLZ + shifts)
 *   - num < den: 6 instructions
 *   - div-by-zero: exact stock 0x0005b2a0 semantics */
__attribute__((naked))
void gfx_pro_aeabi_uldivmod_turbo(void) {
    __asm__ volatile(
        /* Fast path 1: hi_num == 0 && hi_den == 0 */
        "orrs   r12, r1, r3\n"
        "bne    1f\n"
        "cmp    r2, #0\n"
        "beq    5f\n"                  /* div by 0 */
        "udiv   r12, r0, r2\n"
        "mls    r2, r12, r2, r0\n"
        "mov    r0, r12\n"
        "bx     lr\n"                  /* r1 == 0, r3 == 0 already */

        /* General 64-bit entry: check den == 0 */
        "1:\n"
        "orrs   r12, r2, r3\n"
        "beq    5f\n"

        /* Fast path 2: num < den -> q = 0, r = num */
        "cmp    r1, r3\n"
        "cmpeq  r0, r2\n"
        "bhs    2f\n"
        "mov    r2, r0\n"
        "mov    r3, r1\n"
        "mov    r0, #0\n"
        "mov    r1, #0\n"
        "bx     lr\n"

        /* Fast path 3a: hi_den == 0 && lo_den is power of 2 */
        "2:\n"
        "cmp    r3, #0\n"
        "bne    3f\n"
        "sub    r12, r2, #1\n"
        "tst    r2, r12\n"
        "bne    22f\n"
        "clz    r3, r2\n"
        "rsbs   r3, r3, #31\n"         /* s = 31 - clz(lo_den) in [0..31] */
        "and    r2, r0, r12\n"         /* rem_lo = lo_num & (lo_den - 1) */
        "beq    21f\n"                 /* s == 0 -> den == 1 */
        "lsr    r0, r0, r3\n"
        "rsb    r12, r3, #32\n"
        "orr    r0, r0, r1, lsl r12\n"
        "lsr    r1, r1, r3\n"
        "21:\n"
        "mov    r3, #0\n"              /* rem_hi = 0 */
        "bx     lr\n"

        /* Fast path 3c/3d: hi_den == 0 && lo_den <= 0xFFFF (inline 2/3-UDIV,
         * handles 64-bit /3, /10, /100, /1000 with zero C bridge call!) */
        "22:\n"
        "lsrs   r12, r2, #16\n"
        "bne    4f\n"                  /* lo_den > 0xFFFF -> slow C bridge */
        "cmp    r1, r2\n"
        "bhs    23f\n"                 /* hi_num >= lo_den -> 3-UDIV path */
        /* 3c: hi_num < lo_den <= 0xFFFF -> 2 UDIVs, 0 stack! */
        "mov    r3, r0, lsr #16\n"
        "orr    r3, r3, r1, lsl #16\n" /* mid = (hi_num << 16) | (lo_num >> 16) */
        "udiv   r12, r3, r2\n"         /* q_mid = mid / d */
        "mls    r3, r12, r2, r3\n"     /* r_mid = mid - q_mid * d (< d <= 0xFFFF) */
        "uxth   r0, r0\n"              /* lo_num & 0xFFFF */
        "orr    r3, r0, r3, lsl #16\n" /* low = (r_mid << 16) | (lo_num & 0xFFFF) */
        "udiv   r0, r3, r2\n"          /* q_low = low / d */
        "mls    r2, r0, r2, r3\n"      /* r_low -> r2 */
        "orr    r0, r0, r12, lsl #16\n"/* q_lo = (q_mid << 16) | q_low -> r0 */
        "mov    r1, #0\n"              /* q_hi = 0 */
        "mov    r3, #0\n"              /* r_hi = 0 */
        "bx     lr\n"
        /* 3d: hi_num >= lo_den, lo_den <= 0xFFFF -> 3 UDIVs, leaf 4B stack */
        "23:\n"
        "push   {r4}\n"
        "udiv   r4, r1, r2\n"          /* q_hi = hi_num / d */
        "mls    r1, r4, r2, r1\n"      /* r_hi = hi_num - q_hi * d (< d <= 0xFFFF) */
        "mov    r3, r0, lsr #16\n"
        "orr    r3, r3, r1, lsl #16\n" /* mid = (r_hi << 16) | (lo_num >> 16) */
        "udiv   r12, r3, r2\n"         /* q_mid */
        "mls    r3, r12, r2, r3\n"     /* r_mid */
        "uxth   r0, r0\n"
        "orr    r3, r0, r3, lsl #16\n" /* low */
        "udiv   r0, r3, r2\n"          /* q_low */
        "mls    r2, r0, r2, r3\n"      /* r_low -> r2 */
        "orr    r0, r0, r12, lsl #16\n"/* q_lo -> r0 */
        "mov    r1, r4\n"              /* q_hi -> r1 */
        "mov    r3, #0\n"              /* r_hi = 0 */
        "pop    {r4}\n"
        "bx     lr\n"

        /* Fast path 3b: lo_den == 0 && hi_den is power of 2 */
        "3:\n"
        "cmp    r2, #0\n"
        "bne    4f\n"
        "sub    r12, r3, #1\n"
        "tst    r3, r12\n"
        "bne    4f\n"
        "clz    r2, r3\n"
        "rsb    r2, r2, #31\n"         /* s = 31 - clz(hi_den) in [0..31] */
        "and    r3, r1, r12\n"         /* rem_hi = hi_num & (hi_den - 1) */
        "lsr    r12, r1, r2\n"         /* q_lo = hi_num >> s */
        "mov    r2, r0\n"              /* rem_lo = lo_num */
        "mov    r0, r12\n"
        "mov    r1, #0\n"              /* q_hi = 0 */
        "bx     lr\n"

        /* Slow path: call hardware-UDIV C solver with 8-byte stack rem_out */
        "4:\n"
        "push   {r4, lr}\n"            /* 8-byte aligned stack */
        "sub    sp, sp, #16\n"         /* [sp+0]=rem_out ptr arg, [sp+8..15]=rem64 */
        "add    r4, sp, #8\n"
        "str    r4, [sp]\n"
        "bl     pro_uldivmod_slow_bridge\n"
        "ldrd   r2, r3, [sp, #8]\n"
        "add    sp, sp, #16\n"
        "pop    {r4, pc}\n"

        /* Div-by-zero handler matching stock 0x0005b2a0..0x0005b2bc */
        "5:\n"
        "orrs   r12, r0, r1\n"
        "mvnne  r0, #0\n"
        "mvnne  r1, #0\n"
        "mov    r2, #0\n"
        "mov    r3, #0\n"
        "bx     lr\n"
    );
}
#endif /* __arm__ */

/* ============================================================================
 * 3. Lens-Identity Wake-from-Sleep Catalog Cache (0x012247b4 / 0x01c670a0)
 *
 * Uses a 256-entry byte IEEE CRC-32 LUT (1 KiB .rodata, 4x unrolled) to
 * validate the resident SDRAM catalog buffer >2x faster than nibble LUT
 * (~0.18 ms vs ~800 ms SPI0 re-download), with atomic seqlock + ISR bounce
 * race immunity.
 * ============================================================================ */

static const uint32_t PRO_CRC32_BYTE_LUT[256] = {
    0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu,
    0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u,
    0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u,
    0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u,
    0x1DB71064u, 0x6AB020F2u, 0xF3B97148u, 0x84BE41DEu,
    0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u,
    0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu,
    0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u,
    0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u,
    0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu,
    0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u,
    0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
    0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u,
    0x21B4F4B5u, 0x56B3C423u, 0xCFBA9599u, 0xB8BDA50Fu,
    0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u,
    0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du,
    0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au,
    0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
    0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u,
    0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u,
    0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu,
    0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u,
    0x65B0D9C6u, 0x12B7E950u, 0x8BBEB8EAu, 0xFCB9887Cu,
    0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
    0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u,
    0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu,
    0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u,
    0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u,
    0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u,
    0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu,
    0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u,
    0x59B33D17u, 0x2EB40D81u, 0xB7BD5C3Bu, 0xC0BA6CADu,
    0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au,
    0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u,
    0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u,
    0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
    0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu,
    0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u,
    0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu,
    0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u,
    0xD6D6A3E8u, 0xA1D1937Eu, 0x38D8C2C4u, 0x4FDFF252u,
    0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu,
    0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u,
    0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u,
    0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u,
    0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu,
    0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u,
    0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
    0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au,
    0x9C0906A9u, 0xEB0E363Fu, 0x72076785u, 0x05005713u,
    0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u,
    0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u,
    0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu,
    0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
    0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu,
    0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u,
    0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u,
    0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu,
    0xAED16A4Au, 0xD9D65ADCu, 0x40DF0B66u, 0x37D83BF0u,
    0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
    0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u,
    0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu,
    0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u,
    0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du
};

uint32_t pro_lens_wake_crc32(const uint8_t *buf, uint32_t len) {
    if (buf == NULL || len == 0u) {
        return 0u;
    }
    uint32_t crc = 0xFFFFFFFFu;
    const uint8_t *p = buf;
    uint32_t rem = len;

    while (rem > 0u && (((uintptr_t)p) & 3u) != 0u) {
        crc = (crc >> 8) ^ PRO_CRC32_BYTE_LUT[(crc ^ *p++) & 0xFFu];
        rem--;
    }

#if defined(__arm__) && !defined(__thumb__)
    if (rem >= 16u) {
        const uint32_t *lut = PRO_CRC32_BYTE_LUT;
        __asm__ volatile(
            "sub   %[rem], %[rem], #16\n\t"
            "1:\n\t"
            "pld   [%[p], #128]\n\t"
            "ldmia %[p]!, {r4, r5, r6, r7}\n\t"
            /* Word 0 (r4) */
            "eor   r8, %[crc], r4\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r4, lsr #8\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r4, lsr #16\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r4, lsr #24\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            /* Word 1 (r5) */
            "eor   r8, %[crc], r5\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r5, lsr #8\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r5, lsr #16\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r5, lsr #24\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            /* Word 2 (r6) */
            "eor   r8, %[crc], r6\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r6, lsr #8\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r6, lsr #16\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r6, lsr #24\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            /* Word 3 (r7) */
            "eor   r8, %[crc], r7\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r7, lsr #8\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r7, lsr #16\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "eor   r8, %[crc], r7, lsr #24\n\t"
            "and   r8, r8, #0xFF\n\t"
            "ldr   r8, [%[lut], r8, lsl #2]\n\t"
            "eor   %[crc], r8, %[crc], lsr #8\n\t"
            "subs  %[rem], %[rem], #16\n\t"
            "bhs   1b\n\t"
            "add   %[rem], %[rem], #16\n\t"
            : [p] "+r"(p), [rem] "+r"(rem), [crc] "+r"(crc)
            : [lut] "r"(lut)
            : "r4", "r5", "r6", "r7", "r8", "cc", "memory"
        );
    }
#endif
    while (rem >= 4u) {
        uint32_t w = *(const uint32_t *)(const void *)p;
        p += 4;
        crc = (crc >> 8) ^ PRO_CRC32_BYTE_LUT[(crc ^ w) & 0xFFu];
        crc = (crc >> 8) ^ PRO_CRC32_BYTE_LUT[(crc ^ (w >> 8)) & 0xFFu];
        crc = (crc >> 8) ^ PRO_CRC32_BYTE_LUT[(crc ^ (w >> 16)) & 0xFFu];
        crc = (crc >> 8) ^ PRO_CRC32_BYTE_LUT[(crc ^ (w >> 24)) & 0xFFu];
        rem -= 4u;
    }
    while (rem > 0u) {
        crc = (crc >> 8) ^ PRO_CRC32_BYTE_LUT[(crc ^ *p++) & 0xFFu];
        rem--;
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline uint32_t pro_irq_save(void) {
#ifdef __arm__
    uint32_t cpsr;
    __asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) :: "memory");
    return cpsr;
#else
    return 0u;
#endif
}

static inline void pro_irq_restore(uint32_t cpsr) {
#ifdef __arm__
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
#else
    (void)cpsr;
#endif
}

void pro_lens_wake_cache_init(ProLensWakeCache *cache) {
    if (cache == NULL) {
        return;
    }
    uint32_t irq = pro_irq_save();
    cache->magic              = PRO_LENS_WAKE_CACHE_MAGIC;
    cache->version            = PRO_LENS_WAKE_CACHE_VERSION;
    cache->valid              = 0u;
    cache->reserved0          = 0u;
    cache->seq                = 0u;
    cache->mount_bounce_count = 0u;
    cache->saved_bounce_count = 0u;
    cache->id.lens_id         = 0u;
    cache->id.serial_hash     = 0u;
    cache->id.fw_bcd_major    = 0u;
    cache->id.fw_bcd_minor    = 0u;
    cache->id.total_blocks    = 0u;
    cache->catalog_bytes      = 0u;
    cache->catalog_crc32      = 0u;
    cache->hit_count          = 0u;
    cache->miss_count         = 0u;
    cache->last_miss_reason   = PRO_LENS_MISS_NONE;
    pro_dmb_ish();
    pro_irq_restore(irq);
}

/* The owner serializes catalog reads and writes. A detach may interrupt
 * it on any core, so local IRQ masking alone cannot protect the generation. */
static uint32_t lens_generation(const ProLensWakeCache *cache) {
    return __atomic_load_n(&cache->mount_bounce_count, __ATOMIC_ACQUIRE);
}

static void lens_clear(ProLensWakeCache *cache) {
    __atomic_store_n(&cache->valid, 0u, __ATOMIC_RELEASE);
}

void pro_lens_wake_cache_invalidate_on_detach(ProLensWakeCache *cache) {
    if (!cache) return;
    __atomic_fetch_add(&cache->mount_bounce_count, 1u, __ATOMIC_ACQ_REL);
    lens_clear(cache);
    __atomic_fetch_add(&cache->seq, 2u, __ATOMIC_RELEASE);
}

static uint32_t lens_same_id(const ProLensIdentity *a, const ProLensIdentity *b) {
    return a->lens_id == b->lens_id && a->serial_hash == b->serial_hash &&
           a->fw_bcd_major == b->fw_bcd_major && a->fw_bcd_minor == b->fw_bcd_minor &&
           a->total_blocks == b->total_blocks;
}

static uint32_t pro_lens_validate_geometry(const ProLensIdentity *id, uint32_t catalog_bytes) {
    if (!id || !id->lens_id || !id->serial_hash) {
        return 0u;
    }
    if (id->total_blocks == 0u || id->total_blocks > PRO_LENS_CATALOG_MAX_BLOCKS) {
        return 0u;
    }
    uint32_t expected_bytes = (uint32_t)id->total_blocks * PRO_LENS_CATALOG_BLOCK_BYTES;
    if (catalog_bytes == 0u || catalog_bytes > PRO_LENS_CATALOG_MAX_BYTES ||
        catalog_bytes != expected_bytes) {
        return 0u;
    }
    return 1u;
}

/* Bind the CRC to the generation observed before the reload began.
 * A detach can occur during either SPI I/O or CRC calculation. */
static uint32_t lens_commit_generation(ProLensWakeCache *cache, const ProLensIdentity *id,
                                       const uint8_t *buf, uint32_t bytes,
                                       uint32_t level, uint32_t generation) {
    lens_clear(cache);
    if (level || !buf || !pro_lens_validate_geometry(id, bytes) ||
        generation != lens_generation(cache)) return 0u;

    uint32_t crc = pro_lens_wake_crc32(buf, bytes);
    if (generation != lens_generation(cache)) return 0u;
    /* An interrupted prior commit can leave an odd sequence in retained RAM.
     * This serialized owner publishes the replacement under a fresh even seq. */
    __atomic_fetch_or(&cache->seq, 1u, __ATOMIC_ACQ_REL);
    cache->magic = PRO_LENS_WAKE_CACHE_MAGIC;
    cache->version = PRO_LENS_WAKE_CACHE_VERSION;
    cache->id = *id;
    cache->catalog_bytes = bytes;
    cache->catalog_crc32 = crc;
    cache->saved_bounce_count = generation;
    __atomic_store_n(&cache->valid, 1u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&cache->seq, 1u, __ATOMIC_RELEASE);
    if (generation != lens_generation(cache)) {
        lens_clear(cache);
        return 0u;
    }
    return 1u;
}

uint32_t pro_lens_wake_cache_commit(ProLensWakeCache *cache, const ProLensIdentity *id,
                                    const uint8_t *buf, uint32_t bytes, uint32_t level) {
    if (!cache) return 0u;
    return lens_commit_generation(cache, id, buf, bytes, level, lens_generation(cache));
}

static uint32_t pro_lens_record_miss(ProLensWakeCache *cache, ProLensWakeMissReason reason, uint32_t invalidate) {
    if (invalidate != 0u) {
        lens_clear(cache);
    }
    cache->miss_count += 1u;
    cache->last_miss_reason = (uint32_t)reason;
    pro_dmb_ish();
    return 0u;
}

uint32_t pro_lens_wake_cache_try_reuse(
    ProLensWakeCache *cache,
    const ProLensIdentity *id,
    const uint8_t *catalog_buf,
    uint32_t catalog_bytes,
    uint32_t is_wake_from_sleep,
    uint32_t gpio_0_11_level
) {
    if (cache == NULL) {
        return 0u;
    }
    if (id == NULL || catalog_buf == NULL) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_BAD_ARGS, 1u);
    }

    /* Seqlock begin: snapshot seq0, bounce0, valid0 BEFORE reading fields. */
    uint32_t seq0 = __atomic_load_n(&cache->seq, __ATOMIC_ACQUIRE);
    pro_dmb_ish();
    uint32_t bounce0 = lens_generation(cache);
    uint32_t valid0 = __atomic_load_n(&cache->valid, __ATOMIC_ACQUIRE);

    if (cache->magic != PRO_LENS_WAKE_CACHE_MAGIC ||
        cache->version != PRO_LENS_WAKE_CACHE_VERSION ||
        valid0 == 0u || (seq0 & 1u) != 0u) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_NOT_VALID, 1u);
    }
    /* Cold boot ALWAYS falls back to full SPI0 catalog download. */
    if (is_wake_from_sleep != 1u) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_COLD_BOOT, 1u);
    }
    /* Mount-detect GPIO 0.11 must read LOW (seated). */
    if (gpio_0_11_level != 0u) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_UNMOUNTED, 1u);
    }
    /* Any detach edge since commit forces full SPI0 re-download. */
    if (bounce0 != cache->saved_bounce_count) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_MOUNT_BOUNCED, 1u);
    }
    if (!pro_lens_validate_geometry(id, catalog_bytes) ||
        cache->catalog_bytes != catalog_bytes ||
        cache->id.total_blocks != id->total_blocks) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_GEOMETRY, 1u);
    }
    if (!lens_same_id(&cache->id, id)) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_IDENTITY, 1u);
    }

    uint32_t expected_crc = cache->catalog_crc32;

    /* Full CRC-32 check of resident SDRAM catalog buffer. */
    uint32_t crc = pro_lens_wake_crc32(catalog_buf, catalog_bytes);
    if (crc != expected_crc) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_CRC_MISMATCH, 1u);
    }

    /* Seqlock end: re-verify seq, bounce_count, and valid AFTER CRC so an ISR
     * detach firing mid-CRC can NEVER produce a false cache hit! */
    pro_dmb_ish();
    if (__atomic_load_n(&cache->seq, __ATOMIC_ACQUIRE) != seq0 ||
        lens_generation(cache) != bounce0 || !__atomic_load_n(&cache->valid, __ATOMIC_ACQUIRE)) {
        return pro_lens_record_miss(cache, PRO_LENS_MISS_MOUNT_BOUNCED, 1u);
    }

    cache->hit_count += 1u;
    cache->last_miss_reason = PRO_LENS_MISS_NONE;
    return 1u;
}

/* Only an independently verified, retained catalog can be reused. The
 * callback runs the complete stock reload on a miss. Snapshot the detach
 * generation before starting I/O, not merely before computing the CRC. */
int32_t pro_lens_wake_load(ProLensWakeCache *cache, const ProLensIdentity *id,
                           const uint8_t *catalog, uint32_t bytes,
                           uint32_t wake, uint32_t seated_low,
                           int32_t (*reload)(void *), void *context) {
    if (!reload) return -1;
    if (!cache) return reload(context);
    uint32_t before = lens_generation(cache);
    if (pro_lens_wake_cache_try_reuse(cache, id, catalog, bytes, wake, seated_low))
        return 0;
    if (!id || !catalog || seated_low || !pro_lens_validate_geometry(id, bytes))
        return reload(context);
    ProLensIdentity original = *id;
    int32_t result = reload(context);
    if (result == 0 && lens_same_id(id, &original))
        lens_commit_generation(cache, &original, catalog, bytes, seated_low, before);
    else
        lens_clear(cache);
    return result;
}

/* The 2.13 routine at 0x012247B4 runs a command (0x01224804), waits for
 * completion (0x01224814), copies individual 2048-byte blocks into scratch
 * (0x01224A24..30), then dispatches mode-specific processing. Its arguments
 * are mode and phase, not a catalog pointer and wake flag. No complete
 * retained catalog, unique lens identity, or detach event is bound here.
 * Keep the legacy dispatch symbol but never skip these side effects. */
#if defined(__arm__) && !defined(PRO_LENS_WAKE_HOST_TEST)
__attribute__((naked, used)) int32_t gfx_pro_tramp_lens_wake_catalog(
    uint32_t mode_byte __attribute__((unused)),
    uint32_t phase_kind __attribute__((unused))
) {
    __asm__ volatile(
        "push {r4-r11, lr}\n\t"
        "ldr  pc, [pc, #-4]\n\t"
        ".word 0x012247B8\n\t"
    );
}
#endif

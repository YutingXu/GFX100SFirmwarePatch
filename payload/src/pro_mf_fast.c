/* SPDX-License-Identifier: GPL-2.0-only
 * Row loops of the multi-frame modes, two samples per word with the ARMv6
 * halfword instructions. No NEON, no VFP, no memory of their own. */
#include "pro_mf_fast.h"

#if defined(__arm__)
/* Eight words at a time. W does two words: in r4, r5 or r6, r7, with r8 to r10 and r12 free. */
#define ROW(W, ...) \
    __asm__ volatile("1: pld [%0, #256]\n\t" \
                     "ldm %0, {r4-r7}\n\t" W("r4", "r5") W("r6", "r7") "stmia %0!, {r4-r7}\n\t" \
                     "ldm %0, {r4-r7}\n\t" W("r4", "r5") W("r6", "r7") "stmia %0!, {r4-r7}\n\t" \
                     "cmp %0, %1\n\tbne 1b" \
                     : "+&r"(raw) : "r"(raw + n / 2u), __VA_ARGS__ \
                     : "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r12", "cc", "memory")

/* Each result is min(v, r), because r is v or more for every v up to ob. */
#define LEAST(v, w) "uqsub16 r8, " v ", r8\n\tuqsub16 r9, " w ", r9\n\tsub " v ", " v ", r8\n\tsub " w ", " w ", r9\n\t"
/* Halving k times gives (v + (2^k - 1) * ob + 2^(k-1)) >> k. Only the last step carries the rounding one. */
#define FIRST(v, w, c)  "uhadd16 r8, " v ", " c "\n\tuhadd16 r9, " w ", " c "\n\t"
#define AGAIN(c)        "uhadd16 r8, r8, " c "\n\tuhadd16 r9, r9, " c "\n\t"
#define HALF(v, w)      FIRST(v, w, "%3") LEAST(v, w)
#define QUARTER(v, w)   FIRST(v, w, "%2") AGAIN("%3") LEAST(v, w)
#define EIGHTH(v, w)    FIRST(v, w, "%2") AGAIN("%2") AGAIN("%3") LEAST(v, w)
/* Signed samples, one offset for the sign, the rounding and the black level. The result is the top half. */
#define PRODUCTS(v, w) \
    "smlabb r10, r8, %2, %3\n\tsmlatb r8, r8, %2, %3\n\tsmlabb r12, r9, %2, %3\n\tsmlatb r9, r9, %2, %3\n\t" \
    "pkhtb r8, r8, r10, asr #16\n\tpkhtb r9, r9, r12, asr #16\n\t"
#define DARKER(v, w) "eor r8, " v ", %4\n\teor r9, " w ", %4\n\t" PRODUCTS(v, w) LEAST(v, w)
/* From one half up, take away the part that is missing: 32768 - gain fits then. */
#define LIGHTER(v, w) \
    "uqsub16 r8, " v ", %5\n\tuqsub16 r9, " w ", %5\n\teor r8, r8, %4\n\teor r9, r9, %4\n\t" PRODUCTS(v, w) \
    "sub " v ", " v ", r8\n\tsub " w ", " w ", r9\n\t"

void pro_mf_gnd_row(uint32_t *raw, uint32_t n, uint32_t ob, uint32_t gain) {
    const uint32_t o = ob * 0x10001u, up = o + 0x10001u, sign = 0x80008000u;
    if (gain == 16384u) ROW(HALF, "r"(o), "r"(up));
    else if (gain == 8192u) ROW(QUARTER, "r"(o), "r"(up));
    else if (gain == 4096u) ROW(EIGHTH, "r"(o), "r"(up));
    else if (gain < 16384u) ROW(DARKER, "r"(2u * gain), "r"(65536u * gain + 2u * ob * (32768u - gain) + 32768u), "r"(sign));
    else ROW(LIGHTER, "r"(65536u - 2u * gain), "r"(65536u * (32768u - gain) + 32767u), "r"(sign), "r"(o));
}
#else
void pro_mf_gnd_row(uint32_t *raw, uint32_t n, uint32_t ob, uint32_t gain) {
    uint16_t *p = (uint16_t *)raw;
    for (uint32_t i = 0; i < n; ++i) if (p[i] > ob) p[i] = (uint16_t)(ob + (((p[i] - ob) * gain + 16384u) >> 15));
}
#endif

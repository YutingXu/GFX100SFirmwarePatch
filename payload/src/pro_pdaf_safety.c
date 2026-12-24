/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro Firmware Suite — Core 3 PDAF Curve Safety Guard
 *
 * Freestanding ARMv7 Cortex-A7 (`-mcpu=cortex-a7 -mfpu=vfpv4-d16
 * -mfloat-abi=softfp -Os -Wall -Wextra -Werror`):
 *   - 0 NEON instructions, 0 D16..D31 / Q8..Q15 registers
 *   - 0 libc calls, 0 *UND*, 0 64-bit EABI division helpers
 *   - 0-byte shift to `.pro_shared_state` (counters live in normal `.bss`)
 */

#include "pro_pdaf_safety.h"

volatile uint32_t g_pro_pdaf_guard_rejects;
volatile uint32_t g_pro_pdaf_guard_last_r0;
volatile uint32_t g_pro_pdaf_guard_last_r1;
volatile uint32_t g_pro_pdaf_guard_last_r2;

static inline void pdaf_record_reject(uint32_t r0_cfg,
                                      uint32_t r1_samples,
                                      uint32_t r2_count) {
    g_pro_pdaf_guard_last_r0 = r0_cfg;
    g_pro_pdaf_guard_last_r1 = r1_samples;
    g_pro_pdaf_guard_last_r2 = r2_count;
    __atomic_fetch_add(&g_pro_pdaf_guard_rejects, 1u, __ATOMIC_RELAXED);
}

static inline uint32_t pdaf_span_in_sdram(uint32_t addr, uint64_t len) {
    if (addr < PRO_PDAF_SDRAM_LO || addr >= PRO_PDAF_SDRAM_HI) {
        return 0u;
    }
    return ((uint64_t)addr + len <= (uint64_t)PRO_PDAF_SDRAM_HI) ? 1u : 0u;
}

uint32_t gfx_pro_pdaf_curve_check_mode(uint8_t  mode,
                                       uint32_t r0_cfg,
                                       uint32_t r1_samples,
                                       uint32_t r2_count,
                                       uint32_t r3_out) {
    if (pdaf_span_in_sdram(r0_cfg, 1ull) == 0u) {
        pdaf_record_reject(r0_cfg, r1_samples, r2_count);
        return 1u;
    }
    if ((r1_samples & 3u) != 0u || r2_count > PRO_PDAF_MAX_COUNT) {
        pdaf_record_reject(r0_cfg, r1_samples, r2_count);
        return 1u;
    }
    if (mode == 1u) {
        /*
         * Branch 1 (`0x025466A4..0x02546738`): `r3 = r2 >> 1`, walks up to
         * `r1 + r3 * 8 + 4` (inclusive) due to stock +4 off-by-one at
         * `0x025466B4` (`lr = r1 + r3 * 4`, missing `-4`). Also loads
         * `r1[r3]` (`0x02546784`) and `r1[2*r3]` (`0x0254719C`).
         */
        uint64_t span = ((uint64_t)(r2_count >> 1) * 8ull) + 8ull;
        if (pdaf_span_in_sdram(r1_samples, span) == 0u) {
            pdaf_record_reject(r0_cfg, r1_samples, r2_count);
            return 1u;
        }
    } else {
        /*
         * Branch 0 (`0x02546540..0x025465E4`): argmin walks `r2` words and
         * references up to `r1 + (r2 + 4) * 4` on boundary indices.
         */
        uint64_t span = ((uint64_t)r2_count * 4ull) + 16ull;
        if (pdaf_span_in_sdram(r1_samples, span) == 0u) {
            pdaf_record_reject(r0_cfg, r1_samples, r2_count);
            return 1u;
        }
    }
    if ((r3_out & 3u) != 0u ||
        pdaf_span_in_sdram(r3_out, (uint64_t)PRO_PDAF_OUT_SPAN_BYTES) == 0u) {
        pdaf_record_reject(r0_cfg, r1_samples, r2_count);
        return 1u;
    }
    return 0u;
}

uint32_t gfx_pro_pdaf_curve_check(uint32_t r0_cfg,
                                  uint32_t r1_samples,
                                  uint32_t r2_count,
                                  uint32_t r3_out) {
    uint8_t mode;

    /* Validate `r0_cfg` before reading `ldrb r3, [r0]` (matching `0x02546528`). */
    if (pdaf_span_in_sdram(r0_cfg, 1ull) == 0u) {
        pdaf_record_reject(r0_cfg, r1_samples, r2_count);
        return 1u;
    }
    mode = *(const volatile uint8_t *)(uintptr_t)r0_cfg;
    return gfx_pro_pdaf_curve_check_mode(mode, r0_cfg, r1_samples, r2_count, r3_out);
}

#if defined(__arm__)
/*
 * Stock 2.13 advances r4 by 0x198 bytes per row (0x0254A874). The scan
 * takes a word count in r5 and looks one sample ahead at 0x0254A818.
 * Skip an invalid row via the stock next-row path, without consuming
 * neighboring data or changing the producer's count. On valid input replay
 * the displaced CMP for the following BLS. r12 and lr are both live.
 */
__attribute__((naked)) void gfx_pro_tramp_pdaf_row_guard(void) {
    __asm__ volatile(
        "cmp   r5, #102\n"
        "ldrhi pc, 1f\n"
        "cmp   r5, #1\n"
        "ldr   pc, 2f\n"
        "1: .word 0x0254a874\n"
        "2: .word 0x0254a8b8\n"
    );
}

/*
 * Hook @ 0x0254650C (`exp_orig = 0xE92D4FF0`, `push {r4-r11, lr}`).
 * Both stock callers (`0x02548CD0`, `0x025490B8`) ignore `r0` and do not keep
 * live values in `r12` across the `bl`, so `aapcs_sym_order` is safe.
 */
__attribute__((naked)) void gfx_pro_tramp_pdaf_curve_guard(void) {
    __asm__ volatile(
        "push  {r0-r3, r12, lr}\n"  /* 24 B: preserves 8-byte SP alignment */
        "bl    gfx_pro_pdaf_curve_check\n"
        "cmp   r0, #0\n"
        "pop   {r0-r3, r12, lr}\n"  /* preserves NZCV flags */
        "beq   1f\n"
        "mov   r0, #0\n"
        "bx    lr\n"
        "1:\n"
        ".word 0xe92d4ff0\n"        /* push {r4-r11, lr} @ 0x0254650C */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x02546510\n"        /* resume @ 0x02546510 */
    );
}
#else
void gfx_pro_tramp_pdaf_curve_guard(void) {}
void gfx_pro_tramp_pdaf_row_guard(void) {}
#endif

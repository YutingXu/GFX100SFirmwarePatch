/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro Firmware Suite — Core 3 PDAF Curve Safety Guard
 *
 * Defensive prologue guard hook for stock `0x0254650C` (`paf_sub0` / `paf_sub1`
 * curve analysis, sole callers `0x02548CD0` and `0x025490B8` in `0x02548AB4`).
 *
 * Context (`#600`, `#614`, `#615`):
 *   - Real silicon `DABT CORE=3 PC=0x025466FC DFAR=0xF8000000 DFSR=0x00001008`
 *     (`ldr r2, [r7, #4]!`) occurred in the `mode == 1` reduction loop of
 *     `0x0254650C`.
 *   - Stock `0x02548A84..0x02548A8C` writes `[obj + 0x1CF4]` (`count`) without
 *     clamping (unlike `[obj + 0x1CF0] <= 0x2D9` at `0x02548A64..0x02548A7C`),
 *     and `0x025466B4` has a +4 byte off-by-one (`lr = r1 + (count >> 1) * 4`).
 *   - Real-silicon `TTBR0` maps `0x00100000..0x7FFFFFFF` as RAM and leaves
 *     `0x80000000..0xEFFFFFFF` unmapped (`FAULT`), so validating BOTH the
 *     pointer ranges (`r0`, `r1`, `r3`) and `r2 <= 0x2D9` stops both wild
 *     pointers and unclamped sample counts before any dereference.
 *
 * All state lives in normal `.bss` (0-byte shift to `.pro_shared_state`).
 */

#ifndef GFX100S_PRO_PDAF_SAFETY_H
#define GFX100S_PRO_PDAF_SAFETY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PRO_PDAF_CURVE_FN_ADDR   0x0254650Cu
#define PRO_PDAF_CURVE_EXP_ORIG  0xE92D4FF0u /* push {r4-r11, lr} */
#define PRO_PDAF_CURVE_RESUME    0x02546510u /* add r11, sp, #32 */

#define PRO_PDAF_SDRAM_LO        0x00100000u
#define PRO_PDAF_SDRAM_HI        0x80000000u /* TTBR0 unmapped hole starts here */
#define PRO_PDAF_MAX_COUNT       0x000002D9u /* 729 — matches stock +0x1CF0 clamp */
#define PRO_PDAF_OUT_SPAN_BYTES  20u         /* [r10, #0x00..#0x13] @ 0x025471A4..CC */

/* Diagnostic counters in normal `.bss` (0-byte shift to `.pro_shared_state`). */
extern volatile uint32_t g_pro_pdaf_guard_rejects;
extern volatile uint32_t g_pro_pdaf_guard_last_r0;
extern volatile uint32_t g_pro_pdaf_guard_last_r1;
extern volatile uint32_t g_pro_pdaf_guard_last_r2;

/*
 * Pure validation helper (callable on host unit tests without dereferencing
 * simulated target addresses). Returns 0 if safe to enter `0x02546510`, or 1 if
 * rejected (and increments `g_pro_pdaf_guard_rejects`).
 */
uint32_t gfx_pro_pdaf_curve_check_mode(uint8_t  mode,
                                       uint32_t r0_cfg,
                                       uint32_t r1_samples,
                                       uint32_t r2_count,
                                       uint32_t r3_out);

/*
 * Target prologue validator called by `gfx_pro_tramp_pdaf_curve_guard`.
 * Validates `r0_cfg`, reads `mode = *(const volatile uint8_t *)r0_cfg`
 * (matching `0x02546528: ldrb r3, [r0]`), and delegates to
 * `gfx_pro_pdaf_curve_check_mode()`.
 */
uint32_t gfx_pro_pdaf_curve_check(uint32_t r0_cfg,
                                  uint32_t r1_samples,
                                  uint32_t r2_count,
                                  uint32_t r3_out);

/*
 * AAPCS-safe entry trampoline for `aapcs_sym_order` hooking `0x0254650C`
 * (`exp_orig = 0xE92D4FF0`, branch hook, `is_bl = False`).
 */
void gfx_pro_tramp_pdaf_curve_guard(void);

/* Independent 2.13 row scan. Its 0x198-byte stride holds 102 words. */
void gfx_pro_tramp_pdaf_row_guard(void);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_PDAF_SAFETY_H */

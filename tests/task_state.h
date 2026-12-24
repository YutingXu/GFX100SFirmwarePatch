/* SPDX-License-Identifier: GPL-2.0-only */
/* The processor state of a stock task. Stock sets both mask bits at boot (0x18C) and clears only 0x9F in the state
 * of a new task (0x400A4), so every task runs with 0x53. GFX_TASK_CPSR=0x13 gives the second case.
 * The emulator starts in its reset state 0x1D3. The first start of a guest replaces it, later ones keep their state. */
#ifndef GFX_TASK_STATE_H
#define GFX_TASK_STATE_H
#include <stdlib.h>
#include <unicorn/unicorn.h>
static inline uint32_t task_cpsr(void) {
    const char *s = getenv("GFX_TASK_CPSR");
    return s ? (uint32_t)strtoul(s, NULL, 0) : 0x53u;
}
/* For a test that notes the state before its first start. */
static inline uc_err task_enter(uc_engine *uc) {
    uint32_t v = 0;
    uc_err e = uc_reg_read(uc, UC_ARM_REG_CPSR, &v);
    if (!e && (v & 0x1ffu) == 0x1d3u) {
        v = (v & ~0x1ffu) | task_cpsr();
        e = uc_reg_write(uc, UC_ARM_REG_CPSR, &v);
    }
    return e;
}
static inline uc_err task_start(uc_engine *uc, uint64_t begin, uint64_t until, uint64_t timeout, size_t count) {
    uc_err e = task_enter(uc);
    return e ? e : uc_emu_start(uc, begin, until, timeout, count);
}
#define uc_emu_start task_start
#endif

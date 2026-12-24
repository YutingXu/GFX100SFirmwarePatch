/* SPDX-License-Identifier: GPL-2.0-only
 * One place for time limits.
 *
 * Stock's counter at 0x0005C104 goes up every 10 ms. Its delay 0x012B60A4 waits
 * ceil(ms / 10) + 1 of those steps, so "1 ms" is 10 to 20 ms. Never count delays
 * to measure time. Take a limit, then pause until it is over:
 *
 *     ProLimit limit = pro_limit(2000u);
 *     while (!done && !pro_limit_over(&limit)) pro_pause();
 *     if (!done) give_up();       test once more: our own task may have been the late one
 *
 * A limit lasts at least the given time and at most 10 ms longer, plus one pause.
 * Tasks only: an interrupt must not pause. For an exact time use stock's timer
 * 0x01296C04 (2.5 ms steps), as pro_shoot_gate.c does. */
#ifndef PRO_TIME_H
#define PRO_TIME_H
#include <stdint.h>

#define PRO_STEP_MS 10u

#if defined(__arm__) && !defined(PRO_HOST_TEST)
static inline uint32_t pro_steps(void) { return *(const volatile uint32_t *)0x0005C104u; }
/* The shortest pause stock has: 10 to 20 ms. */
static inline void pro_pause(void) { (void)((int32_t (*)(uint32_t))0x012B60A4u)(1u); }
#else
uint32_t pro_steps(void);
void pro_pause(void);
#endif

typedef struct { uint32_t start, steps; } ProLimit;

static inline ProLimit pro_limit(uint32_t ms) {
    ProLimit l = { pro_steps(), ms / PRO_STEP_MS + (ms % PRO_STEP_MS != 0u) };
    return l;
}

/* Correct across a wrap of the counter. */
static inline uint32_t pro_limit_over(const ProLimit *l) { return pro_steps() - l->start > l->steps; }

#endif

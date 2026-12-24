/* SPDX-License-Identifier: GPL-2.0-only
 * A clip's decoder that does not answer, GFX100S 2.13. See docs/PLAY_DECODER.md.
 *
 * Playback hands the header of a clip to the video unit and waits for the answer without a limit. If none comes,
 * the screen stays empty and even the power switch does nothing. Both functions here run in the task of stock's
 * driver, which owns the unit and always answers the player. They act for a decoder only: the recorder's jobs
 * go through unchanged. Nothing is locked while they wait. */
#include "pro_play_decoder.h"

typedef uint32_t u32;
#define RD32(a) (*(volatile u32 *)(uintptr_t)(a))
#define FN(ret, addr, ...) ((ret (*)(__VA_ARGS__))(uintptr_t)(addr))
#define stock_wait    FN(int32_t, 0x01209494u, u32, u32, u32, u32 *, int32_t)
#define stock_sleep   FN(u32, 0x0120935Cu, u32)             /* in steps of 10 ms */
#define stock_end     FN(u32, 0x01207640u, void)            /* end the unit's job: 0 when it has ended */
#define stock_start   FN(u32, 0x01203148u, void)            /* reset the unit and set it up from the driver's copies */
#define stock_header  FN(u32, 0x012036D8u, void)            /* send the clip's header, also from a copy */
#define stock_answer  FN(void, 0x01202F40u, int32_t)        /* call the player back */

#define TICKS    RD32(0x0005C104u)  /* stock clock, 10 ms */
#define STATE    0x01878E34u        /* what the driver was asked last. 3: the header of a clip */
#define ASKED    0x01878E1Cu        /* 1: a request is waiting */
#define FRAME    0x01878E2Cu        /* 1: a picture goes first, this task looks at the answer later */
#define ANSWERED 0x01878E24u        /* 1: the unit has answered, and this task has not looked yet */
#define FAULT    0x01878E28u        /* what went wrong in the unit, 0 for nothing */
#define SETUP    0x01A3D20Cu        /* points to the setup. +0x194 is 1 for a decoder */
#define SESSION  0x01C7C008u        /* points to the job. +0: its number, +0x2C: answers still to come */
#define UNIT     0x01B08FD0u        /* points to the unit's registers */

enum { TIMEOUT = -50, ERROR = -9 };
enum { ANSWER = 100u, STEP = 1u, STEPS = 10u };          /* in steps of 10 ms */

ProPlayDecoder g_pro_play_decoder = {0x43444C50u, 0, 0, 0, 0, 0};

static u32 decoder(void) {
    u32 s = RD32(SETUP);
    return s && RD32(s + 0x194u) == 1u;
}

/* Stock looks 1,200 times without a pause and then has the clock switched off, job or not. Give the unit up to
 * 100 ms more, and reset it if that isn't enough. The clock is still on here. */
uint32_t gfx_pro_play_decoder_close(void) {
    u32 left = stock_end();
    if (!left || !decoder()) return left;
    ++g_pro_play_decoder.late_close;
    u32 unit = RD32(UNIT), job = unit + RD32(RD32(SESSION)) * 64u;
    for (u32 n = 0; n < STEPS; ++n) {
        stock_sleep(STEP);
        /* +0x20C is set until stock has asked the job to end. After that +0x218 falls to 0 at the end. */
        left = RD32(job + 0x20Cu) ? stock_end() : RD32(job + 0x218u);
        if (!left) return 0;
    }
    ++g_pro_play_decoder.reset_close;
    RD32(unit + 0x50u) = 1u;                                /* as in stock's own reset, 0x01207480 */
    for (u32 n = 0; n < STEPS && RD32(unit + 0x10u) != 0xffffu; ++n) stock_sleep(STEP);
    return left;
}

/* Below 0 when an answer came after all. */
static u32 owed(void) { return (int32_t)RD32(RD32(SESSION) + 0x2Cu) > 0; }
static u32 waiting(void) { return RD32(STATE) == 3u && !RD32(ASKED) && decoder() && owed(); }

/* The unit reported an error. Stock is about to tell the player (0x01202F9C), but leaves the count of answers as it is. */
static u32 failed(void) {
    int32_t f = (int32_t)RD32(FAULT);
    return RD32(ANSWERED) && !RD32(FRAME)
        && ((RD32(RD32(SESSION) + 0x1Cu) & 0x20000u) || f == -10 || (f >= -8 && f <= -4));
}

/* End the job and throw away an answer that is still on its way: it must not count for the next one.
 * Returns 0 if the player has asked for something else meanwhile. That comes first, and has an answer of its own. */
static u32 drop(void) {
    (void)gfx_pro_play_decoder_close();
    stock_sleep(STEP);                                   /* the receiving task runs meanwhile */
    RD32(FAULT) = 0;
    RD32(ANSWERED) = 0;
    return RD32(STATE) == 3u && !RD32(ASKED);
}

/* The driver's task sleeps here between requests. While the unit owes answers to a header, it gets a second for all of
 * them, then is started once more, and after another second the player gets stock's error answer. A header has two answers
 * and other things wake this task too, so the time runs from the request, not from the last wake-up. */
int32_t gfx_pro_play_decoder_wait(uint32_t id, uint32_t bits, uint32_t mode, uint32_t *got, int32_t ms) {
    static u32 since, starts;                               /* starts: 0 while no answer is owed, 3 after an error */
    ProPlayDecoder *const p = &g_pro_play_decoder;
    if (!waiting()) {
        if (starts == 2u && !owed()) ++p->again;
        starts = 0;
    }
    if (!waiting() || starts == 3u) return stock_wait(id, bits, mode, got, ms);
    if (!starts) { starts = 1; since = TICKS; }
    for (;;) {
        u32 used = TICKS - since;
        if (used < ANSWER) {
            int32_t r = stock_wait(id, bits, mode, got, (int32_t)((ANSWER - used) * 10u));
            if (r != TIMEOUT) {
                if (failed()) starts = 3;
                return r;
            }
        }
        if (starts == 2u) break;
        ++p->silent;
        if (!drop()) return stock_wait(id, bits, mode, got, ms);
        starts = 2;
        if (stock_start() || stock_header()) break;
        since = TICKS;
    }
    starts = 0;
    if (!drop()) return stock_wait(id, bits, mode, got, ms);
    ++p->gave_up;
    RD32(RD32(SESSION) + 0x2Cu) = 0;                        /* no answer is owed any more */
    stock_answer(ERROR);
    return stock_wait(id, bits, mode, got, ms);
}

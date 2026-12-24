/* SPDX-License-Identifier: GPL-2.0-only. See pro_capture.h. */
#include "pro_capture.h"
#include "pro_multiframe.h"
#include "pro_stack_series.h"
#include "pro_stk_modes.h"
#include "pro_sd_ready.h"
#include "pro_time.h"

ProCapture g_pro_cap;
#define C g_pro_cap

enum { SINGLE = 0, BRACKET = 5, NAME_AT = 0x5141, NAME_MOST = 30, PARTNER_MS = 20000, MEMORY_MS = 5000,
       CLASS = 0x1b, KIND = 0x21, PLANE = 8921 * STK_PITCH, OWNER = 12,
       ROWS_MAX = 448 };                                /* of 512 rows. Stock stands still for good when its table is full */

static uint32_t change(uint32_t from, uint32_t to) {
    return __atomic_compare_exchange_n(&C.state, &from, to, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
static uint32_t state(void) { return __atomic_load_n(&C.state, __ATOMIC_ACQUIRE); }
/* The caller has just taken the series out of its state, so nobody else writes here. */
static void end(uint32_t why) {
    C.why = why;
    __atomic_store_n(&C.open, why && !C.broken && !C.packed && C.count && C.taken >= C.count, __ATOMIC_RELEASE);
    __atomic_add_fetch(&C.ended, 1u, __ATOMIC_RELEASE);
}

/* ---- UI task ---- */

uint32_t pro_cap_start(uint32_t drive, uint32_t shutter_type, uint32_t quiet) {
    const uint32_t mode = pro_ser_mode(), option = pro_ser_option(mode);
    if (mode != PRO_SER_ND && mode != PRO_SER_TRAILS && mode != PRO_SER_PAIR) return 0;
    if (!option || drive != (mode == PRO_SER_PAIR ? BRACKET : SINGLE) || state() == PRO_CAP_MERGING) return 0;
    /* A photo from before is still on its way to the card. Its RAW must not count as the first of this series. */
    if (!quiet) { pro_cap_refuse(PRO_SER_SAY_BUSY); return 0; }
    __atomic_store_n(&C.state, PRO_CAP_IDLE, __ATOMIC_RELEASE);
    __atomic_store_n(&C.open, 0u, __ATOMIC_RELEASE);
    C.mode = mode;
    C.option = option;
    C.count = 1u << option;
    C.taken = C.first = C.number = C.packed = C.broken = C.frames = C.result = C.code = C.wrote = 0;
    C.name[0] = 0;
    C.halt = 0;
    if (mode != PRO_SER_PAIR && shutter_type != 1u) { end(PRO_CAP_NEEDS_ES); return 0; }
    if (g_pro_card_stuck) { end(PRO_SER_SAY_RESTART); return 0; }       /* no file of ours before a restart */
    C.shown = 1;
    __atomic_store_n(&C.state, PRO_CAP_TAKING, __ATOMIC_RELEASE);
    return mode == PRO_SER_PAIR ? 1u : C.count + 1u;
}
void pro_cap_refuse(uint32_t why) { C.why = why; __atomic_add_fetch(&C.ended, 1u, __ATOMIC_RELEASE); }
void pro_cap_shown(uint32_t frame) { C.shown = frame; }
void pro_cap_arm(void) { (void)change(PRO_CAP_TAKING, PRO_CAP_ARMED); }
static void finish(uint32_t why) {
    if (change(PRO_CAP_TAKING, PRO_CAP_IDLE) || change(PRO_CAP_ARMED, PRO_CAP_IDLE)) end(why);
}
void pro_cap_stop(uint32_t why) {
    __atomic_store_n(&C.halt, 1u, __ATOMIC_SEQ_CST);    /* first: the merge can begin right now */
    finish(why);
}
void pro_cap_quiet(void) {
    finish(C.mode == PRO_SER_PAIR && C.frames < 3u ? PRO_CAP_NEEDS_3 : !C.taken ? PRO_CAP_NEEDS_RAW : PRO_CAP_LOST);
}

/* ---- the originals ---- */

/* After stock's save. It leaves the name without its ending at +0x5141, with any letter for the card. */
void pro_cap_saved(const uint8_t *job, uint32_t part, uint32_t ok) {
    if (state() == PRO_CAP_IDLE || part != 2u || job[0x906] != 2u || job[0x935]) return;
    if (C.taken >= C.count) return;                     /* the third frame of a bracket, or later */
    char name[40];
    uint32_t n = 0, number = 0, same = 1;
    for (; n < NAME_MOST && job[NAME_AT + n]; ++n) name[n] = (char)job[NAME_AT + n];
    if (!ok || n < 13u || n == NAME_MOST) { C.broken = 1; return; }
    name[0] = job[0x4195] == 1u ? 'B' : 'A';            /* both cards, or RAW and JPEG apart: the RAF is on the first */
    for (uint32_t i = 0, unit = 1; i < 4u; ++i, unit *= 10u) {
        const uint32_t d = (uint32_t)(uint8_t)name[n - 1u - i] - '0';
        if (d > 9u) { C.broken = 1; return; }
        number += d * unit;
    }
    if (job[0xc87] == 1u || job[0xc87] == 2u) C.packed = 1;      /* lossless, lossy */
    if (!C.taken) {
        static const char tail[] = ".RAF";
        for (uint32_t i = 0; i < n; ++i) C.name[i] = name[i];
        for (uint32_t i = 0; i < 5u; ++i) C.name[n + i] = tail[i];
        C.first = C.number = number;
    } else {                                            /* one row of numbers in one folder */
        for (uint32_t i = 0; i < n - 4u; ++i) same &= name[i] == C.name[i];
        if (!same || C.name[n] != '.' || number != C.number + 1u) { C.broken = 1; return; }
        C.number = number;
    }
    __atomic_add_fetch(&C.taken, 1u, __ATOMIC_RELEASE);
}

/* ---- the extra photo ---- */

#if defined(__arm__) && !defined(PRO_HOST_TEST)
#define RD(a) (*(volatile const uint32_t *)(uintptr_t)(a))
#define stock_alloc  ((uint32_t (*)(const void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void *))0x02293644u)
#define stock_free   ((void (*)(const void *, uint32_t, uint32_t, uint32_t))0x0229263Cu)
#define stock_block  ((const uint32_t *(*)(const void *, uint32_t, uint32_t))0x02291B7Cu)
#define stock_map    ((int32_t (*)(uint32_t, uint64_t, uint32_t, uint32_t, uint32_t *, uint32_t *))0x02312F18u)
#define stock_unmap  ((int32_t (*)(uint32_t, uint32_t *))0x02313520u)
#define stock_empty_cache ((uint32_t (*)(void))0x02312128u)

/* What stock's mapper asks before it opens a window (0x02312F98 to 0x02312FD0, 0x02310D64). When the answer is no it reports a
 * system error, so ask first. Low memory needs no window. The length is a constant, 13 steps of 16 MB. */
static uint32_t can_map(uint64_t pa) {
    enum { STEP = 1u << 24, LENGTH = (PLANE + STEP - 1u) & ~(STEP - 1u) };
    const uint64_t last = pa + LENGTH - 1u;
    if (pa + PLANE - 1u <= 0x85ffffffu) return 1;
    return *(volatile const uint8_t *)(uintptr_t)0x034E1768u == 2u && !((uint32_t)pa & (STEP - 1u)) &&
           last <= 0x1ffffffffull && pa >> 30 == last >> 30;
}

/* Two RAW places: one gets the first original and the result, the other is for work. */
static uint32_t work(const uint8_t *job, const uint32_t *d, const uint32_t *stack, uint32_t lr) {
    const void *tag = job + 0x2c;
    uint32_t va[2] = { 0, 0 }, handle[2] = { 0, 0 }, taken = 0, open = 0, result = STK_NO_MEMORY;
    if (RD(0x039A6D3Cu) >= ROWS_MAX) return result;     /* as in pro_memory.c */
    /* Stock gives the memory of a saved photo back a little after the file is closed. */
    for (const ProLimit limit = pro_limit(MEMORY_MS); taken < 2u;) {
        if (stock_alloc(tag, CLASS, KIND + taken, 0, 1, 4, 0) == 1u) { ++taken; continue; }
        if (pro_ser_leaving()) { result = STK_STOPPED; break; }
        if (pro_limit_over(&limit)) break;
        pro_pause();
    }
    for (; taken == 2u && open < 2u; ++open) {
        const uint32_t *b = stock_block(tag, CLASS, KIND + open);
        if (!b || b[6] < PLANE) break;
        const uint64_t pa = (uint64_t)b[3] << 32 | b[2];
        if (!pa || !can_map(pa) || stock_map(OWNER, pa, PLANE, 0, &va[open], &handle[open]) || !handle[open] || !va[open]) break;
    }
    if (open == 2u) {
        uint16_t *plane = (uint16_t *)(uintptr_t)va[0];
        StkInfo info;
        result = pro_ser_capture(C.name, C.mode << 8 | C.option, 0, plane, (void *)(uintptr_t)va[1], PLANE, &info, &C.code);
        /* A bracket can start with the brighter photo. MERGE wants the darker one first. */
        if (result == STK_REFUSED && C.mode == PRO_SER_PAIR && (int32_t)C.code == PRO_STK_NOT_DARKEST)
            result = pro_ser_capture(C.name, C.mode << 8 | C.option, 1, plane, (void *)(uintptr_t)va[1], PLANE, &info, &C.code);
        if (result == STK_OK) {
            const uint32_t put = pro_mf_put(job, d, stack, lr, plane, 16u - info.bits, info.black, &C.wrote);
            if (put) result = 64u + put;
        }
        (void)stock_empty_cache();                      /* no line of ours may outlive the windows */
    }
    while (open) { --open; (void)stock_unmap(handle[open], &va[open]); }
    while (taken) { --taken; stock_free(tag, CLASS, KIND + taken, 0); }
    return result;
}

void pro_cap_frame(const uint8_t *job, const uint32_t *d, const uint32_t *stack, uint32_t lr) {
    const uint32_t now = state();
    if (now == PRO_CAP_IDLE || job[0x906] != 2u) return;
    const uint32_t frame = ++C.frames, pair = C.mode == PRO_SER_PAIR;
    if (pair ? frame != 3u : now != PRO_CAP_ARMED) return;
    if (!change(pair ? PRO_CAP_TAKING : PRO_CAP_ARMED, PRO_CAP_MERGING)) return;
    C.start = pro_steps();
    uint32_t result = pro_mf_put(job, d, stack, lr, 0, 0, 0, 0), why;
    if (result) result += 64u;
    else {
        /* The photos before this one can still be on their way to the card. Other tasks of stock do that. */
        pro_ser_watch();
        for (const ProLimit limit = pro_limit(PARTNER_MS); C.taken < C.count && !C.broken && !pro_limit_over(&limit);) {
            if (pro_ser_leaving()) break;
            pro_pause();
        }
        if (pro_ser_leaving()) result = STK_STOPPED;
        else if (C.packed) result = STK_COMPRESSED;
        else if (C.broken || C.taken != C.count) result = PRO_SER_NAME;
        else result = work(job, d, stack, lr);
    }
    C.stop = pro_steps();
    C.result = result;
    why = !result ? PRO_CAP_OK : result == STK_STOPPED ? PRO_CAP_STOPPED : result > 64u ? PRO_CAP_LOST :
          result == PRO_SER_NAME && !C.taken ? PRO_CAP_NEEDS_RAW : pro_ser_reason(result, C.mode, (int32_t)C.code);
    end(why);
    __atomic_store_n(&C.state, PRO_CAP_IDLE, __ATOMIC_RELEASE);
}
#endif

/* ---- Playback ---- */

uint32_t pro_cap_open(const volatile char *name, uint32_t mode, uint32_t option) {
    if (!__atomic_load_n(&C.open, __ATOMIC_ACQUIRE) || state() != PRO_CAP_IDLE || mode != C.mode || option != C.option) return 0;
    for (uint32_t i = 0; i < sizeof C.name; ++i) {
        if (name[i] != C.name[i]) return 0;
        if (!name[i]) return i != 0u;
    }
    return 0;
}
void pro_cap_merged(void) { __atomic_store_n(&C.open, 0u, __ATOMIC_RELEASE); }

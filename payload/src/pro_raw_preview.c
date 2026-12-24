/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_raw_preview.h"
#include "pro_native_menus.h"

typedef void (*Done)(uint32_t);
#define PLAYBACK_DONE 0x0432947Cu                           /* playback's own callback; USB has another */
#define JOB_OPEN      (*(volatile uint32_t *)0x02D83CB4u)   /* set by a develop, cleared by a save */
#define CLARITY       14u
#define FILE_TYPE     0u

static struct {
    uint8_t settings[36], quick[36];
    uint32_t source[11];
    void *result;
    Done done, cancelled;
    uint8_t pending, saving;                                /* preview lacks Clarity; save develops */
} s_raw;

#if defined(__arm__)
/* 0x02304968: develop the RAW already in memory, then call done(error). */
__attribute__((naked)) static void stock_develop(const uint8_t *settings, const uint32_t *source,
                                                 void *result, Done done) {
    __asm__ volatile(".word 0xE92D4FF0\n ldr pc, [pc, #-4]\n .word 0x0230496C\n");
}
/* 0x02304D5C: 1 encodes and stores the open job, 0 closes it. */
__attribute__((naked)) static void stock_finish(uint32_t save, Done done) {
    __asm__ volatile(".word 0xE92D4810\n ldr pc, [pc, #-4]\n .word 0x02304D60\n");
}
#else
extern void stock_develop(const uint8_t *, const uint32_t *, void *, Done);
extern void stock_finish(uint32_t, Done);
#endif

const uint8_t *pro_raw_preview_start(const uint8_t *settings, const uint32_t *source, void *result,
                                     Done done) {
    s_raw.pending = 0;
    if (!g_pro_menu_state.values[PRO_MENU_FAST_RAW_PREV] || (uint32_t)(uintptr_t)done != PLAYBACK_DONE ||
        !settings[CLARITY]) return settings;
    /* An HDR HIF leaves CLARITY out anyway (gfx_pro_hdr_still_convert), so one development will do. */
    if (g_pro_menu_state.values[PRO_MENU_HDR_HEIF] && settings[FILE_TYPE] == 6u) return settings;
    for (uint32_t i = 0; i < sizeof s_raw.settings; ++i) s_raw.quick[i] = s_raw.settings[i] = settings[i];
    for (uint32_t i = 0; i < 11u; ++i) s_raw.source[i] = source[i];
    s_raw.quick[CLARITY] = 0;
    s_raw.result = result;
    s_raw.pending = 1u;
    return s_raw.quick;
}

uint32_t pro_raw_preview_copy(const uint8_t *settings) {
    return settings == s_raw.quick ? 1u : settings == s_raw.settings ? 2u : 0u;
}

static void closed(uint32_t error) { (void)error; }

static void developed(uint32_t error) {
    Done cancelled = s_raw.cancelled;
    s_raw.saving = 0;
    s_raw.cancelled = 0;
    if (error) {                                            /* stock has already closed the job */
        JOB_OPEN = 0;
        (cancelled ? cancelled : s_raw.done)(cancelled ? 0 : error);
    } else if (cancelled) {
        stock_finish(0, cancelled);
    } else {
        stock_finish(1u, s_raw.done);
    }
}

/* Returns 1 when this call was taken over. */
uint32_t pro_raw_preview_finish(uint32_t save, Done done) {
    if (s_raw.saving) {                                     /* still developing: close when it ends */
        if (!save) s_raw.cancelled = done;
        return 1u;
    }
    if (!s_raw.pending) return 0;
    s_raw.pending = 0;
    if (save != 1u || !JOB_OPEN) return 0;
    s_raw.done = done;
    s_raw.saving = 1u;
    stock_finish(0, closed);
    stock_develop(s_raw.settings, s_raw.source, s_raw.result, developed);
    return 1u;
}

#if defined(__arm__)
__attribute__((naked)) void gfx_pro_tramp_raw_preview_start(void) {
    __asm__ volatile(
        "push {r1, r2, r3, lr}\n"
        "bl   pro_raw_preview_start\n"
        "pop  {r1, r2, r3, lr}\n"
        ".word 0xE92D4FF0\n"
        "ldr  pc, [pc, #-4]\n"
        ".word 0x0230496C\n");
}

__attribute__((naked)) void gfx_pro_tramp_raw_preview_finish(void) {
    __asm__ volatile(
        "push {r0, r1, r2, lr}\n"
        "bl   pro_raw_preview_finish\n"
        "cmp  r0, #0\n"
        "pop  {r0, r1, r2, lr}\n"
        "bxne lr\n"
        ".word 0xE92D4810\n"
        "ldr  pc, [pc, #-4]\n"
        ".word 0x02304D60\n");
}
#endif

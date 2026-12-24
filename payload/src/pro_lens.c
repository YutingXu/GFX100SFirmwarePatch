/* SPDX-License-Identifier: GPL-2.0-only
 * See pro_lens.h. */
#include "pro_lens.h"
#include "pro_native_menus.h"
#include "pro_picture.h"
#include "pro_card_load.h"

/* Photo record. */
enum { NO_NATIVE_LENS = 0x944, ADAPTER_ON = 0x5D68, DISTORTION = 0x5D69, COLOUR = 0x5D6A, LIGHT = 0x5D72 };

/* Stock builds an all-zero table outside these limits, so the parser refuses more. */
static const ProField k_fields[10] = {
    { "DISTORTION", 100 }, { "LIGHT", 5 },
    { "RED1", 9 }, { "BLUE1", 9 }, { "RED2", 9 }, { "BLUE2", 9 },
    { "RED3", 9 }, { "BLUE3", 9 }, { "RED4", 9 }, { "BLUE4", 9 },
};
static int8_t s_lens[2][10];                            /* the profile in use and the next */
static const int8_t *s_lens_now = s_lens[0];

/* For BACK in a list. */
void pro_lens_values(int8_t v[10], uint32_t set) {
    int8_t *next = s_lens[s_lens_now == s_lens[0]];
    for (uint32_t i = 0; i < 10u; ++i) if (set) next[i] = v[i]; else v[i] = s_lens_now[i];
    if (set) __atomic_store_n(&s_lens_now, next, __ATOMIC_RELEASE);
}

uint32_t pro_lens_select(uint32_t option) {
    char path[] = "LENSES\\LENS1.TXT";
    uint32_t n;
    if (!option) { pro_card_drop(PRO_CARD_LENS); return 1; }
    if (option > 3u) return 0;
    path[11] = (char)('0' + option);
    if (!pro_card_use(PRO_CARD_LENS, PRO_DGRP_BASE + PRO_MENU_ADAPTED_LENSES, option, path)) return 0;
    const char *text = pro_card_text(PRO_CARD_LENS, &n);
    int8_t *next = s_lens[s_lens_now == s_lens[0]];
    if (!pro_fields_parse(k_fields, 10, text, n, next)) { pro_card_bad(PRO_CARD_LENS); return 0; }
    __atomic_store_n(&s_lens_now, next, __ATOMIC_RELEASE);
    return 1;
}

/* Stock has just filled this photo's record from its own adapter setting. */
void pro_lens_frame(uint8_t *frame) {
    if (!g_pro_menu_state.values[PRO_MENU_ADAPTED_LENSES] || frame[NO_NATIVE_LENS] != 1u || frame[ADAPTER_ON])
        return;
    const int8_t *lens = __atomic_load_n(&s_lens_now, __ATOMIC_ACQUIRE);
    frame[ADAPTER_ON] = 1u;
    frame[DISTORTION] = lens[0] != 0;
    frame[LIGHT] = (uint8_t)lens[1];
    for (uint32_t i = 0; i < 8u; ++i) frame[COLOUR + i] = (uint8_t)lens[2u + i];
}

/* The six stock distortion presets are empty tables in the parameters we have, and an empty table
 * would ruin the photo. With a profile on, use its own curve. Otherwise fill only an empty table:
 * a photo may still be in the queue when the profile is turned off.
 *
 * table: u16[8], u32, then 31 radial steps in 16.16, evenly spaced in radius squared. Each says how
 * far out to read for a given output radius. The scale never passes 1, so it never reads outside
 * the picture. 100 is 5 percent at the corner. Positive corrects barrel, negative pincushion. */
void pro_lens_radial(uint32_t preset, uint32_t *table) {
    uint16_t *head = (uint16_t *)(void *)table;
    if (!preset || (table[5] && !g_pro_menu_state.values[PRO_MENU_ADAPTED_LENSES])) return;
    if (!head[0]) {
        head[0] = head[1] = 4096u;                          /* what every filled stock table has */
        head[6] = head[7] = 162u;
    }
    int32_t corner = __atomic_load_n(&s_lens_now, __ATOMIC_ACQUIRE)[0] * 33;                        /* 16.16 */
    int32_t centre = corner < 0 ? 65536 + corner : 65536;
    for (int32_t i = 0; i < 31; ++i) table[5 + i] = (uint32_t)(centre - corner * i / 32);
}

#if defined(__arm__)
/* 0x022D81CC: ldr r3, [r11, #-0x2c] loads the photo record after its last adapter field. */
__attribute__((naked)) void gfx_pro_tramp_lens_frame(void) {
    __asm__ volatile(
        "ldr  r0, [r11, #-0x2c]\n"
        "bl   pro_lens_frame\n"
        "ldr  r3, [r11, #-0x2c]\n"
        "ldr  pc, [pc, #-4]\n"
        ".word 0x022D81D0\n");
}

/* 0x021D05E4(preset, zone, zone, mode, table): run stock, then look at its result. */
__attribute__((naked)) void gfx_pro_tramp_lens_radial(void) {
    __asm__ volatile(
        "push {r0, lr}\n"
        "ldr  r12, [sp, #8]\n"
        "push {r12, lr}\n"                /* fifth argument, 8-byte aligned */
        "adr  lr, 1f\n"
        ".word 0xE92D4FF0\n"
        "ldr  pc, [pc, #-4]\n"
        ".word 0x021D05E8\n"
        "1:\n"
        "pop  {r1, r12}\n"
        "pop  {r0, lr}\n"
        "b    pro_lens_radial\n");
}
#endif

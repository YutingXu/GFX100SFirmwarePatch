/* SPDX-License-Identifier: GPL-2.0-only
 * Runs the stock sensor cleaning a second time after the owner starts one from
 * the menu. Cleaning at power on and power off stays stock. */
#include "pro_native_menus.h"
#include <stdint.h>
#if defined(__arm__)
#define NEXT_ID ((uint32_t (*)(uint32_t))0x0211F7C8u) /* the reply is only accepted with the newest id */
#define SEND ((uint32_t (*)(const uint32_t *))0x021F88E0u)
#define LAST_RESULT (*(volatile uint32_t *)0x01CC5DB8u)

static uint32_t again;

/* Replaces the call at 0x0209C180, which sends the cleaning the owner asked for. */
uint32_t gfx_pro_clean_first(const uint32_t *request) {
    uint32_t result = SEND(request);
    again = !result && gfx_pro_native_menus_get_val(PRO_MENU_SAFE_PWR_CLEAN) == 1u;
    return result;
}

/* First cleaning finished: nonzero when a second one is on its way. */
__attribute__((used)) uint32_t gfx_pro_clean_second(void) {
    if (!again) return 0;
    again = 0;
    if (gfx_pro_native_menus_get_val(PRO_MENU_SAFE_PWR_CLEAN) != 1u) return 0;
    uint32_t request[2] = {0x107u, NEXT_ID(0x010D0000u)};
    uint32_t result = SEND(request);
    LAST_RESULT = result;
    return !result;
}

/* Entry of the stock "cleaning finished" step at 0x0209C288. Its only caller,
 * 0x01F3ED10, holds the table entry in r9 and takes the next state from r9+2.
 * An entry that keeps the "cleaning" state lets the second reply arrive here too. */
__attribute__((naked)) void gfx_pro_tramp_clean_done(void) {
    __asm__ volatile(
        "push {r11, lr}\n"
        "bl gfx_pro_clean_second\n"
        "cmp r0, #0\n"
        "ldreq r12, 1f\n"
        "bxeq r12\n"              /* stock, after its first instruction */
        "ldr r9, 2f\n"            /* {2, -1}: the entry that starts cleaning */
        "mov r0, #2\n"            /* what the stock start step returns */
        "pop {r11, pc}\n"
        "1: .word 0x0209C28C\n"
        "2: .word 0x026BB444\n");
}
#endif

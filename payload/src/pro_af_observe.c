/* SPDX-License-Identifier: GPL-2.0-only
 * Optional 2.13 AF observations. Each site belongs to the same stock dispatch
 * task. One last-value record per site, with a wrapping odd/even sequence.
 * Read twice and reject changes, partial reads and unobserved slots.
 * Do not follow the cue message argument or the AF context pointer here.
 */
#include <stdint.h>

typedef struct {
    uint32_t seq, arg0, arg1, tick_400hz, tick_100hz;
    uint16_t history_index;
    uint8_t ui_status, lock_state;
    uint16_t state_26, state_29;
} ProAfObservation;
_Static_assert(sizeof(ProAfObservation) == 28, "AF observation layout");
volatile ProAfObservation g_pro_af_observe[3];

/* Called with the original args and r2 = private record. No conditional
 * instructions, flag changes, dynamic reads, locks, waits or MMIO. Both
 * clocks come from RAM. They can have different epochs. */
__attribute__((naked, used)) static void pro_af_stamp(void) {
    __asm__ volatile(
        "ldr r3, [r2]\n"
        "add r3, r3, #1\n"
        "str r3, [r2]\n"
        "dmb ishst\n"
        "ldr r4, =0x01c6607c\n"
        "ldr r4, [r4]\n"
        "ldr r5, =0x0005c104\n"
        "ldr r5, [r5]\n"
        "stmib r2, {r0,r1,r4,r5}\n"
        "ldr r4, =0x02ab3986\n"
        "ldrh r4, [r4]\n"
        "strh r4, [r2, #20]\n"
        "ldr r5, =0x01cc1cf5\n"
        "ldrb r4, [r5]\n"
        "strb r4, [r2, #22]\n"
        "ldrb r4, [r5, #0xab5]\n"
        "strb r4, [r2, #23]\n"
        "ldr r5, =0x032b985c\n"
        "ldrh r4, [r5]\n"
        "strh r4, [r2, #24]\n"
        "ldrh r4, [r5, #6]\n"
        "strh r4, [r2, #26]\n"
        "dmb ishst\n"
        "add r3, r3, #1\n"
        "str r3, [r2]\n"
        "bx lr\n");
}

/* A zero-clobber dispatch stub delivers the stock BL link and register file.
 * Restore the exact entry state, including the original LR, before the tail
 * jump. Stock alone handles conversion, decision, event and return values. */
#define AF_TAP(name, offset, target) \
    __attribute__((naked)) void name(void) { \
        __asm__ volatile( \
            "push {r2-r5, ip, lr}\n" \
            "ldr r2, =g_pro_af_observe+" #offset "\n" \
            "bl pro_af_stamp\n" \
            "pop {r2-r5, ip, lr}\n" \
            "ldr pc, =" #target "\n"); \
    }
AF_TAP(pro_af_result,   0, 0x02266af8)
AF_TAP(pro_af_convert, 28, 0x02259c9c)
AF_TAP(pro_af_cue,     56, 0x0225e11c)

/* SPDX-License-Identifier: GPL-2.0-only
 * GFX100S 2.13 recording planner. No changes to the order, readiness or
 * completion of lens, stabilization, shutter or sensor operations. */
#include "pro_shutter_release.h"
#include "pro_ab_slots.h"

/* Keep the retired rail state's shared footprint and the two permanent
 * dispatch indices. Neither legacy entry has a hook in a new image. */
_Static_assert(sizeof(ProShutterTrace) == 40, "A/B shared layout");
PRO_SHARED_STATE ProShutterTrace g_pro_shutter_trace;

void gfx_pro_shutter_rail_wait_5ms_hook(uint32_t us) {
    ((void (*)(uint32_t))0x0132a4c4u)(us);
}

void gfx_pro_shutter_rail_gpio_off_hook(uint32_t pin, uint32_t level) {
    ((void (*)(uint32_t, uint32_t))0x01327e54u)(pin, level);
}

#ifdef PRO_SHUTTER_TRACE
#include "pro_hil_bridge.h"
#define COUNT(field) __atomic_fetch_add(&g_pro_shutter_trace.field, 1u, __ATOMIC_RELAXED)

static uint32_t now_us(void) {
    return (uint32_t)gfx_pro_hil_hw_now_us();
}

static void publish(uint32_t *count) {
    __atomic_store_n(&g_pro_shutter_trace.magic, 0x31524853u, __ATOMIC_RELAXED); /* SHR1 */
    __atomic_fetch_add(count, 1u, __ATOMIC_RELEASE);
}

void gfx_pro_shutter_s2_observe(void) {
    g_pro_shutter_trace.s2_us = now_us();
    publish(&g_pro_shutter_trace.s2_count);
}

/* The only message sent at 0x022bab60 is Reccf_SvRecSingle (0x1158). */
uint32_t gfx_pro_shutter_request(void *message) {
    g_pro_shutter_trace.request_us = now_us();
    publish(&g_pro_shutter_trace.request_count);
    return ((uint32_t (*)(void *))0x022d56a4u)(message);
}

uint32_t gfx_pro_shutter_dispatch(uint32_t job) {
    uint32_t start = now_us();
    uint32_t result = ((uint32_t (*)(uint32_t))0x022d5394u)(job);
    g_pro_shutter_trace.dispatch_duration_us = now_us() - start;
    g_pro_shutter_trace.dispatch_us = start;
    publish(&g_pro_shutter_trace.dispatch_count);
    return result;
}
#else
#define COUNT(field) ((void)0)
#endif

/* 0x022d4ea4 compares a 12-byte snapshot with the job's 67 flags.
 * The original 0x023125e8 reloaded both words for every individual bit.
 * Bits 67..95 are padding and must never affect the planner's next step. */
uint32_t gfx_pro_shutter_flags_equal(const uint32_t *before, const uint32_t *after,
                                     uint32_t bits) {
    if (bits != 67u || !before || !after)
        return ((uint32_t (*)(const uint32_t *, const uint32_t *, uint32_t))
                0x023125e8u)(before, after, bits);
    COUNT(comparisons);
    return before[0] == after[0] && before[1] == after[1] &&
           ((before[2] ^ after[2]) & 7u) == 0u;
}

typedef struct {
    uint32_t action;
    const uint32_t *conditions;
    const uint32_t *dependencies;
} Rule;

typedef struct {
    uint32_t flag;
    const Rule *rules;
} Group;

#ifdef PRO_SHUTTER_INDEX
#include "shutter_index.generated.h"

/* 0x022d417c checks whether any active primary group already owns r4.
 * Resume at the stock cmp r6, #1. No condition evaluation in this loop. */
__attribute__((used, noinline))
static uint32_t primary_owns(uint32_t action, const uint32_t *flags) {
    return action < 241u && (flags[0] & primary_mask[action]) != 0u;
}

__attribute__((naked)) void gfx_pro_shutter_check_primary(void) {
    __asm__ volatile(
        "mov r0, r4\n"
        "ldr r1, [r11, #-64]\n"
        "bl primary_owns\n"
        "mov r6, r0\n"
        "movw ip, #0x414c\n"
        "movt ip, #0x022d\n"
        "bx ip\n");
}

/* 0x022d3ff4 builds the ordered dependency list twice, first for optional
 * groups (skipping the current one), then for the primary group. Each
 * action used to call 0x02312330 for every group, including disabled ones.
 * Test the same bits inline. Leave the condition evaluator, scratch list,
 * duplicate entries, capacity checks and final commit entirely stock. */
__attribute__((used, noinline))
static void merge_dependencies(uint32_t job, uint32_t action, uint32_t skip,
                               const uint32_t *flags) {
    const Group *groups = (const Group *)0x0273e010u;
    uint32_t (*matches)(uint32_t, const uint32_t *) =
        (uint32_t (*)(uint32_t, const uint32_t *))0x022d3ee0u;
    void (*append)(uint32_t) = (void (*)(uint32_t))0x022c2ef4u;
    COUNT(merges);
    /* The action is from the same validated table. Primary rules can
     * reference any stock action, including ones with no optional rules. */
    if (action >= 241u) return;
    for (uint32_t k = offsets[action]; k < offsets[action+1]; ++k) {
        uint32_t i = references[k][0], bit = groups[i].flag;
        if (i == skip || !(flags[bit >> 5] & (1u << (bit & 31u)))) continue;
        const Rule *r = &groups[i].rules[references[k][1]];
        if (matches(job, r->conditions) != 1u) continue;
        for (const uint32_t *p = r->dependencies; *p != UINT32_MAX; ++p)
            append(*p);
    }
}

/* In both loops r4 = action, fp-68 = job, fp-64 = flags. r10 is the
 * optional group index in the first and a primary rule pointer in the
 * second. The stock 104-byte frame remains 8-byte aligned. r0-r3, ip,
 * lr and flags are dead at each entry. Resume at the original BL to
 * 0x022d3fac, which checks the assembled list for the skip marker. */
__attribute__((naked)) void gfx_pro_shutter_merge_optional(void) {
    __asm__ volatile(
        "ldr r0, [r11, #-68]\n"
        "mov r1, r4\n"
        "mov r2, r10\n"
        "ldr r3, [r11, #-64]\n"
        "movw lr, #0x42e4\n"
        "movt lr, #0x022d\n"
        "b merge_dependencies\n");
}

__attribute__((naked)) void gfx_pro_shutter_merge_primary(void) {
    __asm__ volatile(
        "ldr r0, [r11, #-68]\n"
        "mov r1, r4\n"
        "mvn r2, #0\n"
        "ldr r3, [r11, #-64]\n"
        "movw lr, #0x4760\n"
        "movt lr, #0x022d\n"
        "b merge_dependencies\n");
}

#else
/* A source-only test link has no firmware tables. Replay the displaced
 * MOVW and return to the unmodified loop in each case. */
#define STOCK_LOOP(name, low, next) \
    __attribute__((naked)) void name(void) { \
        __asm__ volatile("movw r3, #" #low "\n" \
                         "movw ip, #" #next "\nmovt ip, #0x022d\nbx ip\n"); \
    }
STOCK_LOOP(gfx_pro_shutter_check_primary, 0xc330, 0x4180)
STOCK_LOOP(gfx_pro_shutter_merge_optional, 0xe010, 0x4218)
STOCK_LOOP(gfx_pro_shutter_merge_primary, 0xe010, 0x46bc)
#endif

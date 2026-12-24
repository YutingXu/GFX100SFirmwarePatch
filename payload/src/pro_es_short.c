/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_es_short.h"
#include "pro_native_menus.h"

#if defined(__arm__)
#define NO_NEON __attribute__((target("no-neon,no-d32")))
#else
#define NO_NEON
#endif

uint32_t g_pro_es_short;

/* The record as it is when 0x024E3A10 has the shutter and the exposure value. Bytes seen on a camera for ES: +0x198 = 1, +0x1B6 = 1. */
NO_NEON
uint32_t pro_es_short_fits(const uint8_t *seq) {
    const int32_t tv = (int16_t)(seq[0x1F8] | (uint32_t)seq[0x1F9] << 8);
    const uint32_t shutter = seq[0x198], size = seq[0x110];
    if (seq[0x10D] || seq[0x1A7] || seq[0x19D]) return 0u;          /* drive other than single, special sequences */
    if (seq[0x135] & 0x30u) return 0u;                              /* flags 0x1000, 0x2000 at +0x134: set-up and black frames */
    if ((shutter != 1u && shutter != 2u) || seq[0x1B6] != 1u || !(seq[0x25C] & 1u)) return 0u;
    if (size != 1u && size != 21u) return 0u;                       /* full sensor at 16 and 14 bit */
    return tv >= PRO_ES_TV_FIRST && tv <= PRO_ES_TV_LAST;
}

/* Stock's own question from 0x024E6828, asked again: does the lens report the aperture of this photo? 0x0135D508 and
 * 0x0135D518 give what the lens sent after its last movement, never what was ordered. Also no while an order is running. */
NO_NEON
uint32_t pro_es_short_lens(const uint8_t *seq) {
#ifdef __arm__
    const uint32_t want = seq[0x10F], limit = ((uint32_t (*)(void))PRO_ES_STOCK_AV_LIMIT)();
    const uint32_t have = ((uint32_t (*)(void))(want < limit ? PRO_ES_STOCK_AV : PRO_ES_STOCK_AV_RAW))();
    return have == want && *(const volatile uint8_t *)PRO_ES_AV_MOVING == 0u;
#else
    (void)seq; return 0u;
#endif
}

NO_NEON
void pro_es_short_first(uint32_t on, uint32_t which) {
#ifdef __arm__
    const uint32_t use = gfx_pro_native_menus_get_val(PRO_MENU_ES_SHORT) == 1u && pro_es_short_fits((const uint8_t *)PRO_ES_SEQ_A)
        && pro_es_short_lens((const uint8_t *)PRO_ES_SEQ_A);
    __atomic_store_n(&g_pro_es_short, use, __ATOMIC_RELEASE);
    ((void (*)(uint32_t, uint32_t))PRO_ES_STOCK_FIRST)(on, which);
#else
    (void)on; (void)which;
#endif
}

NO_NEON
void pro_es_short_read(uint32_t step) {
#ifdef __arm__
    ((void (*)(uint32_t))PRO_ES_STOCK_READ)(step);
#endif
    (void)step;
    __atomic_store_n(&g_pro_es_short, 0u, __ATOMIC_RELEASE);
}

/* A photo that was cancelled before its frame began leaves the mark set. The next series starts here. */
NO_NEON
uint32_t pro_es_short_begin(uint32_t a, uint32_t b) {
    __atomic_store_n(&g_pro_es_short, 0u, __ATOMIC_RELEASE);
#ifdef __arm__
    return ((uint32_t (*)(uint32_t, uint32_t))PRO_ES_STOCK_LAST)(a, b);
#else
    return a + b;
#endif
}

/* In place of uxth r0, r0. Only the length that was read is changed, and only stock's own full one. */
NO_NEON
static uint32_t lines_for(uint32_t lines, uint32_t brief) {
    lines &= 0xFFFFu;
    return lines == PRO_ES_FULL_LINES && __atomic_load_n(&g_pro_es_short, __ATOMIC_ACQUIRE) ? brief : lines;
}
NO_NEON uint32_t pro_es_short_16(uint32_t lines) { return lines_for(lines, PRO_ES_LINES_16); }
NO_NEON uint32_t pro_es_short_14(uint32_t lines) { return lines_for(lines, PRO_ES_LINES_14); }

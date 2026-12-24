/* SPDX-License-Identifier: GPL-2.0-only
 * Hands detector boxes to stock autofocus through the stock face list. */
#include "pro_af_target.h"
#include "pro_native_menus.h"

#define REG8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define stock_raw_to_list ((uint32_t (*)(uint8_t *, uint32_t, uint32_t))0x025AA684u)
enum { RAW_STRIDE = 436 };

uint8_t g_pro_af_target_owned;
uint32_t gfx_af_target_owned(void) { return g_pro_af_target_owned; }

/* ---- Raw entry for the stock list: 1/128 pixel, square box ---- */
static uint32_t size_code(uint32_t half) {         /* 10000 * log(half/2048) / log(1.26) */
    if (half <= 2048u) return 0;
    uint32_t e = 31u - (uint32_t)__builtin_clz(half), m = half << (15u - e), l = e - 11u;
    for (int i = 0; i < 10; ++i) {
        m = m*m >> 15;
        l = l << 1 | m >> 16;
        m >>= m >> 16;
    }
    return (l*29992u + 512u) >> 10;
}
static void put_raw(uint8_t *raw, unsigned i, const AfTarget *b) {
    uint32_t wide = REG8(0x03ADEDBCu) == 1u, w = (wide ? 640u : 408u)*128u, h = (wide ? 480u : 305u)*128u;
    uint32_t cx = (uint32_t)(2*b->x + b->w)*w/(2u*AF_TARGET_UNITS);
    uint32_t cy = (uint32_t)(2*b->y + b->h)*h/(2u*AF_TARGET_UNITS);
    uint32_t half = ((uint32_t)b->w*w + (uint32_t)b->h*h)/(4u*AF_TARGET_UNITS);
    const uint32_t room[4] = {cx, w - cx, cy, h - cy};
    for (unsigned k = 0; k < 4; ++k) if (half > room[k]) half = room[k];
    if (half < 12u*128u) half = 12u*128u;
    const uint16_t *table = (const uint16_t *)(uintptr_t)(0x02876374u + (wide ? 30u : 0u));
    uint32_t level = 0;
    for (uint32_t k = 1; k < 14; ++k)
        if (__builtin_abs((int32_t)table[k] - (int32_t)half) < __builtin_abs((int32_t)table[level] - (int32_t)half)) level = k;
    uint32_t code = size_code(half);
    if (half < 2048u) half = 2048u;                /* smallest size the stock list knows */
    if (!REG8(0x03ADEC32u)) half = table[level];
    uint8_t *p = raw + 4 + i*RAW_STRIDE;
    __builtin_memset(p, 0, RAW_STRIDE);
    p[0] = (uint8_t)level;
    *(uint32_t *)(void *)(p + 4) = 1000u;
    *(uint32_t *)(void *)(p + 8) = cx > half ? cx - half : 0u;
    *(uint16_t *)(void *)(p + 12) = (uint16_t)(cy > half ? cy - half : 0u);
    *(uint32_t *)(void *)(p + 16) = code;
}

static int usable(const AfTarget *b) {
    return b->x >= 0 && b->y >= 0 && b->w > 0 && b->h > 0 &&
           b->x + b->w <= AF_TARGET_UNITS && b->y + b->h <= AF_TARGET_UNITS;
}

/* Replaces bl 0x025AA684 at 0x025B4C20. */
__attribute__((used)) uint32_t gfx_subj_raw_to_list(uint8_t *raw, uint32_t a, uint32_t b) {
    AfTarget t[AF_TARGET_MAX];
    uint32_t mode = gfx_pro_native_menus_get_ai_subject_af();
    uint32_t n = gfx_af_target_find(mode > 5u ? 0u : mode, raw[0], t);
    if (n > AF_TARGET_MAX) n = AF_TARGET_STOCK;
    for (uint32_t i = 0; n != AF_TARGET_STOCK && i < n; ++i) if (!usable(t + i)) n = AF_TARGET_STOCK;
    g_pro_af_target_owned = n != AF_TARGET_STOCK;
    if (n != AF_TARGET_STOCK) {
        for (uint32_t i = 0; i < n; ++i) put_raw(raw, i, t + i);
        raw[0] = (uint8_t)n;
    }
    return stock_raw_to_list(raw, a, b);
}

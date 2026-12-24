/* SPDX-License-Identifier: GPL-2.0-only
 * Picture features built on the stock 2.13 image processor settings. docs/ISP.md.
 *
 *  0x0239BE34  AE: DR step -> exposure offset (1 EV = 100)
 *  0x024992D4, 0x024DD938  light meter: undo the lower sensor gain
 *  0x02314EEC  capture: AE result -> frame
 *  0x0218D9A8  builds every stage parameter for Live View, stills and RAW conversion
 *
 * DR800 keeps the stock DR400 exposure class and holds back one more stop. A
 * frame counts as DR800 only when its own AE result carries the 3 EV offset. */
#include "pro_picture.h"
#include "pro_card_load.h"
#include "pro_natcolor_convert.h"
#include "pro_native_menus.h"

#define INFO_REC        ((const volatile uint8_t *)(uintptr_t)0x01C97EB8u)
#define UI_KEYS         (*(const volatile uint32_t *)(uintptr_t)0x01CBF518u)
#define UI_KEY_MOVIE    0x04000000u
#define LIVE_CFG        0x02D6CD18u
#define ISO_800         20u     /* MODE_ISO: 20 = 800 .. 35 = 102400 */
#define ISO_102400      35u

enum { F_DR800 = 1u, F_AREA = 2u, F_STRONG = 4u, F_SKIN = 8u, F_TAGGED = 16u };
enum { KNOTS = 40, OUT_GAIN = 0x78, OUT_DETAIL = 0x1192 + 0x88 };

/* Extra gain for the third stop, (x+256)/256. Follows the step stock makes from
 * DR200 to DR400, shifted by one stop. */
static const uint8_t k_dr800[KNOTS] = {
    255,255,255,255,255,255,255,255,255,255,255,255,255,255,223,209,186,151,133,96,
    94,84,75,57,56,45,28,24,21,19,17,15,12,11,9,7,6,4,1,0
};
/* Steepest fall between neighbours in any of the 193 stock gain tables, /256.
 * Staying above it keeps brighter input brighter in the output. */
static const uint8_t k_fall[KNOTS - 1] = {
    204,196,226,223,225,233,205,231,231,216,221,229,215,222,230,209,221,231,210,222,
    230,212,211,231,194,207,221,218,226,231,228,235,236,217,226,231,229,234,235
};

static uint8_t menu_byte(const uint8_t *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }

uint32_t pro_picture_dr_ready(void) {
    return (uint32_t)(INFO_REC[0x78] - ISO_800) <= ISO_102400 - ISO_800 && !(UI_KEYS & UI_KEY_MOVIE);
}

static uint32_t dr800_on(void) {
#ifndef PRO_DR800
    return 0u;      /* A photo already tagged DR800 still converts as one. */
#endif
    return menu_byte(&g_pro_menu_state.pro_dr_mode) == PRO_DR_VAL_BASE && pro_picture_dr_ready();
}

int32_t pro_picture_dr_offset(uint32_t step, uint32_t prio, uint32_t prio_hh, int32_t stock) {
    /* This body has no DR800 entry (0xFF). Only our own tagged frames ask for it. */
    if (step == 3u && prio != 1u && prio_hh != 1u) return 300;
    if (step == 2u && stock == 200 && prio != 1u && prio_hh != 1u && dr800_on()) return 300;
    return stock;
}

/* The meter sums are multiplied by what the sensor gain was lowered. Stock stops at 2 EV, so a
 * DR800 picture read one stop too dark and automatic exposure added that stop again. */
uint32_t pro_picture_meter_gain(uint32_t param, int32_t offset) {
    uint32_t gain = ((uint32_t (*)(uint32_t))(uintptr_t)0x0129D578u)(param);
    return offset == 300 ? gain * 2u : gain;
}

/* code: 1..5 as stock counts, 3 = DR400 or our DR800. meter+8E is the offset of that picture. */
uint32_t pro_picture_meter_step(uint32_t code, const uint8_t *meter) {
    uint32_t step = code - 2u <= 3u ? code - 1u : 0u;
    return step == 2u && meter[0x8E] == (300u & 255u) && meter[0x8F] == 300u >> 8 ? 3u : step;
}

/* Stock has just stored code 3 (DR400). ae+1C is the offset it really used. */
void pro_picture_tag(uint8_t *frame, const uint8_t *ae) {
    if (!ae || ae[0x1E] != 3u || ae[0x1C] != (300u & 255u) || ae[0x1D] != 300u >> 8 ||
        frame[0xE1C] != 3u || frame[0x401D] != 3u) return;
    /* DR800 for the tone stage. The file keeps two DR400 labels: Exif 0x1403
     * comes from the menu setting frame+0x8E7, and RAF 0x9651 from frame+0xEE4,
     * where stock knows only DR100, DR200 and DR400. */
    frame[0xE1C] = 4u;
    frame[0x401D] = 4u;
}

/* Runs before the stage builders. They only know DR100..DR400. */
uint32_t pro_picture_pre(uint8_t *cfg) {
    uint32_t flags = 0;
    if (cfg[0x78] == 3u) {
        cfg[0x78] = 2u;
        flags = F_DR800 | F_TAGGED;
    } else if (cfg[0x78] == 2u && (uint32_t)(uintptr_t)cfg == LIVE_CFG && !cfg[0x79] && dr800_on()) {
        flags = F_DR800;
    }
    uint32_t area = menu_byte(&g_pro_menu_state.pro_drp_mode);
    if (area >= PRO_DRP_VAL_BASE && !cfg[0x79] && !pro_cfg_is_log(cfg))
        flags |= F_AREA | (area > PRO_DRP_VAL_BASE ? F_STRONG : 0u);
    if (menu_byte(&g_pro_menu_state.pro_skin_mode) && cfg[0x14E] && cfg[0x86] == 2u && cfg[0x25] == 1u)
        flags |= F_SKIN;
    return flags;
}

static void shape_gain(uint16_t *g, uint32_t step, uint32_t flags) {
    uint32_t next = g[KNOTS - 1];
    for (uint32_t k = KNOTS - 1; k-- > 0;) {
        uint32_t v = g[k];
        if (flags & F_DR800) v = (v * (256u + k_dr800[k]) + 128u) >> 8;
        if (flags & F_AREA) {
            /* Open shadows from three stops below middle grey, nothing from middle grey up.
             * Each DR step moves the same subject about three knots down. */
            uint32_t pos = k + 3u * step;
            uint32_t w = pos >= 20u ? 0u : pos <= 6u ? 14u : 20u - pos;
            v += v * w * (flags & F_STRONG ? 26u : 11u) >> 8;
        }
        uint32_t most = (next << 8) / k_fall[k];
        if (v > most) v = most;
        if (v > 16383u) v = 16383u;
        g[k] = (uint16_t)v;
        next = v;
    }
}

void pro_picture_post(uint8_t *out, uint8_t *cfg, uint32_t flags) {
    if (!flags) return;
    uint32_t step = flags & F_DR800 ? 3u : cfg[0x78];
    if (flags & F_TAGGED) cfg[0x78] = 3u;
    if ((flags & (F_DR800 | F_AREA)) && out[0x74])
        shape_gain((uint16_t *)(void *)(out + OUT_GAIN), step, flags);
    if (flags & F_SKIN) {
        /* Four detail bands, 128 = unchanged. Stock HARD uses 128, 96, 32, 32. */
        static const uint8_t k_band[4] = { 112, 56, 0, 0 };
        for (uint32_t b = 0; b < 4u; ++b) {
            int16_t *p = (int16_t *)(void *)(out + OUT_DETAIL + 0x18u * b + 4u);
            for (uint32_t i = 0; i < 5u; ++i) {
                p[2u * i] = 0;
                p[2u * i + 1u] = k_band[b];
            }
        }
    }
}

/* ---- Recipes: tone and warmth ------------------------------------------- */

static const ProRecipe k_builtin[2] = {
    /*  warmth tint shadow highlight contrast color */
    {  35,   4,  25, -30, -15,  -5 },   /* WARM SOFT */
    { -30,   0, -10,  10,  30,  10 },   /* COOL CRISP */
};
static ProRecipe s_card[2];                             /* the one in use and the next */
static const ProRecipe *s_card_now;

static uint32_t is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

/* Lines of NAME=VALUE, -100..100. '#' starts a comment. Any mistake rejects the file. */
uint32_t pro_fields_parse(const ProField *fields, uint32_t count, const char *s, uint32_t len, int8_t *v) {
    uint32_t i = 0, seen = 0;
    for (uint32_t f = 0; f < count; ++f) v[f] = 0;
    if (len >= 3u && (uint8_t)s[0] == 0xEFu && (uint8_t)s[1] == 0xBBu && (uint8_t)s[2] == 0xBFu) i = 3;
    while (i < len) {
        while (i < len && (is_space(s[i]) || s[i] == '\n')) ++i;
        if (i == len) break;
        if (s[i] != '#') {
            uint32_t f, n = 0;
            for (f = 0; f < count; ++f) {
                for (n = 0; fields[f].name[n] && i + n < len && upper(s[i + n]) == fields[f].name[n]; ++n) {}
                if (!fields[f].name[n]) break;
            }
            if (f == count || (seen >> f & 1u)) return 0;
            i += n;
            while (i < len && is_space(s[i])) ++i;
            if (i == len || s[i++] != '=') return 0;
            while (i < len && is_space(s[i])) ++i;
            uint32_t neg = 0, x = 0, digits = 0;
            if (i < len && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
            for (; i < len && s[i] >= '0' && s[i] <= '9' && digits < 4u; ++i, ++digits)
                x = x * 10u + (uint32_t)(s[i] - '0');
            if (!digits || x > fields[f].limit) return 0;
            while (i < len && is_space(s[i])) ++i;
            if (i < len && s[i] != '\n' && s[i] != '#') return 0;
            v[f] = (int8_t)(neg ? -(int32_t)x : (int32_t)x);
            seen |= 1u << f;
        }
        while (i < len && s[i] != '\n') ++i;
    }
    return seen;
}

uint32_t pro_recipe_parse(const char *s, uint32_t len, ProRecipe *out) {
    static const ProField fields[6] = {
        { "WARMTH", 100 }, { "TINT", 100 }, { "SHADOW", 100 },
        { "HIGHLIGHT", 100 }, { "CONTRAST", 100 }, { "COLOR", 100 },
    };
    int8_t v[6];
    if (!pro_fields_parse(fields, 6, s, len, v)) return 0;
    *out = (ProRecipe){ v[0], v[1], v[2], v[3], v[4], v[5] };
    return 1;
}

uint32_t pro_recipe_select(uint32_t option) {
    if (option != 3u) { pro_card_drop(PRO_CARD_RECIPE); return option < 3u; }
    if (!pro_card_use(PRO_CARD_RECIPE, PRO_DGRP_BASE + PRO_MENU_CUSTOM_RECIPES, option, "RECIPES\\RECIPE.TXT")) return 0;
    uint32_t n;
    const char *text = pro_card_text(PRO_CARD_RECIPE, &n);
    ProRecipe *next = &s_card[s_card_now == s_card];
    if (!pro_recipe_parse(text, n, next)) { pro_card_bad(PRO_CARD_RECIPE); return 0; }
    __atomic_store_n(&s_card_now, next, __ATOMIC_RELEASE);
    return 1;
}

static const ProRecipe *recipe(const uint8_t *cfg) {
    uint32_t v = menu_byte(&g_pro_menu_state.values[PRO_MENU_CUSTOM_RECIPES]);
    if (!v || !cfg || pro_cfg_is_log(cfg)) return 0;     /* Log and HLG stay stock. */
    if (v <= 2u) return &k_builtin[v - 1u];
    return v == 3u ? __atomic_load_n(&s_card_now, __ATOMIC_ACQUIRE) : 0;
}

/* Colour strength. Mixes each output with its own luma, so grey is unchanged. */
void pro_picture_ccm(uint8_t *out, const uint8_t *cfg) {
    const ProRecipe *r = recipe(cfg);
    if (!r || !out[0] || !r->color) return;
    int16_t *m = (int16_t *)(void *)(out + 2u);
    int32_t t[9], s = 256 + r->color;
    for (uint32_t c = 0; c < 3u; ++c) {
        int32_t luma = 77 * m[c] + 150 * m[3u + c] + 29 * m[6u + c];
        for (uint32_t row = 0; row < 3u; ++row) {
            int32_t v = (luma * (256 - s) + m[row * 3u + c] * 256 * s + 32768) >> 16;
            if (v < -4096 || v > 4095) return;
            t[row * 3u + c] = v;
        }
    }
    for (uint32_t i = 0; i < 9u; ++i) m[i] = (int16_t)t[i];
}

/* out: u16 r[31], g[31], b[31], 14 bit. Black and white stay fixed, so
 * warmth never tints clipped highlights. */
void pro_picture_tone(const uint8_t *cfg, uint8_t *out) {
    const ProRecipe *r = recipe(cfg);
    if (!r) return;
    const int32_t colour[3] = {
        r->warmth * 10 + r->tint * 4, r->tint * -8, r->warmth * -10 + r->tint * 4
    };
    const int32_t shadow = r->shadow * 13 - r->contrast * 11;
    const int32_t light = r->highlight * 13 + r->contrast * 11;
    for (uint32_t c = 0; c < 3u; ++c) {
        uint16_t *t = (uint16_t *)(void *)(out + c * 62u);
        int32_t floor = 0;
        for (uint32_t i = 0; i < 31u; ++i) {
            int32_t y = t[i];
            if (y > 16383) y = 16383;
            int32_t p = y * (16383 - y) >> 14;              /* 0..4095 */
            int32_t mid = p * 4;
            int32_t low = (p * (16383 - y) >> 14) * 27 / 4;
            int32_t high = (p * y >> 14) * 27 / 4;
            y += (colour[c] * mid + shadow * low + light * high) >> 14;
            if (y < floor) y = floor;
            if (y > 16383) y = 16383;
            t[i] = (uint16_t)y;
            floor = y;
        }
    }
}

#if defined(__arm__)
/* r0 = step, r1/r2 = D-range priority flags. Returns the offset in r0. */
__attribute__((naked)) void gfx_pro_tramp_dr_offset(void) {
    __asm__ volatile(
        "push {r0-r2, lr}\n"
        "adr  lr, 1f\n"
        ".word 0xE92D4800\n"
        "ldr  pc, [pc, #-4]\n"
        ".word 0x0239BE38\n"
        "1:\n"
        "mov  r3, r0\n"
        "pop  {r0-r2, lr}\n"
        "b    pro_picture_dr_offset\n");
}

/* Both stand in for a stock `bl`. r7 = offset of the metered picture, r4 = its record. */
__attribute__((naked)) void gfx_pro_tramp_meter_gain(void) {
    __asm__ volatile("mov r1, r7\n" "b pro_picture_meter_gain\n");
}

__attribute__((naked)) void gfx_pro_tramp_meter_step(void) {
    __asm__ volatile("mov r1, r4\n" "b pro_picture_meter_step\n");
}

/* After `bl` at 0x02314EE8: r4 = frame, [r11,#8] = AE result, r1-r3 and r12 free. */
__attribute__((naked)) void gfx_pro_tramp_dr_tag(void) {
    __asm__ volatile(
        ".word 0xE5C40EE4\n"            /* strb r0, [r4, #0xee4] */
        "mov  r0, r4\n"
        "ldr  r1, [r11, #8]\n"
        "bl   pro_picture_tag\n"
        "ldr  pc, [pc, #-4]\n"
        ".word 0x02314EF0\n");
}

/* r0 = parameter block, r1 = cfg. */
__attribute__((naked)) void gfx_pro_tramp_isp_params(void) {
    __asm__ volatile(
        "push {r4, r5, r6, lr}\n"
        "mov  r4, r0\n"
        "mov  r5, r1\n"
        "mov  r0, r1\n"
        "bl   pro_picture_pre\n"
        "mov  r6, r0\n"
        "mov  r0, r4\n"
        "mov  r1, r5\n"
        "adr  lr, 1f\n"
        ".word 0xE92D4BF0\n"
        "ldr  pc, [pc, #-4]\n"
        ".word 0x0218D9AC\n"
        "1:\n"
        "mov  r0, r4\n"
        "mov  r1, r5\n"
        "mov  r2, r6\n"
        "pop  {r4, r5, r6, lr}\n"
        "b    pro_picture_post\n");
}
#endif

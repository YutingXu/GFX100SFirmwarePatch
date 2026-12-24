/* SPDX-License-Identifier: GPL-2.0-only
 * NATURAL and NATURAL REPRO in the RAW CONVERSION menu. The film chosen there always wins. */
#include "pro_natcolor_convert.h"
#include "pro_hw_lut_rawconv.h"
#include "pro_native_menus.h"
#include "pro_raw_preview.h"
#include "pro_real_log.h"

#if defined(__arm__)
/* The film of the conversion under way. Stock has one converter with one fixed job, and only photos of
 * kind 6 read this, so a photo from shooting never does. */
static uint32_t s_film;
static _Alignas(64) uint16_t s_lut[PRO_HWLUT_NODE_COUNT * 4u];
static uint32_t s_lut_key; /* 0 = none, else 1 << 31, look << 16 and balance */

/* Each conversion names its film at 0x02324064. Playback's settings are at one fixed address and its film
 * byte keeps our two values. X RAW STUDIO brings its own settings, always with a stock film. */
__attribute__((used)) void gfx_pro_natcolor_converting(const uint8_t *settings) {
    uint32_t copy = pro_raw_preview_copy(settings);
    if (copy == 2u) return; /* saving the photo that was previewed */
    uint32_t film = *(const volatile uint8_t *)FUJI_CONV_FILM;
    uint32_t playback = copy || (uint32_t)(uintptr_t)settings == 0x03B9CAB4u;
    s_film = !playback || settings[5] ? PRO_NATCOLOR_OFF : film == PRO_FSIM_VAL_NATURAL ? PRO_NATCOLOR_STD :
             film == PRO_FSIM_VAL_NATURAL_REPRO ? PRO_NATCOLOR_REPRO : PRO_NATCOLOR_OFF;
}

__attribute__((naked)) void gfx_pro_tramp_natcolor_convert(void) {
    __asm__ volatile("push {r0-r3, r12, lr}\n mov r0, r5\n bl gfx_pro_natcolor_converting\n pop {r0-r3, r12, lr}\n"
                     "strb r3, [r4, #0x8e0]\n ldr pc, [pc, #-4]\n .word 0x02324068\n");
}

/* A choice in the list is applied here. Stock stores 0 for a film it does not know. Keep our two. */
__attribute__((naked)) void gfx_pro_tramp_natcolor_choose(void) {
    __asm__ volatile("cmp r5, #0x24\n cmpne r5, #0x25\n moveq r2, r5\n strb r2, [r3, #9]\n"
                     "ldr pc, [pc, #-4]\n .word 0x0213F154\n");
}

__attribute__((naked, used)) static uint32_t stock_photo_cfg(const uint8_t *rec, uint8_t *cfg, uint8_t *job,
                                                             uint32_t list, uint32_t last) {
    __asm__ volatile("push {r4-r11, lr}\n ldr pc, [pc, #-4]\n .word 0x022B186C\n");
}

/* Stock's three film setters, past the hooks that serve shooting. */
#define STOCK_SETTER(name, resume)                                                \
__attribute__((naked, noinline)) static void name(uint8_t *at, uint32_t film) {   \
    __asm__ volatile("str r11, [sp, #-4]!\n ldr pc, [pc, #-4]\n .word " resume "\n"); \
}
STOCK_SETTER(set_film, "0x021A5634")
STOCK_SETTER(set_mono, "0x021A6150")
STOCK_SETTER(set_filter, "0x021A578C")

/* Settings of one photo, built from its record. Kind 6 is a RAW conversion. */
uint32_t gfx_pro_natcolor_photo_cfg(const uint8_t *rec, uint8_t *cfg, uint8_t *job, uint32_t list, uint32_t last) {
    cfg[0x142] = 0u; /* the buffer may have held a conversion */
    uint32_t result = stock_photo_cfg(rec, cfg, job, list, last);
    if (rec[0x28] != 6u) return result;
    uint32_t film = s_film;
    if (cfg[0x142] == 1u || cfg[0x142] == 2u || (film == PRO_NATCOLOR_OFF && !gfx_pro_natcolor_mode())) return result;
    if (!cfg[0x142]) cfg[0x142] = film == PRO_NATCOLOR_STD ? PRO_NATCOLOR_CONV_STD :
                                  film == PRO_NATCOLOR_REPRO ? PRO_NATCOLOR_CONV_REPRO : PRO_NATCOLOR_CONV;
    /* Under a look the setters stored the standard film. Store the chosen one, from this photo's own record:
     * stock keeps `job` at one fixed address for all photos. */
    uint32_t chosen = rec[0x8E0];
    set_film(cfg + 0x5A, chosen);
    set_mono(cfg, chosen);
    set_filter(cfg + 0x5E, chosen);
    return result;
}

/* The three stages. A converted photo runs stock's builder and then its own look's copy. */
typedef uint32_t stage(void *, void *);
#define STOCK_STAGE(name, first, resume)                                        \
__attribute__((naked)) static uint32_t name(void *a, void *b) {                 \
    __asm__ volatile(".word " first "\n ldr pc, [pc, #-4]\n .word " resume "\n"); \
}
STOCK_STAGE(stock_ccm, "0xE92D49F0", "0x0219A7C8")
STOCK_STAGE(stock_tone, "0xE92D49F0", "0x0219B060")
STOCK_STAGE(stock_chroma, "0xE92D4870", "0x02194D5C")

uint32_t gfx_pro_natcolor_stage_ccm(uint8_t *out, uint8_t *cfg) {
    uint32_t look = pro_natcolor_converted(cfg);
    if (!look) {
        uint32_t result = ((stage *)gfx_pro_tramp_natcolor_ccm)(out, cfg);
        uintptr_t log = pro_real_log_now(cfg);
        if (log) {
            _Alignas(4) uint8_t tone[256], had[3] = { cfg[0xA4], cfg[0xA5], cfg[0xA6] };        /* stock's builder writes these */
            stock_tone(cfg, tone);
            for (uint32_t i = 0; i < 3u; ++i) cfg[0xA4 + i] = had[i];
            pro_real_log_ccm(log, out, tone);
        }
        return result;
    }
    uint32_t result = stock_ccm(out, cfg);
    (look == PRO_NATCOLOR_STD ? natcolor_conv_std_ccm : natcolor_conv_repro_ccm)(out, cfg);
    return result;
}

uint32_t gfx_pro_natcolor_stage_tone(uint8_t *cfg, uint8_t *out) {
    uint32_t look = pro_natcolor_converted(cfg);
    if (!look) {
        uint32_t result = ((stage *)gfx_pro_tramp_natcolor_tone)(cfg, out);
        uintptr_t log = pro_real_log_now(cfg);
        if (log) {
            _Alignas(4) uint8_t ccm[32];
            stock_ccm(ccm, cfg);
            pro_real_log_tone(log, ccm, out);
        }
        return result;
    }
    uint32_t result = stock_tone(cfg, out);
    (look == PRO_NATCOLOR_STD ? natcolor_conv_std_tone : natcolor_conv_repro_tone)(cfg, out);
    return result;
}

uint32_t gfx_pro_natcolor_stage_chroma(uint8_t *cfg, uint8_t *out) {
    uint32_t look = pro_natcolor_converted(cfg);
    if (!look) return ((stage *)gfx_pro_tramp_natcolor_chroma)(cfg, out);
    uint32_t result = stock_chroma(cfg, out);
    (look == PRO_NATCOLOR_STD ? natcolor_conv_std_chroma : natcolor_conv_repro_chroma)(cfg, out);
    return result;
}

/* Built for the exact balance of the photo. */
uint32_t pro_natcolor_convert_lut(const uint8_t *cfg) {
    uint32_t look = pro_natcolor_converted(cfg);
    if (!look) return 0u;
    uint32_t balance = pro_natcolor_wb_alpha_q10(cfg), key = 1u << 31 | look << 16 | balance;
    if (__atomic_load_n(&s_lut_key, __ATOMIC_ACQUIRE) == key) return 1u;
    __atomic_store_n(&s_lut_key, 0u, __ATOMIC_RELEASE);
    pro_natcolor_build_unity_lut(s_lut, look == PRO_NATCOLOR_REPRO, balance);
    pro_hwlut_dcache_clean_range(s_lut, sizeof s_lut, 0);
    __atomic_store_n(&s_lut_key, key, __ATOMIC_RELEASE);
    return 1u;
}

const uint16_t *pro_natcolor_convert_ptr(void) {
    return __atomic_load_n(&s_lut_key, __ATOMIC_ACQUIRE) ? s_lut : 0;
}
#endif

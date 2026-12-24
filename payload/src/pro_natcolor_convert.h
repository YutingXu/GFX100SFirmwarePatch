/* SPDX-License-Identifier: GPL-2.0-only
 * NATURAL and NATURAL REPRO as films of the RAW CONVERSION menu. */
#ifndef PRO_NATCOLOR_CONVERT_H
#define PRO_NATCOLOR_CONVERT_H
#include <stdint.h>
#include "pro_natural_color_isp.h"

/* cfg +142 of a converted photo: a stock film, NATURAL or NATURAL REPRO. Stock acts on 1 and 2 only.
 * The block is part of the photo's own job, so photos processed side by side keep their own looks. */
#define PRO_NATCOLOR_CONV        0x80u
#define PRO_NATCOLOR_CONV_STD    0x81u
#define PRO_NATCOLOR_CONV_REPRO  0x82u
static inline uint32_t pro_natcolor_converted(const uint8_t *cfg) {
    uint32_t mark = cfg ? cfg[0x142] : 0u;
    return mark == PRO_NATCOLOR_CONV_STD ? PRO_NATCOLOR_STD : mark == PRO_NATCOLOR_CONV_REPRO ? PRO_NATCOLOR_REPRO : PRO_NATCOLOR_OFF;
}
/* F-Log or HLG, or a photo marked for HLG or PQ. A converted photo is none of these. */
static inline uint32_t pro_cfg_is_log(const uint8_t *cfg) {
    return cfg[0x142] && (cfg[0x142] & 0xFCu) != PRO_NATCOLOR_CONV;
}

/* A conversion's own table, so it never replaces the one shooting uses. */
uint32_t pro_natcolor_convert_lut(const uint8_t *cfg);
const uint16_t *pro_natcolor_convert_ptr(void);

/* pro_natural_color_isp.c compiled again for each look. */
void natcolor_conv_std_ccm(uint8_t *out, const uint8_t *cfg);
void natcolor_conv_std_tone(const uint8_t *cfg, uint8_t *out);
void natcolor_conv_std_chroma(const uint8_t *cfg, uint8_t *out);
void natcolor_conv_repro_ccm(uint8_t *out, const uint8_t *cfg);
void natcolor_conv_repro_tone(const uint8_t *cfg, uint8_t *out);
void natcolor_conv_repro_chroma(const uint8_t *cfg, uint8_t *out);

#endif

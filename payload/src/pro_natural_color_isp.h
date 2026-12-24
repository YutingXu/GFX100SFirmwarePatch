/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_NATURAL_COLOR_ISP_H
#define PRO_NATURAL_COLOR_ISP_H
#include <stdint.h>

/* Same numbers as gfx_pro_native_menus_get_film_sim_pro(). */
#define PRO_NATCOLOR_OFF    0u
#define PRO_NATCOLOR_STD    6u
#define PRO_NATCOLOR_REPRO  7u

/* STD or REPRO while that still film is selected and no Log, .CUBE or movie is active. */
uint32_t gfx_pro_natcolor_mode(void);
uint32_t pro_natcolor_wb_alpha_q10(const uint8_t *cfg);
void pro_natcolor_build_unity_lut(uint16_t *dst_u16_4096x4, uint32_t is_repro, uint32_t alpha_q10);

void gfx_pro_natcolor_post_ccm(uint8_t *out, const uint8_t *cfg);
void gfx_pro_natcolor_post_tone(const uint8_t *cfg, uint8_t *out);
void gfx_pro_natcolor_post_chroma(const uint8_t *cfg, uint8_t *out);

void gfx_pro_tramp_natcolor_ccm(void);    /* 0x0219A7C4 */
void gfx_pro_tramp_natcolor_tone(void);   /* 0x0219B05C */
void gfx_pro_tramp_natcolor_chroma(void); /* 0x02194D58 */
/* Linear Q15 to 12-bit sRGB. */
uint32_t pro_natcolor_srgb_u12(int32_t q15);

#endif

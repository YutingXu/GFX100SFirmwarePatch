/* SPDX-License-Identifier: GPL-2.0-only
 * Correction profiles for lenses without contacts, on GFX100S 2.13.
 *
 * Stock already has a mount-adapter correction: one byte in the photo record switches it on, and
 * the image processor then takes light falloff, corner colour and distortion from the next ten
 * bytes. A profile fills those bytes. Nothing here moves or talks to a lens. */
#ifndef PRO_LENS_H
#define PRO_LENS_H
#include <stdint.h>

/* 0 = OFF, 1..3 = LENSES\\LENS1.TXT .. LENS3.TXT. Returns 0 and keeps the old profile on error. */
uint32_t pro_lens_select(uint32_t option);
void pro_lens_values(int8_t v[10], uint32_t set);
void pro_lens_frame(uint8_t *frame);
void pro_lens_radial(uint32_t preset, uint32_t *table);

void gfx_pro_tramp_lens_frame(void);
void gfx_pro_tramp_lens_radial(void);
#endif

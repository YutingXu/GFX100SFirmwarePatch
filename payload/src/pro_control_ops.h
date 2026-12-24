/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_CONTROL_OPS_H
#define PRO_CONTROL_OPS_H
#include <stdint.h>

/* Processing interfaces only. All positions are encoder ticks. The caller
 * owns state, acquisition, the display and any physical command queue. */
typedef struct { uint8_t seen, quiet, latched; } ProTrap;
unsigned pro_trap_update(ProTrap *s, unsigned changed_pct, unsigned contrast, unsigned ready);
int pro_focus_next(uint16_t position, uint16_t target, uint16_t low, uint16_t high,
                   uint16_t max_step, int feedback_ok, int cancel);

typedef struct { uint16_t iso, aperture10, speed; } ProShooting;
typedef struct { ProShooting saved; uint8_t held, wait_release; } ProRecall;
void pro_recall_update(ProRecall *state, ProShooting *current, const ProShooting *preset,
                       unsigned held, unsigned input_valid);

typedef struct { int8_t exposure, shadows; } ProDials;
unsigned pro_dial_update(ProDials *s, unsigned dial, int clicks);
unsigned pro_dial_luma(const ProDials *s, unsigned code);
/* Sum of the x and y variances in Q8 pixels squared, UINT32_MAX for no star. */
unsigned pro_star_width(const uint8_t image[49], uint8_t black);
int pro_star_pick(const uint32_t *widths, unsigned count);
unsigned pro_flash_window(unsigned exposure_us, unsigned travel_us, unsigned delay_us,
                          unsigned pulse_us, unsigned rolling);
typedef struct { int8_t shadow, highlight, warmth; uint8_t film; } ProRecipe;
unsigned pro_recipe_apply(const ProRecipe *r, uint8_t rgb[3]);
unsigned pro_adapted_profile(unsigned focal_mm, unsigned aperture10, unsigned scale_pct,
                             uint32_t out[3]);
#endif

/* SPDX-License-Identifier: GPL-2.0-only
 * Faster in-camera RAW conversion preview on GFX100S 2.13.
 *
 * Stock develops the whole photo for every preview, and saving only encodes that result. With
 * Clarity set, 14 more stages run each time. With the row on, the preview is developed with
 * Clarity 0. When the photo is saved, stock develops it once more with the real settings, then
 * encodes. The saved file is the stock file. */
#ifndef PRO_RAW_PREVIEW_H
#define PRO_RAW_PREVIEW_H
#include <stdint.h>

const uint8_t *pro_raw_preview_start(const uint8_t *settings, const uint32_t *source, void *result,
                                     void (*done)(uint32_t));
uint32_t pro_raw_preview_finish(uint32_t save, void (*done)(uint32_t));

void gfx_pro_tramp_raw_preview_start(void);
void gfx_pro_tramp_raw_preview_finish(void);
/* 1 = the settings of the quick preview, 2 = those of the save that follows it, 0 = not ours. */
uint32_t pro_raw_preview_copy(const uint8_t *settings);
#endif

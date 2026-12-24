/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX_PRO_MOVIE_LIMIT_H
#define GFX_PRO_MOVIE_LIMIT_H
#include <stdint.h>
/* Stock pool directory {count, rows} by mode and type, the most space stock
 * leaves in front of the frames, and the share a second may pass its target
 * by, as a shift: 3 is one eighth. */
typedef struct { uint32_t directory, front_bytes, over_shift; } ProMovieLimits;
extern const ProMovieLimits g_pro_movie_limits;
uint32_t pro_movie_size_fits(uint32_t size, uint32_t bps);
uint32_t pro_movie_rate_fits(uint32_t bps);
uint32_t pro_movie_chunk_bound(uint32_t rec, uint32_t *list, uint32_t length, uint32_t *dropped);
void pro_movie_end_clip(void);
#endif

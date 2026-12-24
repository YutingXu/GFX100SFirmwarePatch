/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX_PRO_MOVIE_RAW_H
#define GFX_PRO_MOVIE_RAW_H
#include <stdint.h>
/* 1 if the frame was handled. *length is then its length, list the copies stock makes. */
uint32_t pro_movie_raw_frame(uint32_t rec, uint32_t *list, uint32_t *length);
/* The picture size, width << 16 | height, if the header just written belongs to a RAW clip. 0 if not. */
uint32_t pro_movie_raw_header(void);
/* Where RAW 2.3K or RAW 3K lies in a live 16:9 picture of w x h. 0 = no line to draw. */
uint32_t pro_movie_raw_line(int w, int h, int *x, int *y, int *lw, int *lh);
/* Megabits a second of the RAW clip the settings ask for, 0 if they ask for none. */
uint32_t pro_movie_raw_rate(void);
/* For the message. Clips so far that became ordinary ones although RECORD MODE says RAW.
 * *state: 1 such a clip is running, 2 the unit hangs until a restart, else 0. */
uint32_t pro_movie_raw_ordinary(uint32_t *state);
/* The unit hangs until a restart. No photo may start then: stock would wait for the unit without a limit. */
uint32_t pro_movie_raw_broken(void);
#endif

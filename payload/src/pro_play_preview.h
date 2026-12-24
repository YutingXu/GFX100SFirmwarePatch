/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_PLAY_PREVIEW_H
#define PRO_PLAY_PREVIEW_H
#include <stdint.h>

enum { PRO_PREVIEW_W = 1024, PRO_PREVIEW_H = 768 };

/* Readable over the HIL link by symbol. Whole words only. */
typedef struct {
    uint32_t magic;                 /* "PLPV" */
    uint32_t ready;                 /* 1: pa holds the picture of `photo` */
    uint32_t photo;                 /* stock's photo number, 0..127 */
    uint32_t pa;
    uint32_t kept, refused, shown;  /* counters: copies made, copies not made, display updates with the picture */
    uint32_t why;                   /* reason of the last refusal, see pro_play_preview.c */
    uint32_t took;                  /* microseconds of the last copy. Can be 10,000 off, when the clock turned over while it was read */
} ProPlayPreview;
extern ProPlayPreview g_pro_play_preview;

/* Replaces the call at 0x02305A54, the end of Clarity step 89. */
uint32_t gfx_pro_play_preview_keep(uint32_t photo, uint32_t id, const uint32_t *desc, uint32_t r3, uint32_t fifth);
/* From the display commit. 1: the video layer shows the picture. */
uint32_t gfx_pro_play_preview_show(void);
#endif

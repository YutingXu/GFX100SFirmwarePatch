/* SPDX-License-Identifier: GPL-2.0-only
 * A clip's decoder that does not answer, GFX100S 2.13. See docs/PLAY_DECODER.md. */
#ifndef PRO_PLAY_DECODER_H
#define PRO_PLAY_DECODER_H
#include <stdint.h>

/* Read over USB only. Each number counts up from the start of the camera. */
typedef struct {
    uint32_t magic;             /* "PLDC" */
    uint32_t late_close;        /* the unit had not ended its job when stock stopped looking */
    uint32_t reset_close;       /* and not 100 ms later either, so it was reset */
    uint32_t silent;            /* no answer to the header of a clip within a second */
    uint32_t again;             /* answered after the second start */
    uint32_t gave_up;           /* stock's error answer sent */
} ProPlayDecoder;
extern ProPlayDecoder g_pro_play_decoder;

uint32_t gfx_pro_play_decoder_close(void);
int32_t gfx_pro_play_decoder_wait(uint32_t id, uint32_t bits, uint32_t mode, uint32_t *got, int32_t ms);
#endif

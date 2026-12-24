/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_LIVE_ASSIST_H
#define PRO_LIVE_ASSIST_H
#include <stdint.h>
#include "pro_toplcd_hud.h"

enum { PRO_PIP_W = 320, PRO_PIP_H = 216, PRO_PIP_GAP = 24, PRO_ASSIST_MAX_BOXES = 480 };

/* Readable over the HIL link by symbol. Written by the vglib task only. */
typedef struct {
    uint32_t frames, samples;      /* overlays drawn, picture samples taken */
    uint32_t contrast, peak;
    int32_t  yaw_q4, yaw_cdeg, shake_q8;
    uint32_t af_tick;
    int16_t  dx_q4, dy_q4, defocus_q4;
    uint16_t lens_mm, subject_mm, af_index, boxes;
    uint8_t  plane, move_ok, steady, zone, focus_ok, focus_miss;  /* pairs stay on even addresses */
} ProAssistState;
_Static_assert(sizeof(ProAssistState) == 52, "assist state layout");
extern ProAssistState g_pro_assist;

void gfx_pro_assist_clear(int x, int y, int w, int h);
void gfx_pro_assist_video(uint32_t reg, uint32_t value);
int  gfx_pro_assist_wait(uint32_t box, void *msg, int timeout);
int  gfx_pro_assist_lock(void);
void gfx_pro_assist_refresh(void);
int  gfx_pro_assist_lock(void);
#endif

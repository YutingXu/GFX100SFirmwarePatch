/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_AF_TARGET_H
#define PRO_AF_TARGET_H
#include <stdint.h>

/* The one way for a detector to give the camera a focus target.
 *
 * Once per stock face pass, in the face task, before stock builds its face list, the hook
 * calls gfx_af_target_find(). The detector fills out[], best first, and returns
 * how many (0 means "looking, nothing found": stock then has no target), or
 * AF_TARGET_STOCK to leave the stock faces alone. Any invalid box also leaves stock alone.
 * Do not block, and use no more than about 1100 bytes of stack. */
typedef struct { int16_t x, y, w, h; } AfTarget;    /* top left and size, whole frame = 1536 x 1536 */
#define AF_TARGET_UNITS 1536
#define AF_TARGET_MAX   4u
#define AF_TARGET_STOCK 0xFFFFFFFFu

/* Implemented by the detector. mode: SUBJECT DETECTION 0..5 (0 stock, 1 AUTO, 2 HUMAN,
 * 3 BIRD, 4 ANIMAL, 5 VEHICLE). people: faces stock found in this pass. */
uint32_t gfx_af_target_find(uint32_t mode, uint32_t people, AfTarget out[AF_TARGET_MAX]);

/* 1 while the current list holds detector targets. The human eye search then stands aside. */
extern uint8_t g_pro_af_target_owned;
uint32_t gfx_af_target_owned(void);
#endif

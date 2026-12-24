/* SPDX-License-Identifier: GPL-2.0-only
 * Looks at one found face a second time: is it really a face, and where are its eyes?
 * It borrows the subject finder's work memory, so it may only run while no detection does. */
#ifndef PRO_EYE_H
#define PRO_EYE_H
#include "pro_subject_nn.h"

enum { SNN_EYE_WORK = 5*SNN_EYE_W };
typedef struct { const uint8_t *image; uint32_t w, h; void (*fresh)(const void *, uint32_t); } EyePicture;   /* Y0 Y1 Cb Cr */
typedef struct { int32_t x, y, side; uint32_t w, h; } EyeCrop;       /* 1/256 pixel of the preview */

/* Square of 1.5 x the longer side of the face, 64 x 64, exact area, black outside the picture. 0 when the face is unusable. */
int gfx_eye_crop(const EyePicture *p, const SnnBox *face, uint8_t *out, uint32_t work[SNN_EYE_WORK], EyeCrop *c);
/* An answer of the model in 1536ths of the frame. */
void gfx_eye_place(const EyeCrop *c, const SnnEye *e, int32_t *x, int32_t *y);
#endif

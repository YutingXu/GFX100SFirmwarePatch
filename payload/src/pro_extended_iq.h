/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_EXTENDED_IQ_H
#define PRO_EXTENDED_IQ_H

#include <stdint.h>

/* Offline reference processing only. These functions accept CPU-owned
 * pixels, never firmware physical addresses or ISP descriptors. Return
 * the number of pixels processed, or zero without writing on invalid input. */

/* In-place linear RGB16, black level removed, white = 65535. The caller
 * must confirm -3 EV at capture. No sensor, ISO or metadata modifications. */
uint32_t pro_iq_lift_3ev(uint16_t *rgb, uint32_t samples, int32_t capture_ev100);

typedef struct {
    const uint8_t *src;        /* packed RGB888 */
    uint8_t *dst;              /* separate output with the same pitch */
    uint32_t width, height, pitch, src_bytes, dst_bytes;
    const uint8_t *skin;       /* optional tightly packed weights, 0..255 */
    uint32_t skin_bytes;       /* zero weight protects eyes, lips, etc. */
} ProIqFrame;

typedef struct {
    uint8_t lift[12][16];
} ProIqGrid;

/* Local shadow lift 0 (off)..255. An explicit mask enables a small
 * edge-preserving smoothing pass. No face detection or AI is implied. */
uint32_t pro_iq_render_rgb8(const ProIqFrame *frame, uint8_t lift, ProIqGrid *grid);

#endif

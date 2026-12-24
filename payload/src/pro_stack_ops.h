/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_STACK_OPS_H
#define PRO_STACK_OPS_H
#include <stdint.h>

/* Single-site RGGB drop accumulation. Provide a reference RGB triplet and
 * zero sums, weights and reject count before use. Use at most 8 exposures.
 * x2/y2 are registered source coordinates in half pixels. tap addresses
 * the first of the four neighbors at floor(x2/2), floor(y2/2). */
typedef struct {
    uint16_t ref[3], weight[3], rejected;
    uint32_t sum[3];
} ProStackRGB;
void pro_stack_drop(ProStackRGB *s, const uint16_t *tap, unsigned stride,
                    unsigned x2, unsigned y2, unsigned tolerance);
void pro_stack_rgb(const ProStackRGB *s, uint16_t rgb[3]);

/* Each focus/exposure combination has a clockwise four-position cycle.
 * ev is a signed index relative to the central exposure. */
typedef struct { int focus, ev, x, y; } ProStackShot;
unsigned pro_stack_bracket(unsigned index, unsigned focus_count,
                           unsigned ae_count, ProStackShot *shot);

/* Compare two registered 3x3 luminance patches. Return the sharper plane
 * index (ties keep the first). Strides are in samples throughout. */
unsigned pro_stack_focus(const uint16_t *a, const uint16_t *b, unsigned stride);
uint16_t pro_stack_trail(uint16_t prior, uint16_t sample, uint16_t dark, unsigned keep_q8);

/* A local 2x2 linear Bayer tile in a 6x6 search window. Each tile owns its
 * registration, so a sky tile and a ground tile can move independently.
 * Supply the 4 reference samples and zero sums, counts and rejected.
 * Submit the reference too. Input exposures must share the signal scale. */
typedef struct {
    uint16_t ref[4], count[4], rejected;
    uint32_t sum[4];
} ProStackTile;
typedef struct { int x, y; } ProStackShift;
void pro_stack_register_tile(ProStackTile *tile, const uint16_t *window, unsigned stride,
                             unsigned tolerance, ProStackShift *shift);
void pro_stack_linear(const ProStackTile *tile, uint16_t out[4]);
/* Write a single-strip, 16-bit linear RGGB test DNG, without allocating a
 * frame. Input is black-subtracted on a 0..65535 scale. The model and D65
 * color matrix describe a synthetic linear RGB target, not sensor calibration.
 * The caller owns the image and consumes each block before returning 1.
 * Return total bytes on success or 0 on failure. Discard partial output. */
typedef int (*ProStackSink)(void *ctx, const void *block, unsigned bytes);
unsigned pro_stack_dng(const uint16_t *raw, unsigned width, unsigned height,
                       unsigned stride, ProStackSink write, void *ctx);
uint32_t pro_trial_stack(uint32_t opt, uint32_t *detail);
#endif

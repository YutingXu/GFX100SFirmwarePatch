/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_TRIAL_CODEC_H
#define PRO_TRIAL_CODEC_H
#include "pro_stack_ops.h"
/* 12-bit, RGGB, one uncompressed strip. Call only for a staged frame.
 * Append w*h*3/2 packed bytes MSB first before publishing the file.
 * The reference colour matrix is illustrative, not camera calibration. */
unsigned pro_dng12_header(uint32_t w, uint32_t h, ProStackSink write, void *ctx);
/* Stage the strip first, then fill the reserved TIFF header before commit.
 * Input is immutable, right aligned 12-bit in little-endian 16-bit lanes.
 * Stride and available are in samples. Zero means discard the whole frame. */
unsigned pro_ljpeg12_strip(const uint16_t *raw, unsigned available, unsigned w,
                         unsigned h, unsigned stride, ProStackSink write, void *ctx);
unsigned pro_ljpeg12_header(unsigned w, unsigned h, unsigned strip_bytes,
                          ProStackSink write, void *ctx);
#endif

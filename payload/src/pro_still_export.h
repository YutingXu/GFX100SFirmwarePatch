/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_STILL_EXPORT_H
#define PRO_STILL_EXPORT_H
#include "pro_hdr_heif_neon.h"
#include "pro_hw_lut_rawconv.h"

/* All input descriptors and their contents are immutable during export.
 * The caller registers each source to this capture and render. */
typedef struct {
    ProUhdrFrame frame;
    ProRawConvExportMode mode;
    ProUhdrFragment config; /* shared hvcC payload */
    const ProUhdrFragment *tiles; /* row-major Main10 pictures, one for an untiled file */
    u32 count;
    u16 tile_width, tile_height;
} ProStillHevc;

typedef struct {
    ProUhdrFrame frame;
    ProUhdrFragment sdr;
    const ProUhdrMap *map;
    const ProStillHevc *hevc;
} ProStillInput;

typedef struct {
    ProRawConvExportMode mode;
    ProUhdrFragment bytes;
} ProStillFile;

/* Request ONE primary format. A separate SDR file borrows the original
 * JPEG bytes. Hold both buffers until completion. The positive return value
 * is the number of files, zero means leave the entire stock save unchanged.
 * Output descriptors and scratch must be private to the job. No card I/O. */
u32 pro_still_export(const ProStillInput *input, ProRawConvExportMode mode,
                     u32 separate_sdr, u8 *scratch, u32 capacity,
                     ProStillFile files[2]);
#endif

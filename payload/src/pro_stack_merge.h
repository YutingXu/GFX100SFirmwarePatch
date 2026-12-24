/* SPDX-License-Identifier: GPL-2.0-only
 * Merge a series of saved RAFs into the RAW that a stock conversion holds. The
 * files are only read. The merge knows no camera address: the caller supplies
 * the plane, the work memory and a reader. */
#ifndef PRO_STACK_MERGE_H
#define PRO_STACK_MERGE_H
#include <stdint.h>

enum { STK_ROWS = 160, STK_ROWS_MAX = 1472,             /* strip height: ordinary, and with STK_TALL (6 strips) */
       STK_BELOW = 8, STK_MAX = 64,
       STK_FILE_W = 11808, STK_FILE_H = 8754, STK_PITCH = STK_FILE_W * 2,
       STK_CTX_BYTES = 1 << 20,                         /* for a mode, zeroed before begin */
       STK_EXIF_BYTES = 64 << 10, STK_CFA_BYTES = 4096, /* the two parts of a header */
       STK_HEAD_BYTES = 128 << 10,                      /* both parts, then one StkInfo per frame */
       STK_ACTIVE_W = 11664,                            /* columns with picture, the others stay as they are */
       STK_RAW_BYTES = (STK_ROWS + STK_BELOW) * STK_PITCH,
       STK_SUM_BYTES = STK_ROWS * STK_FILE_W * 4,
       STK_FIXED_BYTES = STK_CTX_BYTES + STK_HEAD_BYTES + STK_BELOW * STK_PITCH,
       STK_WORK_BYTES = STK_CTX_BYTES + STK_HEAD_BYTES + STK_RAW_BYTES + STK_SUM_BYTES };

enum StkResult { STK_OK, STK_BAD_COUNT, STK_BAD_FILE, STK_COMPRESSED, STK_MISMATCH, STK_IO,
                 STK_STOPPED, STK_NO_MEMORY, STK_REFUSED, STK_BAD_PLANE };
enum { STK_MIXED_EXPOSURE = 1,                          /* flags. ISO, time and aperture may differ */
       STK_TALL = 2 };                                  /* strip() takes up to STK_ROWS_MAX rows */

typedef struct {
    uint32_t width, height, bits;                       /* full stored RAW, bits 14 or 16 */
    uint32_t strip, strip_bytes;                        /* place of the samples in the file */
    uint32_t packed;                                    /* 1: Fuji compressed */
    uint32_t black[4];                                  /* raster order, 0 when the file has none */
    uint32_t iso, shutter[2], aperture[2];              /* fractions, 0/0 when the file has none */
    char model[32], time[20];
    char lens[64];
    uint32_t focal[2];
} StkInfo;

/* One frame of one strip. Rows are contiguous, stride in samples. */
typedef struct {
    const uint16_t *raw;                                /* this frame, plus `below` rows under the strip */
    uint16_t *out;                                      /* the plane. Holds frame 0 at first. Written in the last pass only */
    uint32_t *sum;                                      /* rows x stride words, kept for the whole strip */
    uint32_t width, stride, y, rows, below, frame, count;
    uint32_t top, height;                               /* y counts rows of the plane from 0 to height. Its row 0 is
                                                         * row `top` of the stored RAW, which can be odd: take the
                                                         * color of a sample from y + top */
} StkStrip;

/* 0 go on, 1 enough (ends a first pass early), negative: no result.
 * Pass 0 of two: frame by frame, each from the top. Last pass: strip by strip, in each
 * strip frame 0 .. count - 1, then finish. Frame 0 is the photo that was opened. */
typedef struct {
    uint32_t passes, ctx_bytes;
    int32_t (*begin)(void *ctx, const StkInfo *info, uint32_t count, uint32_t option);
    int32_t (*strip)(void *ctx, uint32_t pass, const StkStrip *s);
    int32_t (*finish)(void *ctx, uint32_t pass, const StkStrip *s); /* raw is 0. Only in the last pass */
    int32_t (*skip)(void *ctx, uint32_t y, uint32_t frame);         /* may be 0. 1: not needed here.
                                                                     * Asked in every pass, never for frame 0 */
    uint32_t flags;
} StkMode;
extern const StkMode pro_stk_mean, pro_stk_bright;      /* LIVE ND, STAR TRAILS */

/* read: exactly `bytes` from `at` of file `frame` (0 is the opened photo), 0 on any error.
 * stop: asked after every read, 1 ends the merge. clean: may be 0, rows of the plane were written. */
typedef struct {
    void *user;
    uint32_t (*read)(void *user, uint32_t frame, uint32_t at, uint32_t bytes, void *to);
    uint32_t (*stop)(void *user);
    void (*clean)(void *user, void *at, uint32_t bytes);
} StkHost;

/* plane: the first picture row that stock holds, pitch STK_PITCH, `rows` rows. It starts at row
 * `skip_rows` and column 0 of the stored RAW. work: at least STK_WORK_BYTES, 64 byte
 * aligned. With more, the strips of a TALL mode get higher and each file is read in fewer parts.
 * Anything but STK_OK: *touched tells whether the plane was changed, and then it must not be saved. */
uint32_t pro_stk_merge(const StkMode *mode, uint32_t count, uint32_t option, uint16_t *plane,
                       uint32_t rows, uint32_t skip_rows, void *work, uint32_t work_bytes,
                       const StkHost *host, uint32_t *touched);
/* exif: the first bytes of the file. cfa: the bytes at the RAW part, pro_stk_cfa_at(exif). */
uint32_t pro_stk_cfa_at(const uint8_t *exif);           /* 0: not a RAF */
uint32_t pro_stk_header(const uint8_t *exif, uint32_t exif_bytes, const uint8_t *cfa, uint32_t cfa_bytes,
                        StkInfo *info);
#endif

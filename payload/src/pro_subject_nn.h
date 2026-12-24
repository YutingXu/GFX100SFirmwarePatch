/* SPDX-License-Identifier: GPL-2.0-only
 * Subject finder: one 256x144 luma picture in, scored points or boxes out.
 * Eye finder: one 64x64 luma crop of a found face in, up to two scored eye points out.
 * The model file describes its own layers, so a new model needs no new code. */
#ifndef PRO_SUBJECT_NN_H
#define PRO_SUBJECT_NN_H
#include <stdint.h>

enum {
    SNN_W = 256, SNN_H = 144, SNN_COLS = 16, SNN_ROWS = 9, SNN_CELLS = 144,
    SNN_HEADER = 256, SNN_PARAM_MAX = 102400, SNN_FILE_MAX = SNN_HEADER + SNN_PARAM_MAX,
    SNN_MAP = 13824, SNN_WINDOW = 16000, SNN_ROW = 2560, SNN_BLOCKS = 12, SNN_CLASSES = 4,
    SNN_UNIT = 1536,                       /* box units across the frame, both ways */
    SNN_EYE_W = 64,                        /* eye crop: square, 1.5 x the longer side of the face */
    SNN_EYE_GAP = 2185,                    /* least distance of two eyes, 1/256 pixel: 0.2 face sides */
    SNN_KIND_FACE = 6, SNN_KIND_EYE = 7    /* only in 64x64 files. 2 to 5 only in 256x144 files. */
};

/* File: this header, then parameters as little-endian words (tools/pack_subject.py). */
typedef struct {
    uint32_t magic, version, bytes, crc;   /* "GSC2", 2, whole file, CRC-32 of everything after it */
    uint16_t width, height;
    uint8_t stem, blocks, outputs, classes;
    uint8_t kind[SNN_CLASSES];             /* 2 person, 3 bird, 4 animal, 5 vehicle, 6 face, 7 eye, 0 unused */
    int32_t cutoff[SNN_CLASSES];           /* 1/256 logit. A score must be above it. */
    uint8_t layer[SNN_BLOCKS][4];          /* channels out, kernel, stride, 0 */
    char credit[SNN_HEADER - 16 - 12 - 16 - 48];
} SnnHeader;

typedef struct {
    /* The picture, then map 1. Map 0 is the end of the picture: it is first written by the
     * second layer, and only the first layer reads the picture. */
    uint8_t luma[SNN_W * SNN_H + SNN_MAP] __attribute__((aligned(64)));
    uint32_t window[SNN_WINDOW / 4], row[SNN_ROW / 4], lines[3 * (SNN_W / 2 + 4) * 2];
    int32_t raw[SNN_CLASSES][SNN_CELLS];   /* an eye file uses it as one row of classes x cells */
    const int32_t *p;
    uint8_t block, y, ready, w, h, ci;     /* progress */
} SnnWork;

typedef struct { int16_t x, y, w, h, score; uint8_t kind, cell; } SnnBox;   /* top left, size, 1/256 logit above cutoff */

int gfx_snn_check(const void *file, uint32_t bytes);          /* 1 when whole, undamaged and runnable. 256x144 only */
int gfx_snn_check_eye(const void *file, uint32_t bytes);      /* the same for a 64x64 file */
void gfx_snn_begin(const void *file, SnnWork *w);             /* luma is filled by the caller */
int gfx_snn_step(const void *file, SnnWork *w);               /* one short piece of work. 1 when finished */
/* Best boxes of the wanted kinds (bit = kind), scores above cutoff - slack, strongest first. */
uint32_t gfx_snn_boxes(const void *file, SnnWork *w, uint32_t kinds, int32_t slack, SnnBox *out, uint32_t max);
/* The kit's four answers for one class: score, x in 1/262144, y in 1/147456, cell. */
void gfx_snn_point(const void *file, const SnnWork *w, unsigned cls, int32_t *out);
#ifdef PRO_SECOND_LOOK
/* Best score of one class among the cells whose point lies in the window x0..x1, y0..y1 (1536ths of the frame). At least SNN_LOW. */
enum { SNN_LOW = -12*256 };
int32_t gfx_snn_inside(const void *file, const SnnWork *w, unsigned cls, int32_t x0, int32_t y0, int32_t x1, int32_t y1);
#endif
/* Eye files. x and y in 1/256 pixel of the 64x64 crop, score in 1/256 logit above the cutoff. */
typedef struct { int16_t x, y, score; } SnnEye;
uint32_t gfx_snn_eyes(const void *file, const SnnWork *w, int32_t slack, SnnEye out[2]);   /* how many, best first */
int32_t gfx_snn_top(const void *file, const SnnWork *w, uint32_t kind);   /* best score of a kind above its cutoff, or -32767 */
#endif

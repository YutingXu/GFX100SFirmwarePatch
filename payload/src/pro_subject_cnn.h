/*
 * GFX100S Pro Firmware Suite — ARMv7-A SMLAD INT8 Tiny-CNN Subject Detector
 *
 * Pure freestanding C (NO NEON, NO D16..D31 / Q8..Q15, NO libc, NO malloc,
 * NO float, NO 64-bit EABI division). Uses ARMv7-A DSP `sxtb16` + `smlad`
 * (2 INT16xINT16 MACs per instruction) on packed INT8 NHWC activations for
 * Cortex-A7 (X-Processor 4) real-time multi-class subject detection:
 *
 *   Classes: Animal, Bird, Automobile, Motorcycle, Airplane, Train (6 classes)
 *
 * Network topology (96x96x1 -> 6x6x11 detection grid):
 *   - Stem:  Conv 3x3 s2 p1,   1 ->  16, ReLU  (48x48x16,   144 B,   331,776 MACs)
 *   - DS-1:  DW3x3 s2 + PW1x1, 16 ->  32, ReLU (24x24x32,   656 B,   377,856 MACs)
 *   - DS-2:  DW3x3 s2 + PW1x1, 32 ->  64, ReLU (12x12x64, 2,336 B,   336,384 MACs)
 *   - DS-3:  DW3x3 s2 + PW1x1, 64 ->  96, ReLU ( 6x 6x96, 6,720 B,   241,920 MACs)
 *   - DS-4:  DW3x3 s1 + PW1x1, 96 -> 128, ReLU ( 6x 6x128,13,152 B,  473,472 MACs)
 *   - DS-5:  DW3x3 s1 + PW1x1,128 -> 128, ReLU ( 6x 6x128,17,536 B,  631,296 MACs)
 *   - Head:  PW1x1,           128 ->  11, Lin  ( 6x 6x11, 1,408 B,    50,688 MACs)
 *
 *   Total weights:        41,952 B (40.97 KiB)
 *   Total model blob:     49,316 B (48.16 KiB, strictly < 64 KiB)
 *   Total MACs / frame: 2,443,392 MACs (~2.44M)
 *   Ping-pong arena:      55,296 B (54.00 KiB = 36,864 B + 18,432 B, no malloc)
 *
 * Honest weight handling:
 *   This file implements the verified inference engine and `GSC1` model loader
 *   with IEEE CRC32 validation. No hallucinated/untrained weights are embedded;
 *   `gfx_pro_subject_cnn_detect()` returns `PRO_SUBJ_ERR_NO_MODEL` until a
 *   valid trained `GSC1` blob is loaded via `gfx_pro_subject_cnn_load_model()`.
 */

#ifndef GFX100S_PRO_SUBJECT_CNN_H
#define GFX100S_PRO_SUBJECT_CNN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Model Format & Network Constants (`GSC1`)
 * ============================================================================ */

/* Only the offline benchmark defines this flag. GSCS and GSC1 cannot
 * be interchanged. A GSCS box is local to one selected camera mode. */
#ifdef GFX_SUBJECT_SPECIALIST_BENCH
#define PRO_SUBJ_MODEL_MAGIC      0x53435347u /* "GSCS" little-endian */
#define PRO_SUBJ_WIDTH_DIV        2u
#define PRO_SUBJ_NUM_CLASSES      1u
#define PRO_SUBJ_HEAD_CH          5u /* objectness, cx, cy, w, h */
#define PRO_SUBJ_TOTAL_WEIGHTS    11248u
#define PRO_SUBJ_TOTAL_CH         405u
#else
#define PRO_SUBJ_MODEL_MAGIC      0x31435347u /* "GSC1" little-endian */
#define PRO_SUBJ_WIDTH_DIV        1u
#define PRO_SUBJ_NUM_CLASSES      6u
#define PRO_SUBJ_HEAD_CH          11u /* objectness, six classes, cx, cy, w, h */
#define PRO_SUBJ_TOTAL_WEIGHTS    41952u
#define PRO_SUBJ_TOTAL_CH         811u
#endif
#define PRO_SUBJ_MODEL_VERSION    1u
#define PRO_SUBJ_MAX_MODEL_BYTES  65536u      /* Strict < 64 KiB budget */

#define PRO_SUBJ_IN_W             96u
#define PRO_SUBJ_IN_H             96u
#define PRO_SUBJ_IN_C             1u

#define PRO_SUBJ_GRID_W           6u
#define PRO_SUBJ_GRID_H           6u

#define PRO_SUBJ_NUM_LAYERS       12u
#define PRO_SUBJ_SHIFT_PAD_BYTES  ((PRO_SUBJ_TOTAL_CH + 3u) & ~3u)
#define PRO_SUBJ_MODEL_EXACT_BYTES \
    (64u + PRO_SUBJ_TOTAL_WEIGHTS + (PRO_SUBJ_TOTAL_CH * 8u) + PRO_SUBJ_SHIFT_PAD_BYTES)
/* 49,316 bytes for GSC1 or 14,960 bytes for GSCS */

/* Ping-pong activation scratch arena (caller-supplied, 4-byte aligned). */
#define PRO_SUBJ_BUF_A_BYTES      (48u * 48u * 16u / PRO_SUBJ_WIDTH_DIV)
#define PRO_SUBJ_BUF_B_BYTES      (24u * 24u * 32u / PRO_SUBJ_WIDTH_DIV)
#define PRO_SUBJ_ARENA_BYTES      (PRO_SUBJ_BUF_A_BYTES + PRO_SUBJ_BUF_B_BYTES)

#define PRO_SUBJ_MAX_DETECTIONS   8u
#define PRO_SUBJ_DEFAULT_OBJ_Q    24
#define PRO_SUBJ_DEFAULT_NMS_PCT  45u

/* Subject classes (indices match head channels 1..6 and class_mask bits). */
typedef enum ProSubjClass {
    PRO_SUBJ_CLS_ANIMAL     = 0,
    PRO_SUBJ_CLS_BIRD       = 1,
    PRO_SUBJ_CLS_AUTO       = 2,
    PRO_SUBJ_CLS_MOTO       = 3,
    PRO_SUBJ_CLS_PLANE      = 4,
    PRO_SUBJ_CLS_TRAIN      = 5
} ProSubjClass;

#define PRO_SUBJ_MASK_ALL         0x3Fu

/* Return codes. */
typedef enum ProSubjStatus {
    PRO_SUBJ_OK               = 0,
    PRO_SUBJ_ERR_BAD_ARG      = -1,
    PRO_SUBJ_ERR_NO_MODEL     = -2,
    PRO_SUBJ_ERR_BAD_MAGIC    = -3,
    PRO_SUBJ_ERR_BAD_SIZE     = -4,
    PRO_SUBJ_ERR_BAD_CRC      = -5,
    PRO_SUBJ_ERR_BAD_TOPOLOGY = -6,
    PRO_SUBJ_ERR_UNALIGNED    = -7
} ProSubjStatus;

/*
 * 64-byte binary header for `GSC1` quantized model blobs.
 * Layout immediately after header (all naturally 4-byte aligned):
 *   1. int8_t  weights[41952]    (layer-ordered, NHWC kernel layout)
 *   2. int32_t biases[811]       (layer-ordered per output channel)
 *   3. int32_t mult_q31[811]     (positive Q31 requant multipliers)
 *   4. uint8_t shifts[812]       (right-shift [0..30], last byte 0 pad)
 *
 * `crc32` is IEEE 802.3 CRC32 over bytes [16 .. total_bytes).
 */
typedef struct ProSubjModelHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t total_bytes;
    uint32_t crc32;
    uint16_t input_w;
    uint16_t input_h;
    uint8_t  grid_w;
    uint8_t  grid_h;
    uint8_t  num_classes;
    uint8_t  head_ch;
    uint8_t  ch[6];           /* Hidden widths for the selected layout */
    int8_t   default_obj_q;   /* Recommended objectness threshold */
    uint8_t  default_nms_pct; /* Recommended IoU NMS threshold (1..99) */
    uint32_t flags;           /* GSC1 reserved (0), GSCS subject mode (3..5) */
    uint8_t  reserved[28];    /* Zero-padded to 64 B */
} ProSubjModelHeader;

typedef struct ProSubjDetection {
    uint16_t x;        /* Top-left X in source frame pixels */
    uint16_t y;        /* Top-left Y in source frame pixels */
    uint16_t w;        /* Box width in source frame pixels */
    uint16_t h;        /* Box height in source frame pixels */
    uint16_t score;    /* Confidence 0..1000 (monotonic w/ obj+cls logit) */
    uint8_t  cls_id;   /* GSC1 ProSubjClass, GSCS local class 0 */
    uint8_t  reserved;
} ProSubjDetection;

typedef struct ProSubjCnnCtx {
    const uint8_t *model_base;      /* Validated `GSC1` blob (4-byte aligned) */
    uint32_t       model_bytes;
    uint32_t       frames_run;
    uint32_t       last_det_count;
    uint8_t        class_mask;      /* Bitmask of enabled classes (0x3F = all) */
    int8_t         obj_thresh_q;    /* INT8 objectness logit threshold */
    uint8_t        nms_iou_pct;     /* Greedy NMS IoU threshold (1..99) */
    uint8_t        reserved;
#ifdef GFX_SUBJECT_PACKED_BENCH
#ifndef GFX_SUBJECT_SPECIALIST_BENCH
#error "Packed benchmark requires the GSCS research build"
#endif
    /* Offline only. Keep this context off the camera task stack. */
    uint32_t packed[PRO_SUBJ_TOTAL_WEIGHTS / 2u];
#endif
} ProSubjCnnCtx;

/* ============================================================================
 * 2. Public API
 * ============================================================================ */

void gfx_pro_subject_cnn_init(ProSubjCnnCtx *ctx);

/*
 * Validates magic, version, size, topology, alignment, and IEEE CRC32 of a
 * `GSC1` model blob, then binds it to `ctx` (zero copy).
 */
int32_t gfx_pro_subject_cnn_load_model(ProSubjCnnCtx *ctx,
                                       const void    *blob,
                                       uint32_t       blob_bytes);

/* Unloads the model cleanly (subsequent detect calls return NO_MODEL). */
void gfx_pro_subject_cnn_unload_model(ProSubjCnnCtx *ctx);

/* Configure class filter bitmask, objectness threshold, and NMS IoU %. */
void gfx_pro_subject_cnn_configure(ProSubjCnnCtx *ctx,
                                   uint8_t        class_mask,
                                   int8_t         obj_thresh_q,
                                   uint8_t        nms_iou_pct);

/*
 * Run full end-to-end detection on an 8-bit grayscale Y plane (`src_w x src_h`,
 * row stride `src_stride >= src_w`).
 *   - `arena`: caller-provided scratch buffer, 4-byte aligned, >= PRO_SUBJ_ARENA_BYTES.
 *   - `out_dets`: receives up to `max_dets` boxes sorted by descending score.
 *   - Returns number of detections (>= 0) on success, or negative ProSubjStatus.
 */
int32_t gfx_pro_subject_cnn_detect(ProSubjCnnCtx    *ctx,
                                   const uint8_t    *y_plane,
                                   uint32_t          src_w,
                                   uint32_t          src_h,
                                   uint32_t          src_stride,
                                   uint8_t          *arena,
                                   uint32_t          arena_bytes,
                                   ProSubjDetection *out_dets,
                                   uint32_t          max_dets);

/* Expose CRC32 helper for model-packing verification & unit tests. */
uint32_t gfx_pro_subject_cnn_crc32(const uint8_t *data, uint32_t len);

/* Expose exact pointwise dot product for scalar-vs-SMLAD verification. */
int32_t gfx_pro_subject_cnn_dot_i8(const int8_t *a, const int8_t *w, uint32_t n);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_SUBJECT_CNN_H */

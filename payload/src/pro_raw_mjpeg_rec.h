/*
 * GFX100S 2.13 — HW 4:2:2 MJPEG (0xFFFA0000) & Internal 12-bit 12b RAW DNG /
 * 10-bit Lossless RAW Video Recording Bridge (`pro_raw_mjpeg_rec.h`)
 *
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Verified GFX100S v2.13 TSK_RECMVBK / HW jpeg-codec / SD writer addresses:
 *   - 0x0233C85C : TSK_RECMVBK_THUMB_JPEG -> bl 0x021E1AF0 (sole caller of HW jpeg-codec!)
 *                  (bracketed by 0x0233C850 bl 0x021E15FC pre, 0x0233C868 bl 0x021E16D8 wait)
 *   - 0x011FF43C : HW jpeg-codec src bank wrapper (0xFFF4A740 + 0xFFFA0100; 16 B align req!)
 *   - 0x011FF4D8 : HW jpeg-codec dst bank wrapper (0xFFF4A744 + 0xFFFA010C; 16 B align req!)
 *   - 0x021E1940 : HW jpeg-codec dst_limit_bytes 8-byte align assert (loops forever if bad!)
 *   - 0x0233D2DC : movie fs_open  -> bl 0x012B30B4 (r0=cb 0x0233A400, r1=path, r2=3)
 *   - 0x0233AEA0 : movie fs_write -> bl 0x012B3258 (dual-slot SD1/SD2 loop r4=0..1)
 *   - 0x0233C07C : movie fs_close -> bl 0x012B3320 (dual-slot SD1/SD2 loop r6=0..1)
 *   - 0x0233B60C : 4K peak RC cap (70,000,000 b/f = 0x042C1D80)
 *   - 0x0233B63C : FHD peak RC cap (13,333,333 b/f = 0x00CB7355)
 *   - 0x0233D678 : H.265 bitrate KiB/s -> bps (lsl r3, r3, #10; str r3, [r2, #0xA9C])
 *   - 0x022F7A88 / 0x022F7AE0 : RAW Bayer descriptor taps (job+0x698 / job+0x38)
 *
 * Strictly freestanding, zero libc/malloc, zero NEON/D16..D31, zero div64,
 * zero BKUP/flash writes, 100% fail-open when mode == PRO_REC_MODE_STOCK.
 */

#ifndef GFX100S_PRO_RAW_MJPEG_REC_H
#define GFX100S_PRO_RAW_MJPEG_REC_H

#include <stdint.h>
#include "pro_video_modes_accel.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Verified GFX100S v2.13 hook & call addresses */
#define PRO_REC_HOOK_FS_OPEN          0x0233D2DCu /* bl 0x012B30B4 (exp 0xEBBDD774) */
#define PRO_REC_HOOK_FS_WRITE         0x0233AEA0u /* bl 0x012B3258 (exp 0xEBBDE0EC) */
#define PRO_REC_HOOK_FS_CLOSE         0x0233C07Cu /* bl 0x012B3320 (exp 0xEBBDDCA7) */
#define PRO_REC_HOOK_HW_JPEG_CALL     0x0233C85Cu /* bl 0x021E1AF0 (exp 0xEBFA94A3) */
#define PRO_REC_FW_FS_OPEN            0x012B30B4u
#define PRO_REC_FW_FS_WRITE           0x012B3258u
#define PRO_REC_FW_FS_CLOSE           0x012B3320u
#define PRO_REC_FW_JC_SET_SRC_BANK    0x011FF43Cu
#define PRO_REC_FW_JC_SET_DST_BANK    0x011FF4D8u
#define PRO_REC_FW_JC_ENCODE          0x021E1AF0u

/* Envelope magics (LE u32) */
#define PRO_REC_MAGIC_MJPG            0x47504A4Du /* 'MJPG' */
#define PRO_REC_MAGIC_CDNG            0x474E4443u /* 'CDNG' (12-bit BE packed 12b RAW DNG) */
#define PRO_REC_MAGIC_R10L            0x30315246u /* 'FR10' (10-bit lossless DPCM+Rice) */
#define PRO_REC_ENV_HDR_BYTES         16u
#define PRO_REC_RING_MAX_SLOTS        16u

/* Active alternate recording mode (0 = stock H.265/H.264 passthrough) */
typedef enum {
    PRO_REC_MODE_STOCK            = 0u,
    PRO_REC_MODE_MJPEG_1080P30    = 1u, /* 2.4 MB/f ->  72.0 MB/s (single V90 OK) */
    PRO_REC_MODE_MJPEG_1080P60    = 2u, /* 1.8 MB/f -> 108.0 MB/s (dual V90 OK: 54/card) */
    PRO_REC_MODE_MJPEG_4K30_Q88   = 3u, /* 4.5 MB/f -> 135.0 MB/s (dual V90 OK: 67.5/card) */
    PRO_REC_MODE_CDNG12_1080P24   = 4u, /* 3.11 MB/f -> 74.6 MB/s (single V90 OK) */
    PRO_REC_MODE_CDNG12_1080P30   = 5u, /* 3.11 MB/f -> 93.3 MB/s (dual V90 OK: 46.7/card) */
    PRO_REC_MODE_RAW10L_1080P60   = 6u, /* 1.62 MB/f -> 97.2 MB/s (dual V90 OK: 48.6/card) */
    PRO_REC_MODE_RAW10L_38K24     = 7u, /* 6.48 MB/f -> 155.5 MB/s (dual V90 OK: 77.8/card) */
    PRO_REC_MODE_COUNT            = 8u
} ProRawMjpegRecMode;

/* Per-slot frame descriptor for wait-free SPSC ring */
typedef struct {
    uint32_t offset;      /* Byte offset inside caller-owned ring arena */
    uint32_t bytes;       /* Total encoded bytes (incl. 16 B envelope header) */
    uint32_t frame_idx;   /* Monotonic 0-based frame index */
    uint16_t width;
    uint16_t height;
    uint32_t magic;       /* 'MJPG' / 'CDNG' / 'FR10' */
    uint8_t  stripe_card; /* 0 = SD1 (A:), 1 = SD2 (B:) when dual-stripe active */
    uint8_t  flags;       /* bit 0 = DMA-ready (already cache-cleaned) */
    uint16_t reserved;
} ProRecSlotDesc;

/* Caller-owned wait-free SPSC recording stream ring (0 static .bss bloat!) */
typedef struct {
    uint8_t       *arena;
    uint32_t       arena_bytes;
    uint32_t       slot_stride;     /* 64-byte aligned slot capacity */
    uint32_t       slot_count;      /* Power of 2 (2..PRO_REC_RING_MAX_SLOTS) */
    uint32_t       mask;
    volatile uint32_t head;         /* Producer-owned monotonic counter */
    volatile uint32_t tail;         /* Consumer-owned monotonic counter */
    volatile uint32_t next_frame;   /* Monotonic frame index */
    uint8_t        dual_stripe;     /* 1 = alternate SD1/SD2 on commit */
    uint8_t        mode;            /* ProRawMjpegRecMode */
    uint8_t        active;          /* 1 while recording session is open */
    uint8_t        reserved;
    ProRecSlotDesc slots[PRO_REC_RING_MAX_SLOTS];
} ProRecRing;

/* Shared telemetry (36 B, lives in .pro_shared_state across A/B swaps) */
typedef struct {
    uint32_t active_mode;
    uint32_t frames_in;
    uint32_t frames_written;
    uint32_t frames_dropped;
    uint32_t bytes_written_lo;
    uint32_t bytes_written_hi;
    uint32_t align_rejects;
    uint32_t hw_mjpeg_jobs;
    uint32_t raw_jobs;
} ProRawMjpegTelemetry;

/* Card writer callback (wraps 0x012B3258 fs_write on real hardware, mock in host test) */
typedef int32_t (*ProRecWriteFn)(uint32_t card_idx, const void *buf, uint32_t bytes, void *ctx);

extern volatile ProRawMjpegTelemetry g_pro_rec_raw_mjpeg_telem;

/* Validate hardware alignment rules enforced by stock 0x021E18F8..0x021E1948:
 *   src_pa & 0xF == 0, dst_pa & 0xF == 0, dst_limit_bytes & 0x7 == 0.
 * Returns 1 if safe to program 0xFFFA0000, 0 otherwise (increments align_rejects). */
uint32_t pro_rec_validate_mjpeg_align(uint32_t src_pa, uint32_t dst_pa, uint32_t dst_limit_bytes);

/* Query sustained bandwidth math for a mode (returns MB/s * 10, sets *out_needs_dual_v90). */
uint32_t pro_rec_mode_mbps_x10(uint32_t mode, uint32_t *out_needs_dual_v90);

/* Initialize caller-owned SPSC ring. Returns 1 on success, 0 on bad geometry. */
uint32_t pro_rec_ring_init(
    ProRecRing *ring,
    uint8_t *arena,
    uint32_t arena_bytes,
    uint32_t slot_stride,
    uint32_t slot_count,
    uint8_t  mode,
    uint8_t  dual_stripe
);

/* Reset ring counters and telemetry for a new recording session. */
void pro_rec_ring_start(ProRecRing *ring, uint8_t mode, uint8_t dual_stripe);
void pro_rec_ring_stop(ProRecRing *ring);

/* Producer: encode one 12-bit packed 12b RAW DNG frame into next ring slot.
 * Returns total encoded bytes (incl. 16 B 'CDNG' header) or 0 if full/error. */
uint32_t pro_rec_push_cdng12_frame(
    ProRecRing *ring,
    const uint16_t *src_bayer12,
    uint16_t width,
    uint16_t height
);

/* Producer: encode one 10-bit lossless DPCM+Rice RAW frame into next ring slot.
 * Returns total encoded bytes (incl. 16 B 'FR10' header) or 0 if full/error. */
uint32_t pro_rec_push_raw10l_frame(
    ProRecRing *ring,
    const uint16_t *src_bayer10,
    uint16_t width,
    uint16_t height
);

/* Producer: program HW jpeg-codec (0xFFFA0000) for the next ring slot with strict
 * 16 B PA / 8 B limit alignment verification & D-cache clean. Returns 1 if launched. */
uint32_t pro_rec_submit_mjpeg_hw_slot(
    ProRecRing *ring,
    volatile uint32_t *jpeg_mmio,
    volatile uint32_t *src_bank_reg,
    volatile uint32_t *dst_bank_reg,
    uint32_t src_pa,
    uint8_t  src_bank,
    uint8_t  dst_bank,
    uint16_t width,
    uint16_t height,
    uint32_t quality,
    uint32_t reset_poll_iters
);

/* Producer: finalize an HW MJPEG slot after DONE IRQ (invalidates D-cache, writes 'MJPG' hdr). */
uint32_t pro_rec_complete_mjpeg_slot(
    ProRecRing *ring,
    uint32_t jpeg_bytes,
    uint16_t width,
    uint16_t height
);

/* Consumer: drain up to `max_frames` completed slots via `write_fn` (SD1 or SD1+SD2 striped).
 * Returns number of frames successfully written. */
uint32_t pro_rec_drain_to_sd(
    ProRecRing *ring,
    ProRecWriteFn write_fn,
    void *ctx,
    uint32_t max_frames
);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_RAW_MJPEG_REC_H */

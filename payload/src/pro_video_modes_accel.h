/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_VIDEO_MODES_ACCEL_H
#define GFX100S_PRO_VIDEO_MODES_ACCEL_H

#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * GFX100S Firmware 2.13 — Unlocked Video Modes, 500–720 Mbps H.265 Bitrate
 * & VUI Controller, HW 4:2:2 MJPEG (`0xFFFA0000`), and Internal 10b/12b RAW
 * Video Compressor (`-mfpu=vfpv3-d16`, ZERO D16..D31, ZERO flash/NVRAM writes)
 * ========================================================================== */

/* --- Verified GFX100S 2.13 Video Hardware & Firmware Addresses --- */
#define PRO_VID_EEPROM_PTR_ADDR       0x018C3CF0u  /* *(uint8_t **) -> 466,944 B SDRAM mirror */
#define PRO_VID_MALI_V61_MMIO         0xFFE00000u  /* ARM Mali-V61 (4 LSID, IRQ 138, 4:2:0 only) */
#define PRO_VID_JPEG_CODEC_MMIO       0xFFFA0000u  /* XP4 HW JPEG encoder (IRQ 135, 4:2:2!) */
#define PRO_VID_JPEG_SRC_BANK_MMIO    0xFFF4A740u  /* JPEG DMA source upper-SDRAM bank [33:32] */
#define PRO_VID_JPEG_MEMTYPE_MMIO     0xFFF4A744u  /* JPEG DMA dest upper-SDRAM bank [33:32] */
#define PRO_VID_JPEG_DST_BANK_MMIO    PRO_VID_JPEG_MEMTYPE_MMIO
#define PRO_VID_MODE_TABLE_ADDR       0x028DC99Cu  /* 90 x 64 B stock movie mode table */
#define PRO_VID_RC_CAP_4K_INSN_ADDR   0x0233B60Cu  /* Stock 70,000,000 b/frame 4K peak RC cap (MOV/MOVT r2) */
#define PRO_VID_RC_CAP_FHD_INSN_ADDR  0x0233B63Cu  /* Stock 13,333,333 b/frame FHD peak RC cap (MOVW/MOVT r2) */

/* Stock MOVIE SETTING (0x0151A098) native MenuTable addresses */
#define PRO_VID_MENU_MOVIE_ROOT       0x0151A098u  /* tid=100 kind=0 dgrp=0x009 */
#define PRO_VID_MENU_MOVIE_MODE       0x0154F530u  /* tid=452 kind=4 dgrp=0x404 (3-col picker) */
#define PRO_VID_MENU_MOVIE_PIXEL      0x0154F510u  /* tid=709 kind=4 dgrp=0x406 */
#define PRO_VID_MENU_MOVIE_FPS        0x0154F2F8u  /* tid=710 kind=4 dgrp=0x408 */
#define PRO_VID_MENU_MOVIE_BITRATE    0x0154F150u  /* tid=711 kind=4 dgrp=0x40b */
#define PRO_VID_MENU_FILE_FORMAT      0x0154EFF8u  /* tid=453 kind=11 dgrp=0x40d (3/8 used) */
#define PRO_VID_MENU_COMPRESSION      0x0154EED8u  /* tid=454 kind=0 dgrp=0x40f (ALL-I/LongGOP) */

/* --- Verified SDRAM EEPROM Mirror Offsets for Video Bitrate & VUI --- */
#define PRO_VID_EE_BR_BASE            0x08E86u     /* 8 x 3 B LE24 KiB/s (<<10 = bps) */
#define PRO_VID_EE_BR_400M            0x08E86u     /* Stock 0x061000 -> 406.85 Mbps */
#define PRO_VID_EE_BR_200M            0x08E89u     /* Stock 0x030800 -> 203.42 Mbps */
#define PRO_VID_EE_BR_100M            0x08E8Cu     /* Stock 0x018400 -> 101.71 Mbps */
#define PRO_VID_EE_BR_50M             0x08E8Fu     /* Stock 0x00C200 ->  50.86 Mbps */
#define PRO_VID_EE_BR_400M_ALT        0x08E92u     /* Stock 0x064000 -> 419.43 Mbps */
#define PRO_VID_EE_BR_200M_ALT        0x08E95u     /* Stock 0x032000 -> 209.72 Mbps */
#define PRO_VID_EE_BR_100M_ALT        0x08E98u     /* Stock 0x019000 -> 104.86 Mbps */
#define PRO_VID_EE_BR_50M_ALT         0x08E9Bu     /* Stock 0x00C800 ->  52.43 Mbps */
#define PRO_VID_EE_BR_TOTAL_BYTES     24u          /* 0x08E86..0x08E9D inclusive */

#define PRO_VID_EE_VUI_BASE           0x08EB3u     /* 3 groups x 3 x LE16 (prim, xfer, mat) */
#define PRO_VID_EE_VUI_TOTAL_BYTES    18u          /* 0x08EB3..0x08EC4 inclusive */

/* Verified Silicon Limits */
#define PRO_VID_V61_MAX_W             4096u
#define PRO_VID_V61_MAX_H             4096u
#define PRO_VID_V61_MAX_PX_PER_SEC    497664000u   /* 4096 x 2160 x 56.25 / 3840x2160x60 */
#define PRO_VID_V61_MMU_APERTURE_MAX  0x2FFFFFFFu  /* 768 MiB checked @ 0x0120456c */
#define PRO_VID_JPEG_MAX_PX_PER_SEC   300000000u   /* ~300 MP/s XP4 HW JPEG encoder */
#define PRO_VID_IMX461_CLK_HZ         72000000u
#define PRO_VID_IMX461_HMAX_10B       798u         /* 11.083 us/line (10-bit) */
#define PRO_VID_IMX461_HMAX_12B       930u         /* 12.917 us/line (12-bit) */
#define PRO_VID_IMX461_MIN_VBLANK     32u
#define PRO_VID_UHS2_SAFE_MBPS_BYTES  250u         /* 250 MB/s realistic UHS-II V90 peak */

/* ============================================================================
 * 1. RAM-Only EEPROM Mirror Bitrate (500/600/720 Mbps) & VUI Controller
 * ========================================================================== */

typedef enum {
    PRO_VBR_STOCK_400M = 0u,  /* Restore exact stock 400/200/100/50 Mbps */
    PRO_VBR_500M       = 1u,  /* 500M (400M slot) / 300M (200M slot) */
    PRO_VBR_600M       = 2u,  /* 600M (400M slot) / 350M (200M slot) */
    PRO_VBR_720M       = 3u,  /* 720M (400M slot) / 400M (200M slot) */
    PRO_VBR_TIER_COUNT = 4u
} ProVideoBitrateTier;

/* NOTE: Order matches k_vui_triplets[] in pro_video_modes_accel.c:319.
 * DO NOT renumber without updating k_vui_triplets[]. To interoperate with
 * canonical menu-ordered PRO_FMT_VUI_* (pro_format_hooks.h), use the
 * conversion helpers below (pro_vui_to_fmt_vui / pro_vui_from_fmt_vui). */
typedef enum {
    PRO_VUI_STOCK          = 0u,  /* Exact stock EEPROM (1, 6, 6) */
    PRO_VUI_BT709          = 1u,  /* ITU-R BT.709 (1, 1, 1) */
    PRO_VUI_HLG_BT2020     = 2u,  /* HLG BT.2020 (9, 18, 9) */
    PRO_VUI_FLOG2_BT2020   = 3u,  /* OpenLog-14 / BT.2020 NCL (9, 2, 9) */
    PRO_VUI_FLOG2C_WIDE    = 4u,  /* OpenLog-15 / Wide Gamut C (2, 2, 9) */
    PRO_VUI_PRESET_COUNT   = 5u
} ProVideoVuiPreset;

/* Canonical menu-ordered aliases matching PRO_FMT_VUI_* (pro_format_hooks.h) */
#define PRO_VUI_FMT_STOCK          0u
#define PRO_VUI_FMT_FLOG2          1u
#define PRO_VUI_FMT_FLOG2_C        2u
#define PRO_VUI_FMT_FLOG2_C_709VA  3u
#define PRO_VUI_FMT_HLG_BT2020     4u

static inline uint32_t pro_vui_to_fmt_vui(uint32_t vui_preset) {
    switch (vui_preset) {
        case PRO_VUI_HLG_BT2020:   return PRO_VUI_FMT_HLG_BT2020;
        case PRO_VUI_FLOG2_BT2020: return PRO_VUI_FMT_FLOG2;
        case PRO_VUI_FLOG2C_WIDE:  return PRO_VUI_FMT_FLOG2_C;
        default:                   return PRO_VUI_FMT_STOCK;
    }
}

static inline uint32_t pro_vui_from_fmt_vui(uint32_t fmt_vui) {
    switch (fmt_vui) {
        case PRO_VUI_FMT_FLOG2:         return PRO_VUI_FLOG2_BT2020;
        case PRO_VUI_FMT_FLOG2_C:
        case PRO_VUI_FMT_FLOG2_C_709VA: return PRO_VUI_FLOG2C_WIDE;
        case PRO_VUI_FMT_HLG_BT2020:    return PRO_VUI_HLG_BT2020;
        default:                        return PRO_VUI_STOCK;
    }
}

typedef struct {
    uint8_t  br_saved_valid;
    uint8_t  vui_saved_valid;
    uint8_t  rc_cap_saved_valid;
    uint8_t  active_br_tier;
    uint8_t  active_vui_preset;
    uint8_t  unlock_all_400m;
    uint8_t  pad[2];
    uint32_t peak_bits_per_frame_4k; /* Recommended MVE type=23 cap (70M..90M) */
    volatile uint32_t *rc_cap_4k_insns; /* Optional 2-word ptr to 0x0233B60C (MOVW/MOVT r2) */
    uint32_t orig_rc_cap_insns[2];      /* Saved stock 0x0233B60C..0x0233B610 instructions */
    uint8_t  orig_br_bytes[PRO_VID_EE_BR_TOTAL_BYTES];
    uint8_t  orig_vui_bytes[PRO_VID_EE_VUI_TOTAL_BYTES];
} ProVideoEepromState;

void     pro_vid_ee_init(ProVideoEepromState *st);
uint32_t pro_vid_ee_validate_mirror(const uint8_t *eeprom_mirror, uint32_t mirror_size);
uint32_t pro_vid_ee_is_stock_bitrate(const uint8_t *eeprom_mirror, uint32_t mirror_size);

/* Optionally bind the 2-instruction 4K peak RC cap site (0x0233B60C..0x0233B610).
 * When bound, pro_vid_ee_apply_bitrate / pro_vid_ee_restore_all atomically patch
 * and restore MOVW/MOVT r2 with D-cache clean + I-cache invalidate. */
uint32_t pro_vid_ee_bind_rc_cap_4k(ProVideoEepromState *st, volatile uint32_t *insn_pair);

uint32_t pro_vid_ee_apply_bitrate(
    ProVideoEepromState *st,
    uint8_t *eeprom_mirror,
    uint32_t mirror_size,
    uint32_t tier,
    uint32_t unlock_200m_to_400m
);

uint32_t pro_vid_ee_apply_vui(
    ProVideoEepromState *st,
    uint8_t *eeprom_mirror,
    uint32_t mirror_size,
    uint32_t vui_preset
);

uint32_t pro_vid_ee_restore_all(
    ProVideoEepromState *st,
    uint8_t *eeprom_mirror,
    uint32_t mirror_size
);

/* ============================================================================
 * 2. All Feasible Unlocked Record Mode Configs + Silicon Physics Validator
 * ========================================================================== */

typedef enum {
    PRO_VCODEC_H265_10B_420    = 0u,  /* Mali-V61 0xFFE00000 (Y0L2 0x121) */
    PRO_VCODEC_H264_8B_420     = 1u,  /* Mali-V61 0xFFE00000 (NV12 0x201) */
    PRO_VCODEC_HW_MJPEG_8B_422 = 2u,  /* XP4 HW jpeg-codec 0xFFFA0000 (YyCbCr422) */
    PRO_VCODEC_RAW_12B_PACKED  = 3u,  /* 12b RAW DNG 12-bit big-endian packed */
    PRO_VCODEC_RAW_10B_LOSSLESS= 4u   /* Fast 10-bit Bayer DPCM + Golomb-Rice */
} ProVideoCodecKind;

typedef enum {
    PRO_VMODE_OPEN_GATE_3840x2880_30P = 0u,
    PRO_VMODE_OPEN_GATE_2880x2160_30P = 1u,
    PRO_VMODE_SCOPE_3840x1440_60P     = 2u,
    PRO_VMODE_25K_2560x1440_60P       = 3u,
    PRO_VMODE_FHD_1920x1080_75P       = 4u,
    PRO_VMODE_HD_1280x720_120P        = 5u,
    PRO_VMODE_MJPEG_4K_30P_422        = 6u,
    PRO_VMODE_MJPEG_FHD_60P_422       = 7u,
    PRO_VMODE_RAW_FHD_12B_30P         = 8u,
    PRO_VMODE_RAW_38K_10B_LOSSLESS    = 9u,
    PRO_VMODE_COUNT                   = 10u
} ProVideoModeId;

typedef struct {
    uint8_t  mode_id;
    uint8_t  codec_kind;         /* ProVideoCodecKind */
    uint8_t  imx461_slot;        /* Stock IMX461 slot (5/8/12/15) or 0xFF=custom VMAX */
    uint8_t  sensor_bit_depth;   /* 8 / 10 / 12 */
    uint8_t  chroma_422;         /* 0=4:2:0 or Bayer RAW, 1=4:2:2 */
    uint8_t  v61_bit_depth_flag; /* 0=8b (0x201), 1=10b (0x121) */
    uint16_t width;
    uint16_t height;
    uint16_t sensor_active_lines;
    uint32_t max_milli_fps;      /* e.g. 30000 = 30.000 fps, 59940 = 59.940 fps */
    uint32_t default_mbps;       /* Target bitrate in Mbps (or est. MB/s * 8) */
    uint32_t est_card_mb_per_s;  /* Estimated sustained SD write MB/s */
} ProVideoModeSpec;

/* Returns pointer to static spec for mode_id < PRO_VMODE_COUNT, else NULL. */
const ProVideoModeSpec *pro_vmode_get_spec(uint32_t mode_id);

/*
 * Verify any candidate ProVideoModeSpec against IMX461 row-readout physics
 * (11.08 us/line 10b, 12.92 us/line 12b), Mali-V61 silicon limits (<=4096x4096,
 * <=497M px/s, 4:2:0 only), HW JPEG limits (<=300M px/s), and UHS-II V90 limits.
 * Returns 1 if hardware-feasible, 0 if silicon/physics-blocked!
 */
uint32_t pro_vmode_validate_physics(const ProVideoModeSpec *spec);

/*
 * Calculate custom IMX461 10-bit VMAX register value (HMAX=798 @ 72 MHz) for
 * arbitrary (active_lines, milli_fps). Returns 0 if physically impossible
 * (e.g. 4K60 or 1080p120 where required VMAX < active_lines + 32!).
 */
uint32_t pro_imx461_calc_vmax_10b(uint32_t active_lines, uint32_t milli_fps);

/* ============================================================================
 * 3. HW `jpeg-codec` (0xFFFA0000) 8-bit 4:2:2 Motion-JPEG ALL-I Engine
 * ========================================================================== */

typedef struct {
    uint16_t width;
    uint16_t height;
    uint16_t pitch;              /* Multiple of 8 pixels */
    uint8_t  quality;            /* 50..98 */
    uint8_t  dma_banks;          /* [1:0]=src_bank (0xFFF4A740), [3:2]=dst_bank (0xFFF4A744) */
    uint32_t src_pa;             /* Packed YyCbCr422 [Y0,Y1,Cb,Cr] (low 32 bits) */
    uint32_t dst_pa;             /* Bitstream output PA (low 32 bits) */
    uint32_t dst_limit_bytes;    /* Max JPEG frame bytes */
    uint32_t qtable_words[32];   /* Exact 32x u32 words written to 0xFFFA008C */
} ProHwMjpegJob;

/* Build standard IJG-scaled luma+chroma quantization tables (32x u32 for +0x8c). */
void pro_mjpeg_build_qtables(uint32_t quality, uint32_t out_words[32]);

/* Prepare & validate a 4:2:2 HW jpeg-codec job; returns 1 if valid, 0 if invalid. */
uint32_t pro_mjpeg_prepare_job(
    ProHwMjpegJob *job,
    uint16_t width,
    uint16_t height,
    uint32_t quality,
    uint32_t src_pa,
    uint32_t dst_pa,
    uint32_t dst_limit_bytes
);

/* Configure upper-SDRAM DMA bank bits [33:32] for source (0xFFF4A740) and dest (0xFFF4A744). */
void pro_mjpeg_set_dma_banks(ProHwMjpegJob *job, uint8_t src_bank, uint8_t dst_bank);

/* ARMv7 Cortex-A7 64-byte line D-cache clean/invalidate helpers for HW DMA buffers. */
void pro_vid_dma_dcache_clean(const void *addr, uint32_t len);
void pro_vid_dma_dcache_inv(void *addr, uint32_t len);

/* Program XP4 HW jpeg-codec MMIO (0xFFFA0000) with explicit READY & RESET polls
 * plus dual source/dest bank registers (0xFFF4A740 / 0xFFF4A744). */
uint32_t pro_mjpeg_program_hw_ex(
    volatile uint32_t *jpeg_mmio,
    volatile uint32_t *src_bank_reg,
    volatile uint32_t *dst_bank_reg,
    const ProHwMjpegJob *job,
    uint32_t reset_poll_iters
);

/* Program XP4 HW jpeg-codec MMIO (0xFFFA0000) + memtype (0xFFF4A744) per contract. */
uint32_t pro_mjpeg_program_hw(
    volatile uint32_t *jpeg_mmio,
    volatile uint32_t *memtype_reg,
    const ProHwMjpegJob *job
);

/* Write a 16-byte MJPEG frame envelope header (magic 'MJPG', frame_idx, bytes, W, H). */
uint32_t pro_mjpeg_write_frame_hdr(
    uint8_t *dst,
    uint32_t dst_cap,
    uint32_t frame_idx,
    uint32_t jpeg_bytes,
    uint16_t width,
    uint16_t height
);

/* ============================================================================
 * 4. Internal 10-bit & 12-bit RAW Video Frame Encoders / Decoders
 * ========================================================================== */

/* 12b RAW DNG 12-bit big-endian packed row (2 pixels -> 3 bytes; width must be even). */
uint32_t pro_raw12_pack_row(
    const uint16_t *src_px,
    uint32_t width,
    uint8_t *dst,
    uint32_t dst_cap
);

uint32_t pro_raw12_unpack_row(
    const uint8_t *src,
    uint32_t src_bytes,
    uint16_t *dst_px,
    uint32_t width
);

/*
 * Fast 10-bit Bayer Lossless DPCM + Adaptive Golomb-Rice Compressor / Decompressor
 * (Bit-exact for all 10-bit values 0..1023; targets 3.8K 10-bit RAW @ ~155-194 MB/s).
 * Header: 16 bytes ('FR10', width, height, payload_bytes, flags).
 * Returns total encoded bytes (>0) on success, 0 on error or buffer overflow.
 */
#define PRO_RAW10_MAGIC 0x30315246u  /* 'FR10' */
#define PRO_RAW10_HDR_BYTES 16u

uint32_t pro_raw10_dpcm_rice_compress(
    const uint16_t *src_bayer10,
    uint32_t width,
    uint32_t height,
    uint8_t *dst,
    uint32_t dst_cap
);

uint32_t pro_raw10_dpcm_rice_decompress(
    const uint8_t *src,
    uint32_t src_bytes,
    uint16_t *dst_bayer10,
    uint32_t max_pixels,
    uint32_t *out_width,
    uint32_t *out_height
);

#endif /* GFX100S_PRO_VIDEO_MODES_ACCEL_H */

/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro v0.1 — Open-Standard Cinema Log Curve Engine & SD /LOG/ Loader
 *
 * Generates real-time 10-bit 1D LUTs, XP4 16x16x16 12-bit hardware 3D LUTs
 * (`0x00880000` / `0xFFF60000` / `0xFFF90000`), XP4 RECC/LV ISP tone-stage
 * structs (`0x029EA134 + 0x44` / `0xFFF68300..84C8`), and matching ITU-T H.265
 * VUI triplets (handed to the encoder and the clip header by pro_format_hooks.c).
 *
 * Built-In Open-Standard Profiles (zero third-party marks):
 *   1. ACEScct (S-2016-001)      (AP1)          VUI (2, 2, 2)
 *   2. HLG BT.2020 (BT.2100)     (BT.2020)      VUI (9, 18, 9)
 *   3. OpenLog-14                (BT.2020)      VUI (9, 2, 9)
 *   4. OpenLog-15                (Wide-Gamut)   VUI (2, 2, 2)
 *   5. OpenLog-12 (Rec709-Knee)  (BT.709)       VUI (1, 2, 1)
 *   6. Parametric CineLog        (BT.2020)      VUI (9, 2, 9)
 *
 * User-Loaded SD Card Profiles (`A:\LOG\*.flog`, "FLOG" v1 binary):
 *   - 32-byte header (magic, version, kind, VUI triplet, payload_len,
 *     payload CRC32, linear_max, mid_grey/black metadata, header CRC32)
 *   - kind=1 (PARAM):     56-byte parametric curve (a,b,c,d,cut,gain,offset,
 *                         name[24], log_base) -> total 88 bytes
 *   - kind=2 (LUT1D_10B): 2,048-byte raw 1024 x u16 LE [0..1023] -> total 2,080 B
 *   - kind=3 (LUT1D_12B): 2,048-byte raw 1024 x u16 LE [0..4095] -> total 2,080 B
 *
 * Verified GFX100S v2.13 Hardware / Firmware Sites:
 *   - 0x017F1C8C : 4 stock 16^3 12-bit 3D LUTs (stride 0x8000 = 32 KiB)
 *   - 0x011D5DD0 : stock_get_3d_lut_ptr(void **out, u32 lut_id)
 *   - 0x011D5E14 : stock_get_3d_lut_count(void) -> 4
 *   - 0x0219907C : stock_film_sim_to_lut_id(ctx, is_lv, *bypass, *lut_id)
 *   - 0x011D1D10 : RECC tone stage packer (0x011D1CAC -> 0x029EA134 + slot*308)
 *   - 0xFFF68300 : Live-View Tone CCM (6w Q10) + 0xFFF68400 (widths + 3x16w)
 *   - 0xFFF86204 : RECC Tone CCM (6w Q10) + 0xFFF8621C (widths + 3x16w)
 *   - 0x018C3CF0 : RW SDRAM EEPROM mirror ptr (+0x08EB3..0x08EC4 = 18 B VUI)
 *
 * Strictly freestanding ARMv7 Cortex-A7 VFPv4-D16:
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31/Q8..Q15
 *   - ZERO libm / libc / *UND* (self-contained minimax log2f + sqrtf)
 *   - ZERO 64-bit EABI division, ZERO dynamic allocation, ZERO flash/BKUP writes
 */

#ifndef PRO_CINEMA_LOG_LUTS_H
#define PRO_CINEMA_LOG_LUTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PRO_LOG_GRID_DIM            16u
#define PRO_LOG_NODE_COUNT          4096u   /* 16 * 16 * 16 */
#define PRO_LOG_3DLUT_BYTES         32768u  /* 4096 * 4 * sizeof(uint16_t) */
#define PRO_LOG_1DLUT_LEN           1024u   /* 10-bit code space */
#define PRO_LOG_TONE_KNOTS          16u
#define PRO_LOG_MAX_LINEAR_DEFAULT  16.0f

/* SD /LOG/<name>.flog v1 Binary Container Constants */
#define PRO_LOG_SD_MAGIC            0x474F4C46u /* "FLOG" little-endian */
#define PRO_LOG_SD_VERSION          1u
#define PRO_LOG_SD_HDR_BYTES        32u
#define PRO_LOG_SD_PARAM_BYTES      56u
#define PRO_LOG_SD_LUT1D_BYTES      2048u       /* 1024 * sizeof(uint16_t) */
#define PRO_LOG_SD_FLAG_MONOTONIC   0x01u
#define PRO_LOG_SD_NAME_MAX         24u

typedef enum {
    PRO_LOG_SD_KIND_PARAM     = 1u, /* 56 B parametric descriptor -> 88 B total */
    PRO_LOG_SD_KIND_LUT1D_10B = 2u, /* 2,048 B u16 LE [0..1023]   -> 2,080 B */
    PRO_LOG_SD_KIND_LUT1D_12B = 3u  /* 2,048 B u16 LE [0..4095]   -> 2,080 B */
} ProSdLogKind;

typedef enum {
    PRO_LOG_BASE_LOG10 = 0u,
    PRO_LOG_BASE_LOG2  = 1u,
    PRO_LOG_BASE_LN    = 2u
} ProLogBase;

typedef enum {
    PRO_LOG_NONE         = 0u, /* Stock passthrough */
    PRO_LOG_ACESCCT      = 1u, /* ACEScct S-2016-001 (AP1) */
    PRO_LOG_HLG_BT2020   = 2u, /* ITU-R BT.2100 HLG (BT.2020) */
    PRO_LOG_OPENLOG_14   = 3u, /* OpenLog-14 (BT.2020) */
    PRO_LOG_OPENLOG_15   = 4u, /* OpenLog-15 (Wide-Gamut) */
    PRO_LOG_OPENLOG_12   = 5u, /* OpenLog-12 Rec709-Knee (BT.709) */
    PRO_LOG_PARAMETRIC   = 6u, /* Parametric CineLog (BT.2020) */
    PRO_LOG_COUNT        = 7u
} ProCinemaLogProfile;

typedef struct {
    const char *name;
    uint8_t     vui_primaries;
    uint8_t     vui_transfer;
    uint8_t     vui_matrix;
    uint8_t     pad0;
    float       linear_max;      /* Scene-linear peak mapped to grid index 15 */
    uint16_t    mid_grey_10b;    /* Expected 18% grey code in [0..1023] */
    uint16_t    black_code_10b;  /* Expected 0.0 linear code in [0..1023] */
    int16_t     ccm_q10[9];      /* BT.2020 -> target gamut, row sums == 1024 */
} ProCinemaLogSpec;

/* Parsed user-loaded SD /LOG/<name>.flog profile (zero heap, caller-allocated) */
typedef struct {
    char     name[PRO_LOG_SD_NAME_MAX];
    uint8_t  valid;
    uint8_t  kind;           /* ProSdLogKind */
    uint8_t  vui_primaries;
    uint8_t  vui_transfer;
    uint8_t  vui_matrix;
    uint8_t  log_base;       /* ProLogBase (kind=PARAM) */
    uint16_t mid_grey_10b;
    uint16_t black_code_10b;
    uint16_t pad0;
    float    linear_max;
    float    a, b, c, d, cut, gain, offset;
    uint16_t lut1d_10b[PRO_LOG_1DLUT_LEN]; /* Exact 10-bit code space [0..1023] */
} ProSdLogProfile;

/* Exact XP4 ISP Tone Stage payload (RECC 0x029EA134+0x44 / LV 0xFFF68300..84C8) */
typedef struct {
    uint32_t ccm_packed[6];          /* 6 words: pairs of signed Q10 CCM entries */
    uint32_t widths[2];              /* 2 words: piecewise-linear knot widths */
    uint32_t curve_r[16];            /* 16 words: 12-bit R tone knots (0..4095) */
    uint32_t curve_g[16];            /* 16 words: 12-bit G tone knots (0..4095) */
    uint32_t curve_b[16];            /* 16 words: 12-bit B tone knots (0..4095) */
} ProIspToneStage16;

/* Query static spec metadata (returns NULL for NONE or out-of-range) */
static inline ProCinemaLogProfile pro_log_menu_profile(uint32_t menu_val) {
    switch (menu_val) {
        case 1u: return PRO_LOG_ACESCCT;
        case 2u: return PRO_LOG_OPENLOG_14;
        case 3u: return PRO_LOG_OPENLOG_15;
        case 4u: return PRO_LOG_HLG_BT2020;
        case 5u: return PRO_LOG_OPENLOG_12;
        case 6u: return PRO_LOG_PARAMETRIC;
        default: return PRO_LOG_NONE;
    }
}

const ProCinemaLogSpec *pro_log_get_spec(ProCinemaLogProfile profile);

/* Query matching ITU-T H.265 VUI triplet (returns 0 on NONE/invalid, 1 on OK) */
uint32_t pro_log_get_vui(ProCinemaLogProfile profile,
                         uint8_t *out_prim, uint8_t *out_xfer, uint8_t *out_mat);

/* Self-contained VFPv4-D16 float log2 (no libm, <1e-6 error on [1e-6, 1e4]) */
float pro_log_fast_log2f(float x);

/* IEEE-802.3 CRC32 (table-free, zero .rodata bloat, zero libc) */
uint32_t pro_log_crc32(const uint8_t *data, uint32_t len);

/* Evaluate exact normalized [0..1] built-in OETF for scene-linear x */
float pro_log_eval_oetf(ProCinemaLogProfile profile, float x_linear);

/* Evaluate exact 10-bit code [0..1023] for scene-linear x */
uint16_t pro_log_eval_10b(ProCinemaLogProfile profile, float x_linear);

/* Build monotonic 1024-entry 10-bit 1D transfer LUT over [0..spec->linear_max] */
uint32_t pro_log_build_lut1d_10b(ProCinemaLogProfile profile,
                                 uint16_t out_10b[PRO_LOG_1DLUT_LEN]);

/* Build XP4 16x16x16 12-bit hardware 3D LUT (u16[4096*4], 32 KiB, drop-in for
 * 0x00880000 / 0xFFF60000 / 0xFFF90000). Includes 3x3 target gamut CCM + OETF.
 * If clean_dcache != 0 on ARMv7, executes DCCMVAC + DSB SY. */
uint32_t pro_log_build_hw_3dlut_12b(ProCinemaLogProfile profile,
                                    uint16_t *out_lut_4096x4,
                                    uint32_t clean_dcache);

/* Pack exact XP4 RECC / Live-View 16-knot ISP tone stage (CCM + widths + curves) */
uint32_t pro_log_pack_isp_tone_stage(ProCinemaLogProfile profile,
                                     ProIspToneStage16 *out_stage);

/* Apply profile's H.265 VUI triplet into RW SDRAM EEPROM mirror bytes (18 B @ +0x08EB3).
 * Never touches Flash/BKUP/ALL_RO. Caller provides mirror pointer & length check. */
uint32_t pro_log_write_vui_eeprom_mirror(ProCinemaLogProfile profile,
                                         uint8_t *ee_vui_18b,
                                         uint32_t ee_vui_len);

/* Parse & CRC-verify a user-loaded SD `/LOG/<name>.flog` v1 binary into `*out`.
 * Supports parametric descriptors (88 B total) and raw 1024xu16 10b/12b LUTs
 * (2,080 B total). Returns 1 on success, 0 on any format/CRC/range error. */
uint32_t pro_log_parse_sd_profile(const uint8_t *buf, uint32_t len,
                                  ProSdLogProfile *out);

/* Build XP4 16x16x16 12-bit hardware 3D LUT directly from a parsed SD profile. */
uint32_t pro_log_sd_build_hw_3dlut_12b(const ProSdLogProfile *sd,
                                       uint16_t *out_lut_4096x4,
                                       uint32_t clean_dcache);

/* Write a parsed SD profile's H.265 VUI triplet into the 18 B RW EEPROM mirror. */
uint32_t pro_log_sd_write_vui_eeprom_mirror(const ProSdLogProfile *sd,
                                            uint8_t *ee_vui_18b,
                                            uint32_t ee_vui_len);

#ifdef __cplusplus
}
#endif

#endif /* PRO_CINEMA_LOG_LUTS_H */

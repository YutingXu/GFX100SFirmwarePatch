/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_FORMAT_HOOKS_H
#define GFX100S_PRO_FORMAT_HOOKS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * GFX100S 2.13 Live Format Hooks (Fail-Open, VFPv4-D16 Safe, Zero BKUP/Flash)
 *
 * Live format hooks for:
 *   1. HW LSRAW Compact (~45 MB) & Fast (~56 MB) RAF (`0x02297B64`)
 *      - Sole BL caller: 0x02298544. exp_orig = 0xE92D4BF0.
 *      - Post-wrapper preserves exact stock descriptor fill; never forces
 *        12-bit packing onto a 14-bit or 16-bit IMX461 readout buffer.
 *   2. Movie 500 / 600 / 720 Mbps H.265/All-I + VUI (OpenLog-14 / OpenLog-15 / HLG)
 *      - 4K peak RC cap hook (`0x0233B60C`, exp_orig = 0xE3A02D76 -> 70/75/90M).
 *      - Colour tags of a log clip at the two places where stock reads its own
 *        (`0x0233B64C` encoder, `0x0233E408` clip header). Stock's parameter
 *        copy (`*(u8**)0x018C3CF0`) is never written: stock's service functions
 *        save the whole copy to flash.
 *   3. Experimental JPEG Q98 / Q99 presets at 0x0229CF8C. The normal
 *      11648x7768 still path uses profile class 1, key 5. Copy just the
 *      primary record and change its seed. All byte budgets remain stock.
 *
 * ZERO NEON / D16..D31, ZERO libc / *UND*, ZERO 64-bit EABI div, ZERO flash
 * or BKUP writes, ZERO runtime writes to ALL_RO 0x02000000..0x02500000.
 * ========================================================================== */

/* Verified GFX100S 2.13 Hook Addresses & Expected Original Opcodes */
#define PRO_FMT_HOOK_LSRAW_CFG_ADDR         0x02297B64u
#define PRO_FMT_HOOK_LSRAW_CFG_RESUME       0x02297B68u
#define PRO_FMT_HOOK_LSRAW_CFG_ORIG         0xE92D4BF0u /* push {r4-r9,r11,lr} */

#define PRO_FMT_HOOK_VID_RC_CAP_4K_ADDR     0x0233B60Cu
#define PRO_FMT_HOOK_VID_RC_CAP_4K_RESUME   0x0233B614u
#define PRO_FMT_HOOK_VID_RC_CAP_4K_ORIG     0xE3A02D76u /* mov r2, #7552 (0x1d80) */

#define PRO_FMT_HOOK_JPEG_PARAM_BL_ADDR     0x0229CF8Cu
#define PRO_FMT_HOOK_JPEG_PARAM_BL_ORIG     0xEB02146Du /* bl 0x02322148 -> 0x042F4DE8 */
#define PRO_FMT_FN_JPEG_RC_PARAM_GET        0x042F4DE8u

#define PRO_FMT_HOOK_JPEG_HARD_CAP_ADDR     0x0233C7DCu
#define PRO_FMT_HOOK_JPEG_HARD_CAP_RESUME   0x0233C7E0u
#define PRO_FMT_HOOK_JPEG_HARD_CAP_ORIG     0xE1A03083u /* lsl r3, r3, #1 */

/* Verified GFX100S 2.13 v11 Movie Bitrate / Open Gate 4:3 / High-FPS Hooks */
#define PRO_FMT_HOOK_VID_BITRATE_BPS_ADDR   0x0233D678u
#define PRO_FMT_HOOK_VID_BITRATE_BPS_RESUME 0x0233D67Cu
#define PRO_FMT_HOOK_VID_BITRATE_BPS_ORIG   0xE1A03503u /* lsl r3, r3, #10 */

#define PRO_FMT_HOOK_VID_RC_CAP_FHD_ADDR    0x0233B63Cu
#define PRO_FMT_HOOK_VID_RC_CAP_FHD_RESUME  0x0233B644u
#define PRO_FMT_HOOK_VID_RC_CAP_FHD_ORIG    0xE3072355u /* movw r2, #0x7355 */

#define PRO_FMT_HOOK_MOV_POST_CFG_ADDR      0x0233D6E8u
#define PRO_FMT_HOOK_MOV_POST_CFG_RESUME    0x0233D6ECu
#define PRO_FMT_HOOK_MOV_POST_CFG_ORIG      0xE5C32AA4u /* strb r2, [r3, #0xaa4] */

#define PRO_FMT_HOOK_MOV_ROW_LOOKUP_ADDR    0x0233D78Cu
#define PRO_FMT_HOOK_MOV_ROW_LOOKUP_ORIG    0xE8BD8830u /* pop {r4, r5, r11, pc} */

#define PRO_FMT_HOOK_MOV_MVE_FPS_ADDR       0x0233B438u
#define PRO_FMT_HOOK_MOV_MVE_FPS_RESUME     0x0233B43Cu
#define PRO_FMT_HOOK_MOV_MVE_FPS_ORIG       0xE2843903u /* add r3, r4, #49152 */

#define PRO_FMT_HOOK_MOV_WH_WIDTH_ADDR      0x012DAED4u
#define PRO_FMT_HOOK_MOV_WH_WIDTH_RESUME    0x012DAED8u
#define PRO_FMT_HOOK_MOV_WH_WIDTH_ORIG      0xE52DB004u /* str r11, [sp, #-4]! */

#define PRO_FMT_HOOK_MOV_WH_HEIGHT_ADDR     0x012DB044u
#define PRO_FMT_HOOK_MOV_WH_HEIGHT_RESUME   0x012DB048u
#define PRO_FMT_HOOK_MOV_WH_HEIGHT_ORIG     0xE52DB004u /* str r11, [sp, #-4]! */

#define PRO_FMT_HOOK_IMX461_MODE_SET_ADDR   0x02509964u
#define PRO_FMT_HOOK_IMX461_MODE_SET_RESUME 0x02509968u
#define PRO_FMT_HOOK_IMX461_MODE_SET_ORIG   0xE92D4870u /* push {r4, r5, r6, r11, lr} */

/* v12.9 Uninstalled sensor experiments */
#define PRO_FMT_HOOK_IMX461_SHADOW_ADDR     0x024FCE84u /* bl 0x024FC180 inside 0x024FCCD8 */
#define PRO_FMT_HOOK_IMX461_SHADOW_ORIG     0xEBFFFCBDu
#define PRO_FMT_HOOK_STILL_REQ_SEL_ADDR     0x0239BB00u /* master still req_id selector */
#define PRO_FMT_HOOK_STILL_REQ_SEL_RESUME   0x0239BB04u
#define PRO_FMT_HOOK_STILL_REQ_SEL_ORIG     0xE92D48F0u /* push {r4, r5, r6, r7, r11, lr} */
#define PRO_FMT_HOOK_ES_FPS_TIMER_ADDR      0x022EE280u /* bl 0x01296C04 inside 0x022ED668 */
#define PRO_FMT_HOOK_ES_FPS_TIMER_ORIG      0xEBBEA25Fu

#define PRO_FMT_TOTAL_HOOK_COUNT            12u

/* Verified RW SDRAM EEPROM Mirror Pointer & Geometry */
#define PRO_FMT_EEPROM_PTR_ADDR             0x018C3CF0u /* *(u8**) -> 0x04E08000 */
#define PRO_FMT_EEPROM_MIRROR_SIZE          0x00072000u /* 466,944 B stock mirror */
#define PRO_FMT_EE_BR_BASE                  0x08E86u
#define PRO_FMT_EE_BR_BYTES                 24u         /* 0x08E86..0x08E9D */
#define PRO_FMT_EE_VUI_BASE                 0x08EB3u
#define PRO_FMT_EE_VUI_BYTES                18u         /* 0x08EB3..0x08EC4 */

/* Menu IDs (verified exact match with ProMenuId in pro_native_menus.h) */
#define PRO_FMT_MENU_ID_JPEG_HDR            2u  /* PRO_MENU_PRO_JPEG_HDR */
#define PRO_FMT_MENU_ID_RAW_REC             3u  /* PRO_MENU_FAST_COMPACT_RAW */
#define PRO_FMT_MENU_ID_RECORD_MODE         24u /* PRO_MENU_PRO_RECORD_MODE */
#define PRO_FMT_MENU_ID_VID_BITRATE         25u /* PRO_MENU_PRO_VID_BITRATE */
#define PRO_FMT_MENU_ID_OPEN_GATE_43        26u /* PRO_MENU_OPEN_GATE_43 */
#define PRO_FMT_MENU_ID_FLOG2_GAMUT         27u /* PRO_MENU_FLOG2_GAMUT */

/* LSRAW Modes & HW Constants (match pro_sensor_dr_shutter.h) */
#define PRO_FMT_LSRAW_MODE_STOCK            0u
#define PRO_FMT_LSRAW_MODE_FAST_12B         1u /* 0x21 under 0x5E5 -> ~56 MB */
#define PRO_FMT_LSRAW_MODE_COMPACT_14B      2u /* 0x20 under 0x5E5 -> ~45 MB */

#define PRO_FMT_LSRAW_BITMODE_12B           0u
#define PRO_FMT_LSRAW_BITMODE_14B           1u
#define PRO_FMT_LSRAW_BITMODE_16B           2u

#define PRO_FMT_LSRAW_BUDGET_14B_COMPACT    1824u /* ~45 MB lossy 14-bit RAF */
#define PRO_FMT_LSRAW_BUDGET_16B_COMPACT    2304u /* ~56 MB lossy 16-bit RAF (75% of stock 3072) */
#define PRO_FMT_LSRAW_BUDGET_12B_FAST       2304u /* ~56 MB lossy 12-bit/14-bit/16-bit RAF */
#define PRO_FMT_LSRAW_BUDGET_HW_MAX         16383u

/* Video Bitrate Tiers (match PRO_MENU_PRO_VID_BITRATE 0..3 + low bitrates 4..5) */
#define PRO_FMT_VBR_STOCK                   0u
#define PRO_FMT_VBR_500M                    1u
#define PRO_FMT_VBR_600M                    2u
#define PRO_FMT_VBR_720M                    3u
#define PRO_FMT_VBR_50M                     4u /* 0x23 under 0x40B: 50 Mbps H.265 10-bit */
#define PRO_FMT_VBR_75M                     5u /* 0x24 under 0x40B: 75 Mbps H.265 10-bit */
#define PRO_FMT_VBR_COUNT                   6u

#define PRO_FMT_VID_RC_CAP_STOCK            70000000u /* 0x042C1D80 (8.75 MB/frame) */
#define PRO_FMT_VID_RC_CAP_500M             70000000u
#define PRO_FMT_VID_RC_CAP_600M             75000000u /* 9.375 MB/frame */
#define PRO_FMT_VID_RC_CAP_720M             90000000u /* 11.25 MB/frame */
#define PRO_FMT_VID_RC_CAP_50M              6250000u  /* 50M / 8 */
#define PRO_FMT_VID_RC_CAP_75M              9375000u  /* 75M / 8 */

#define PRO_FMT_VID_RC_CAP_FHD_STOCK        13333333u /* 0x00CB7355 (1.67 MB/frame) */
#define PRO_FMT_VID_RC_CAP_FHD_500M         35000000u
#define PRO_FMT_VID_RC_CAP_FHD_600M         45000000u
#define PRO_FMT_VID_RC_CAP_FHD_720M         60000000u
#define PRO_FMT_VID_RC_CAP_FHD_50M          6250000u
#define PRO_FMT_VID_RC_CAP_FHD_75M          9375000u

#define PRO_FMT_VID_BPS_500M                500000000u
#define PRO_FMT_VID_BPS_600M                600000000u
#define PRO_FMT_VID_BPS_720M                720000000u
#define PRO_FMT_VID_BPS_50M                 50000000u
#define PRO_FMT_VID_BPS_75M                 75000000u

/* Open Gate 4:3 & 1:1 Crop 4K modes */
#define PRO_FMT_OG_OFF                      0u /* Stock 16:9 / 17:9 */
#define PRO_FMT_OG_4K_3840x2880             1u /* 3840x2880 4:3 candidate, untested */
#define PRO_FMT_OG_29K_2880x2160            2u /* 2880x2160 4:3 candidate, invalid borders on 2.13 */
#define PRO_FMT_OG_4K_CROP_1TO1             3u /* S03 3840x2160 1:1 experiment, disabled */

/* Candidate IDs only. A sensor slot is insufficient to establish movie timing. */
#define PRO_FMT_HFPS_OFF                    0u /* Stock 23.98..59.94p */
#define PRO_FMT_HFPS_1080P75                1u /* 1920x1080 @ 75p, malformed MOV and stop failure on 2.13 */
#define PRO_FMT_HFPS_720P120                2u /* 1280x720 @ 120p, untested */

/* Reasons the current movie pipeline cannot accept a late request substitution. */
#define PRO_FMT_MOV_REJECT_MODE             (1u << 0) /* Unknown or conflicting modes */
#define PRO_FMT_MOV_REJECT_CLASS            (1u << 1) /* Not a class-3 movie request */
#define PRO_FMT_MOV_REJECT_LAYOUT           (1u << 2) /* Incompatible input width or recorder layout */
#define PRO_FMT_MOV_REJECT_INPUT_WIDTH      PRO_FMT_MOV_REJECT_LAYOUT /* Original diagnostic name */
#define PRO_FMT_MOV_REJECT_WINDOW           (1u << 3) /* Active window smaller than destination */
#define PRO_FMT_MOV_REJECT_RATE             (1u << 4) /* No matching recorder and MVE selectors */
#define PRO_FMT_MOV_REJECT_ASPECT           (1u << 5) /* No 4:3 movie ISP crop mapping */

/* Detailed Open Gate admission failures, independent of the shared reason bits. */
#define PRO_FMT_MOV_BUF_RAW                 (1u << 0)
#define PRO_FMT_MOV_BUF_PROCESSING          (1u << 1)
#define PRO_FMT_MOV_BUF_OUTPUT              (1u << 2)
#define PRO_FMT_MOV_BUF_CROP                (1u << 3)
#define PRO_FMT_MOV_BUF_INVALID             (1u << 4)

/* Verified stock IMX461 req_ids in 0x0283EE98 / 0x028DE98C */
#define PRO_FMT_IMX461_REQ_S0_MIN           1u   /* Slot 0: 16-bit 102MP still (1..20) */
#define PRO_FMT_IMX461_REQ_S0_MAX           20u
#define PRO_FMT_IMX461_REQ_S1_MIN           21u  /* Slot 1: 14-bit 102MP still (21..40) */
#define PRO_FMT_IMX461_REQ_S1_MAX           40u
#define PRO_FMT_IMX461_REQ_S2_MIN           41u  /* Slot 2: 12-bit 102MP still (41..60, 115 ms / 8.70 fps) */
#define PRO_FMT_IMX461_REQ_S2_MAX           60u
#define PRO_FMT_IMX461_REQ_S3_MIN           61u  /* Slot 3: 1:1 full-width strip, 6364 rows (61..80) */
#define PRO_FMT_IMX461_REQ_S3_MAX           80u
#define PRO_FMT_IMX461_REQ_4K_MIN           81u
#define PRO_FMT_IMX461_REQ_4K_MAX           110u
#define PRO_FMT_IMX461_REQ_4K_MOV_MIN       91u  /* b2=3 4K movie req_ids (S5/S6/S7) */
#define PRO_FMT_IMX461_REQ_FHD60_MIN        111u
#define PRO_FMT_IMX461_REQ_FHD60_MAX        121u
#define PRO_FMT_IMX461_REQ_SLOT8_OG30       161u /* Slot 8:  3920x2912 @ 30.22p (HMAX=798, VMAX=2986) */
#define PRO_FMT_IMX461_REQ_S4_CROP_BASE     160u /* Legacy S04 reference, the crop helper uses S03 */
#define PRO_FMT_IMX461_CROP4K_VSTART        0x0D17u /* 1273 + (6364 - 2208) / 2 */
#define PRO_FMT_IMX461_CROP4K_VSIZE         2208u /* 2160 plus 24 rows per side */
#define PRO_FMT_IMX461_CROP4K_OFF_X         3968u /* Center in padded 11776, optical origin unverified */
#define PRO_FMT_IMX461_CROP4K_MAX_FPS_X100  3000u /* Experiment target, no measured cadence */
#define PRO_FMT_IMX461_SLOT_TBL_ADDR        0x028DFC4Cu /* Master 25 x 255 x 8 B table (NEVER mutate!) */
#define PRO_FMT_IMX461_SLOT_BYTES           2040u       /* 255 x {u32 reg, u32 val} */
#define PRO_FMT_IMX461_SHADOW_BASE_ADDR     0x02FEDED0u /* 0x02FED698 + 0x838 RW shadow table */
#define PRO_FMT_ES_SHUTTER_PURE_ES          3u          /* [r4+0x368] at 0x022EE280: 0=MS, 1/2=EFCS, 3=ES */
#define PRO_FMT_THERMAL_THROTTLE_ADDR       0x038E6D44u /* u32 bitmask: 0 = cool / no overheat */
#define PRO_FMT_IMX461_REQ_SLOT16_85P       140u /* S16, class 2, active rectangle 1553x583 */
#define PRO_FMT_IMX461_REQ_SLOT18_140P      204u /* S18, class 5, active rectangle 3882x582 */

/* Fixed .pro_shared_state tail (0x0089E000..0x0089E10F) — ZERO shift of v10.3-v10.6 symbols! */
#define PRO_FMT_MOV_EXT_STATE_ADDR          0x0089E000u
#define PRO_FMT_MOV_DIAG_ADDR               0x0089E0B8u /* Appended after the original CoW rows */
#define PRO_FMT_MOV_BUFFER_DIAG_ADDR        0x0089E0F0u
#define PRO_FMT_TAIL_VID_BR_MODE_ADDR       0x0089E100u /* 0 or 0x20..0x24 (500/600/720/50/75M under 0x40B) */
#define PRO_FMT_TAIL_MOV_PIX_MODE_ADDR      0x0089E101u /* 0 or 0x20..0x21 (4K 4:3 OG / 2.9K 4:3 under 0x406) */
#define PRO_FMT_TAIL_MOV_FPS_MODE_ADDR      0x0089E102u /* 0 or 0x20..0x21 (75P / 120P under 0x408) */
#define PRO_FMT_TAIL_MOV_FMT_MODE_ADDR      0x0089E103u /* 0 or 0x20..0x21 (MJPEG 4:2:2 / 12b RAW DNG 12b under 0x40D) */

/* Native FILE FORMAT (0x40D) modes */
#define PRO_FMT_FILE_STOCK                  0u /* Stock H.264/H.265 MOV/MP4 */
#define PRO_FMT_FILE_MJPEG_422              1u /* 0x20: MOV MJPEG 4:2:2 (HW 0xFFFA0000) */
#define PRO_FMT_FILE_CINEMADNG_12B          2u /* 0x21: 12b RAW DNG 12b RAW */

/* Video VUI Presets (0..3 match PRO_MENU_FLOG2_GAMUT; 4 = explicit HLG BT.2020) */
#define PRO_FMT_VUI_STOCK                   0u /* Restore original bytes (1, 6, 6) */
#define PRO_FMT_VUI_FLOG2                   1u /* (9, 2, 9) BT.2020 / OpenLog-14 */
#define PRO_FMT_VUI_FLOG2_C                 2u /* (2, 2, 9) Wide Gamut C / OpenLog-15 */
#define PRO_FMT_VUI_FLOG2_C_709VA           3u /* (2, 2, 9) OpenLog-15 + Rec.709 VA */
#define PRO_FMT_VUI_HLG_BT2020              4u /* (9, 18, 9) BT.2020 / ARIB STD-B67 */
#define PRO_FMT_VUI_COUNT                   5u

/* Convert between canonical PRO_FMT_VUI_* (menu order) and legacy PRO_VUI_*
 * (pro_video_modes_accel.h k_vui_triplets order: 0=STOCK, 1=BT709, 2=HLG, 3=FLOG2, 4=FLOG2C). */
static inline uint32_t pro_fmt_vui_to_vmode_vui(uint32_t fmt_vui) {
    switch (fmt_vui) {
        case PRO_FMT_VUI_FLOG2:       return 3u; /* PRO_VUI_FLOG2_BT2020 */
        case PRO_FMT_VUI_FLOG2_C:
        case PRO_FMT_VUI_FLOG2_C_709VA: return 4u; /* PRO_VUI_FLOG2C_WIDE */
        case PRO_FMT_VUI_HLG_BT2020:  return 2u; /* PRO_VUI_HLG_BT2020 */
        default:                      return 0u; /* PRO_VUI_STOCK */
    }
}

static inline uint32_t pro_fmt_vui_from_vmode_vui(uint32_t vmode_vui) {
    switch (vmode_vui) {
        case 2u: /* PRO_VUI_HLG_BT2020 */   return PRO_FMT_VUI_HLG_BT2020;
        case 3u: /* PRO_VUI_FLOG2_BT2020 */ return PRO_FMT_VUI_FLOG2;
        case 4u: /* PRO_VUI_FLOG2C_WIDE */  return PRO_FMT_VUI_FLOG2_C;
        default:                            return PRO_FMT_VUI_STOCK;
    }
}

/* Pro JPEG Q98/Q99 Modes (match PRO_MENU_PRO_JPEG_HDR 0..5) */
#define PRO_FMT_JPEG_STOCK                  0u
#define PRO_FMT_JPEG_ULTRA_Q98              1u
#define PRO_FMT_JPEG_MAX_Q99                2u
#define PRO_FMT_JPEG_ULTRA_HDR              3u
#define PRO_FMT_JPEG_HLG_HIF                4u
#define PRO_FMT_JPEG_PQ_HIF            5u

/* Table step = max(1, base * seed >> 10), so a SMALLER seed is finer. The base is the usual JPEG
 * table, so 41 is its 4 percent (quality 98) and 20 its 2 percent (quality 99). Stock uses 31 for
 * SUPER FINE, 80 for FINE and 200 for NORMAL: about 98.5, 96 and 90. */
#define PRO_FMT_JPEG_Q98_INIT               41u
#define PRO_FMT_JPEG_Q99_INIT               20u
#define PRO_FMT_JPEG_PRIMARY                0x03ADFD7Cu   /* 80 bytes per picture size */
#define PRO_FMT_JPEG_SECONDARY              0x03ADF2FCu   /* 48 bytes per picture size */
#define PRO_FMT_JPEG_COW_SLOTS              8u
#define PRO_FMT_MOV_ROW_COW_SLOTS           2u /* Power-of-2 ring inside 256 B tail @ 0x0089E000 */

/* Exact GFX100S 2.13 lsraw_cfg descriptor prefix (0x02A1D6A8) */
typedef struct {
    uint8_t  lossless;     /* +0x00: 1=lossless, 0=lossy */
    uint8_t  pad01;        /* +0x01 */
    uint8_t  bit_mode;     /* +0x02: 0=12b, 1=14b, 2=16b */
    uint8_t  pad03;        /* +0x03 */
    uint32_t words_04[7];  /* +0x04..+0x1F */
    uint32_t budget_even;  /* +0x20: 0xFFFA2098[29:16] */
    uint32_t budget_odd;   /* +0x24: 0xFFFA2098[13:0] */
} ProFmtLsrawDesc;

/* Exact GFX100S 2.13 20-byte JPEG RC entry (0x03ADFD7C) */
typedef struct {
    uint32_t q_init;       /* +0x00 */
    uint32_t cur_limit;    /* +0x04 */
    uint32_t alpha_q10;    /* +0x08 */
    uint32_t reserved_0c;  /* +0x0C */
    uint32_t limit_bytes;  /* +0x10 */
} ProFmtJpegRcParam20;

typedef struct {
    uint32_t hook_addr;
    uint32_t resume_addr;
    uint32_t tramp_addr;
    uint32_t exp_orig;
    uint8_t  is_bl;
    uint8_t  pad[3];
} ProFmtHookDesc;

typedef struct {
    uint8_t  override_active;   /* 1=use explicit cfg fields below; 0=read weak menu getters */
    uint8_t  lsraw_mode;        /* PRO_FMT_LSRAW_MODE_* */
    uint8_t  vid_bitrate_tier;  /* PRO_FMT_VBR_* */
    uint8_t  vid_vui_preset;    /* PRO_FMT_VUI_* */
    uint8_t  jpeg_hdr_mode;     /* PRO_FMT_JPEG_* */
    uint8_t  unlock_200m_400m;  /* 1=raise 200M slot to 400M */
    uint8_t  pad[2];
} ProFmtManualCfg;

typedef struct {
    uint32_t lsraw_calls;
    uint32_t lsraw_compact_applied;
    uint32_t lsraw_fast_12b_applied;
    uint32_t lsraw_fast_14b_fallback;
    uint32_t lsraw_guard_skips;

    uint32_t vid_rc_cap_calls;
    uint32_t vid_rc_cap_overrides;
    uint32_t clip_tags_encoder;     /* clips whose encoder got our tags */
    uint32_t clip_tags_header;      /* header boxes that got our tags */
    uint32_t clip_tags_last;        /* the log choice of the last such clip */
    uint32_t clip_tags_unused[4];   /* keeps the fields below in place */

    uint32_t jpeg_param_calls;
    uint32_t jpeg_cow_applied;
    uint32_t jpeg_cow_q98;
    uint32_t jpeg_cow_q99;
    uint32_t jpeg_hard_cap_clamps;
    uint32_t jpeg_hard_cap_passthrough;
} ProFmtTelemetry;

/* v11 Extended Movie State (fixed tail @ 0x0089E000 -> ZERO ABI shift!) */
typedef struct {
    uint8_t  override_active;   /* 1=use manual open_gate/high_fps below; 0=read menu */
    uint8_t  open_gate_mode;    /* PRO_FMT_OG_* */
    uint8_t  high_fps_mode;     /* PRO_FMT_HFPS_* */
    uint8_t  crop4k_s4_armed;   /* Legacy field name for manual S03 shadow tests */
} ProFmtMovieExtManualCfg;

typedef struct {
    uint32_t vid_bps_calls;
    uint32_t vid_bps_overrides;
    uint32_t vid_rc_cap_fhd_calls;
    uint32_t vid_rc_cap_fhd_overrides;
    uint32_t mov_post_cfg_calls;
    uint32_t mov_post_cfg_overrides;
    uint32_t mov_row_calls;
    uint32_t mov_row_overrides;
    uint32_t mov_mve_fps_calls;
    uint32_t mov_mve_fps_overrides;
    uint32_t mov_wh_overrides;
    uint32_t imx461_slot_remaps;
} ProFmtMovieExtTelem;

typedef struct {
    uint8_t raw[64];
} ProFmtMovRow64;

/* Worst full-pitch byte shortfalls across the stock movie rings. An unknown
 * layout has UINT32_MAX in the affected field. No addresses are published. */
typedef struct {
    uint32_t flags;
    uint32_t raw_shortfall;
    uint32_t processing_shortfall;
    uint32_t output_shortfall;
} ProFmtMovieBufferAudit;

/* Independent last observations, not a per-frame snapshot. All fields are
 * aligned words so a diagnostic reader can sample each one atomically. */
typedef struct {
    uint32_t rejected_requests;
    uint32_t fallback_calls;
    uint32_t last_rejection; /* og | (hf << 8) | (reason bits << 16) */
    uint32_t sensor_request;
    uint32_t encoder_wh;    /* width | (height << 16) */
    uint32_t encoder_fps100;
    uint32_t mve_fps_q16;
    uint32_t row_selectors; /* high-speed flag, res, aspect, rate, low byte first */
    uint32_t movie_clock;
    uint32_t video_clock;
    uint32_t sample_delta;
    uint32_t samples_per_chunk;
    uint32_t audio_samples_per_chunk;
    uint32_t recorder_selectors; /* ctx+0x8E2 | (ctx+0x8E3 << 8) */
    ProFmtMovieBufferAudit buffers;
} ProFmtMovieDiagnostics;

/* Lifecycle & Config */
extern ProFmtTelemetry g_fmt_telem;
void pro_format_hooks_init(void);
void pro_format_hooks_set_manual_cfg(const ProFmtManualCfg *cfg);
void pro_format_hooks_clear_manual_cfg(void);
void pro_format_hooks_set_movie_ext_cfg(const ProFmtMovieExtManualCfg *cfg);
void pro_format_hooks_clear_movie_ext_cfg(void);
const ProFmtTelemetry *pro_format_hooks_telemetry(void);
const ProFmtMovieExtTelem *pro_format_hooks_movie_ext_telemetry(void);
const ProFmtMovieDiagnostics *pro_format_movie_diagnostics(void);

/* Zero means the stock path can accept the request. The menu calls check_request
 * on commit to record a rejection. Predicates use the side-effect-free query. */
uint32_t pro_format_movie_reject_reason(uint32_t og, uint32_t hf);
uint32_t pro_format_movie_check_request(uint32_t og, uint32_t hf);

#ifdef PRO_FEATURE_TESTS
/* Static geometry and rejection bits only. Never queries or changes gate
 * readiness, the pool directory, configuration or recording diagnostics. */
typedef struct {
    uint32_t target_wh, active_wh, request;
} ProFmtMovieStaticCandidate;
uint32_t pro_format_movie_static_candidate(uint32_t og, uint32_t hf,
                                            ProFmtMovieStaticCandidate *info);
#endif

/* Offline candidate only. A coherent row does not arm any sensor or recorder. */
uint32_t pro_format_movie_prepare_row(ProFmtMovRow64 *out, const uint8_t *stock_row64,
                                      uint32_t og, uint32_t hf);

/* 1. LSRAW post-cfg hook (called by gfx_pro_tramp_lsraw_cfg after stock 0x02297B64) */
void gfx_pro_lsraw_post_cfg_hook(void *ctx, uint32_t stock_lossy, ProFmtLsrawDesc *desc);

/* 2. Video 4K RC cap hook (called by gfx_pro_tramp_vid_rc_cap_4k @ 0x0233B60C) */
uint32_t gfx_pro_vid_rc_cap_4k_hook(void);

/* 2b. Colour tags of a log clip. 0 = no log curve, stock uses its own. */
uint32_t gfx_pro_clip_tags_encoder(uint32_t dst[3]);
uint32_t gfx_pro_clip_tags_header(uint8_t *box, uint32_t code);

/* 3. JPEG profile selection and the legacy thumbnail pass-through. */
uint32_t gfx_pro_jpeg_rc_cow_hook(uint32_t selector, uint32_t width, uint32_t height,
                                  uint32_t image_class, uint32_t quality,
                                  ProFmtJpegRcParam20 **out_param, const void *secondary);
uint32_t gfx_pro_jpeg_hard_cap_hook(const ProFmtJpegRcParam20 *param,
                                    uint32_t stock_limit_bytes);

/* 4. v11 Movie Bitrate / Open Gate 4:3 / High-FPS Hooks */
uint32_t gfx_pro_vid_bitrate_bps_hook(uint32_t stock_kibps, uint32_t is_hs);
uint32_t gfx_pro_vid_rc_cap_fhd_hook(void);
void gfx_pro_mov_mode_post_cfg_hook(void *enc_cfg, const uint8_t *row64);
const uint8_t *gfx_pro_mov_row_lookup_hook(const uint8_t *stock_row64);
void gfx_pro_mov_mve_fps_hook(uint32_t res_code, volatile uint32_t *mve_fps_q16);
uint32_t gfx_pro_mov_wh_hook(uint32_t is_height,
                             uint32_t res_code,
                             uint32_t aspect_code,
                             uint32_t *out_dim);
void gfx_pro_imx461_mode_set_hook(uint8_t *sensor_req);
uint32_t pro_format_get_file_format_mode(void);
void pro_format_crop4k_set_s4_armed(uint8_t armed);
/* out_req_id identifies the source table. Only the 4K movie requests
 * 91..110 are eligible to receive the experimental shadow. */
uint32_t pro_format_crop4k_get_sensor_cfg(uint8_t *out_req_id,
                                          uint16_t *out_vsize,
                                          uint16_t *out_off_x);

/* 5. v12.9 Uninstalled sensor experiments */
uint32_t pro_format_imx461_apply_crop4k_shadow(uint32_t req_id,
                                               uint32_t *shadow_base,
                                               const uint32_t *s03_src);
void gfx_pro_imx461_shadow_patch_hook(uint32_t req_id);
uint32_t gfx_pro_still_req_select_hook(uint32_t stock_req_id,
                                       const void *ctx,
                                       uint32_t is_movie);
uint32_t gfx_pro_es_fps_timer_hook(uint32_t stock_ms,
                                   uint32_t shutter_type,
                                   uint32_t thermal_flags);

#if defined(__arm__)
void gfx_pro_tramp_lsraw_cfg(void);
void gfx_pro_tramp_vid_rc_cap_4k(void);
uint32_t gfx_pro_tramp_jpeg_rc_param_get(uint32_t selector, uint32_t width, uint32_t height,
                                          uint32_t image_class, uint32_t quality, uint32_t aux,
                                          ProFmtJpegRcParam20 **primary, void **secondary, void **flags);
void gfx_pro_tramp_jpeg_hard_cap(void);
void gfx_pro_tramp_vid_bitrate_bps(void);
void gfx_pro_tramp_vid_rc_cap_fhd(void);
void gfx_pro_tramp_mov_mode_post_cfg(void);
void gfx_pro_tramp_mov_row_lookup(void);
void gfx_pro_tramp_mov_mve_fps(void);
void gfx_pro_tramp_mov_wh_width(void);
void gfx_pro_tramp_mov_wh_height(void);
void gfx_pro_tramp_imx461_mode_set(void);
void gfx_pro_tramp_imx461_shadow_patch(void);
void gfx_pro_tramp_still_req_select(void);
void gfx_pro_tramp_es_fps_timer(void);
uint32_t gfx_pro_format_hooks_get_hooks(ProFmtHookDesc *out_hooks, uint32_t max_hooks);
#endif

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_FORMAT_HOOKS_H */

/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro v0.1 — Timecode Engine (RTC Auto-Jam, QuickTime `tmcd`,
 * SMPTE 12M LTC Biphase-Mark Audio Encoder & EVF/Top-LCD Telemetry Bridge)
 *
 * Verified GFX100S v2.13 Firmware Sites (`stock v2.13 RAM`):
 *   - 0x0151A420 : TIME CODE SETTING menu (MyMenu twin 0x0151F210; MOVIE[17] 0x01555220)
 *       * COUNT UP              (dgrp=0x430, UI_SETP 1072): 0x01555308 / 0x01555328
 *       * DROP FRAME            (dgrp=0x431, UI_SETP 1073): 0x015554D8 / 0x015554F8
 *       * TIMECODE DISPLAY      (dgrp=0x425, UI_SETP 1061): 0x015553F0 / 0x01555410
 *       * HDMI TIME CODE OUTPUT (dgrp=0x432, UI_SETP 1074): 0x015555C0 / 0x015555E0
 *       * START TIME SETTING    (dgrp=0x426/0x427, UI_SETP 1062/1063): 0x01557F88/A8/68
 *   - 0x011ACFEC : QuickTime `.MOV` `tmcd` atom writer (descriptor @ 0x01594990..0x015950A0)
 *   - 0x012106C4 : RTC datetime getter (`void fn(u8 dt[6])` -> 0x01211D84, TZ-adjusted;
 *                  raw 6B RTC cache @ 0x018796B8 `[yy,mm,dd,hh,min,sec]`)
 *   - 0x020B12F8 : Live TC getter (`u32 fn(u16 hhmmssff[4])` -> 0x021F92C8)
 *   - 0x02F3BDEC : Movie recorder singleton ptr (`+0xF94`=queued, `+0xF98`=frame,
 *                  `+0xF9C`=last frame of the day, `+0xFA4`=flags, 0x040000 at 29.97 DF)
 *   - 0x01C9844E : Mode mirror (`0x01C97EB8+0x596`: [COUNTUP, DROPFRAME, HDMI])
 *   - 0x01CBF024 : TC source mode (`0x01CBEB70+0x4B4`: 1=RTC FreeRun, 2=Manual Start)
 *   - 0x01CC5DB8 : graphicHdmiSetTc*() return code (`0x01CC5B70+0x248`, 0=OK; NOT live TC)
 *   - 0x01253298 : HDMI TC enable setter (`void fn(u8 en)`, writes 0x01C05A68)
 *   - 0x01178708 : graphicHdmiSetTcRecRun() / 0x01178868 graphicHdmiSetTimeCode()
 *
 * Strictly freestanding ARMv7 Cortex-A7:
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31 / VFP
 *   - ZERO libc / *UND*, ZERO 64-bit EABI division, ZERO flash/BKUP writes
 */

#ifndef PRO_TIMECODE_SYNC_H
#define PRO_TIMECODE_SYNC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Verified GFX100S v2.13 Timecode UI_SETP IDs & Menu Tables */
#define PRO_TC_UI_SETP_DISP              1061u /* 0x425 */
#define PRO_TC_UI_SETP_RECTIME_SET       1062u /* 0x426 */
#define PRO_TC_UI_SETP_RECTIME           1063u /* 0x427 */
#define PRO_TC_UI_SETP_RECTIME_HOUR      1064u /* 0x428 */
#define PRO_TC_UI_SETP_RECTIME_MIN       1065u /* 0x429 */
#define PRO_TC_UI_SETP_RECTIME_SEC       1066u /* 0x42A */
#define PRO_TC_UI_SETP_RECTIME_FRAME     1067u /* 0x42B */
#define PRO_TC_UI_SETP_COUNTUP           1072u /* 0x430 (0=REC RUN, 1=FREE RUN) */
#define PRO_TC_UI_SETP_DROPFRAME         1073u /* 0x431 (0=OFF/NDF, 1=ON/DF) */
#define PRO_TC_UI_SETP_HDMI              1074u /* 0x432 */

#define PRO_TC_TBL_SETTING_PARENT        0x0151A420u
#define PRO_TC_TBL_COUNTUP               0x01555308u
#define PRO_TC_TBL_DISP                  0x015553F0u
#define PRO_TC_TBL_DROPFRAME             0x015554D8u
#define PRO_TC_TBL_HDMI                  0x015555C0u
#define PRO_TC_TBL_START_TIME            0x01557F88u
#define PRO_TC_FN_TMCD_WRITER            0x011ACFECu
#define PRO_TC_FN_RTC_GET                0x012106C4u /* void fn(u8 dt[6]) TZ-adjusted */
#define PRO_TC_FN_LIVE_TC_GET            0x020B12F8u /* u32 fn(u16 hhmmssff[4]) */
#define PRO_TC_FN_HDMI_TC_SET_EN         0x01253298u /* void fn(u8 en) */

#define PRO_TC_ADDR_RTC_RAW6             0x018796B8u /* [yy,mm,dd,hh,min,sec] */
#define PRO_TC_ADDR_TC_MODES             0x01C9844Eu /* [COUNTUP,DROPFRAME,HDMI] */
#define PRO_TC_ADDR_TC_SRC_MODE          0x01CBF024u /* 1=RTC FreeRun, 2=Manual */
#define PRO_TC_ADDR_HDMI_TC_RC           0x01CC5DB8u /* graphicHdmiSetTc*() rc */
#define PRO_TC_ADDR_RECMVR_PTR           0x02F3BDECu /* *(u8**) movie rec ctx */

/* SMPTE 12M LTC Constants */
#define PRO_TC_LTC_BITS                  80u
#define PRO_TC_LTC_SYNC_WORD             0x3FFDu /* bits 64..79 (0011 1111 1111 1101) */
#define PRO_TC_LTC_S24_LEVEL_M18DBFS     1058500 /* -18 dBFS in signed 24-bit (+-8,388,607) */
#define PRO_TC_AUDIO_RATE_HZ             48000u

typedef enum {
    PRO_TC_FPS_24       = 0u, /* 24.000 / 23.976 NDF (2000 samp/frame @ 48 kHz) */
    PRO_TC_FPS_25       = 1u, /* 25.000 NDF          (1920 samp/frame @ 48 kHz) */
    PRO_TC_FPS_2997_DF  = 2u, /* 29.970 DF           (1600 samp/frame nominal) */
    PRO_TC_FPS_30       = 3u, /* 30.000 / 29.970 NDF (1600 samp/frame @ 48 kHz) */
    PRO_TC_FPS_COUNT    = 4u
} ProTcFpsMode;

typedef enum {
    PRO_TC_RUN_REC      = 0u,
    PRO_TC_RUN_FREE     = 1u
} ProTcRunMode;

typedef struct {
    uint8_t hh;         /* 0..23 */
    uint8_t mm;         /* 0..59 */
    uint8_t ss;         /* 0..59 */
    uint8_t ff;         /* 0..fps-1 */
    uint8_t fps_mode;   /* ProTcFpsMode */
    uint8_t drop_frame; /* 0=NDF, 1=DF (valid for PRO_TC_FPS_2997_DF) */
    uint8_t run_mode;   /* ProTcRunMode */
    uint8_t ltc_en;     /* 1=SMPTE LTC active on R channel */
} ProTimecode;

/* Live EVF/LCD & Top Sub-LCD telemetry snapshot */
typedef struct {
    ProTimecode tc;
    uint32_t    frame_num;      /* Exact QuickTime tmcd frame index */
    uint32_t    tmcd_be32;      /* Big-endian 4B tmcd sample word */
    uint32_t    rtc_jam_count;  /* Number of RTC auto-jams performed */
    uint32_t    ltc_frames_out; /* LTC frames encoded to LPCM R channel */
    char        text[16];       /* "HH:MM:SS:FF" or "HH:MM:SS;FF\0" */
} ProTcTelem;

/* 10-byte exact SMPTE 12M 80-bit LTC frame */
typedef struct {
    uint8_t bits[10]; /* bit k is (bits[k>>3] >> (k&7)) & 1, k=0..79 */
} ProLtcFrame80;

/* Persistent LTC biphase-mark modulator phase state */
typedef struct {
    int8_t   polarity;    /* +1 or -1 current waveform sign */
    uint8_t  bit_idx;     /* Next bit in [0..79] */
    uint16_t sub_idx;     /* Sample offset inside current frame */
} ProLtcModState;

/* Live runtime control block (zero-initialized = OFF / fail-open by default!) */
typedef struct {
    uint8_t  enabled;       /* 0 = OFF (default fail-open no-op) */
    uint8_t  auto_jam_req;  /* 1 = one-shot RTC TOD jam request (cleared after jam) */
    uint8_t  ltc_out_en;    /* 1 = render -18 dBFS LTC onto R channel in TSK_WAVE */
    uint8_t  fps_override;  /* 0xFF = auto from recmvr/stock, else ProTcFpsMode */
    uint32_t hdmi_tc_rc;    /* Last sampled 0x01CC5DB8 return code (0=OK) */
    uint32_t tick_count;    /* Number of live ticks processed */
} ProTcLiveCtrl;

/* Host-testable source pointers for pro_tc_live_tick_from() */
typedef struct {
    const uint8_t  *rtc_dt6;        /* [yy,mm,dd,hh,min,sec] (0x018796B8) */
    const uint32_t *hdmi_tc_rc;     /* graphicHdmiSetTc*() rc (0x01CC5DB8) */
    const uint8_t  *tc_mode_bytes3; /* [COUNTUP,DROPFRAME,HDMI] (0x01C9844E) */
    const uint8_t  *recmvr_base;    /* *(0x02F3BDEC) or NULL */
    uint32_t        rtc_ms;         /* sub-second ms [0..999] */
} ProTcLiveSources;

/* Exported .bss state (0-byte shift to existing .pro_shared_state!) */
extern ProTcTelem     g_pro_tc_telem;
extern ProTcLiveCtrl  g_pro_tc_live_ctrl;
extern ProLtcModState g_pro_tc_ltc_mod;

/* Frame rate helper (24, 25, 30) */
uint32_t pro_tc_fps_nominal(ProTcFpsMode fps_mode);

/* One-tap RTC Time-of-Day Free-Run Auto-Jam (handles 29.97 DF minute skips!) */
uint32_t pro_tc_jam_from_rtc(ProTimecode *tc,
                             uint32_t rtc_hh, uint32_t rtc_mm,
                             uint32_t rtc_ss, uint32_t rtc_ms,
                             ProTcFpsMode fps_mode, uint32_t run_mode);

/* Exact SMPTE frame advance (respects 24/25/30 NDF and 29.97 DF ;00/;01 skip) */
void pro_tc_advance_frame(ProTimecode *tc);

/* Bijective 24-hour frame-count <-> SMPTE TC (zero 64-bit div) */
uint32_t pro_tc_to_frame_count(const ProTimecode *tc);
uint32_t pro_tc_from_frame_count(uint32_t frame_num, ProTcFpsMode fps_mode,
                                 ProTimecode *out_tc);

/* QuickTime `.MOV` `tmcd` big-endian 32-bit sample word packer */
uint32_t pro_tc_pack_tmcd_be32(const ProTimecode *tc);

/* Format "HH:MM:SS:FF" (NDF) or "HH:MM:SS;FF" (DF) with zero libc */
uint32_t pro_tc_format_str(const ProTimecode *tc, char out16[16]);

/* Populate live EVF/LCD & Top Sub-LCD telemetry snapshot */
void pro_tc_update_telem(ProTcTelem *telem, const ProTimecode *tc);

/* SMPTE 12M 80-bit LTC Encoder (incl. DF flag + polarity correction + 0x3FFD sync) */
uint32_t pro_tc_ltc_encode_frame(const ProTimecode *tc, ProLtcFrame80 *out_ltc);

/* Render one frame of band-limited -18 dBFS biphase-mark LTC into the RIGHT channel
 * of packed 24-bit 48 kHz stereo LPCM (`n_stereo_frames` pairs, 6 bytes/pair).
 * Leaves LEFT microphone channel 100% untouched! */
uint32_t pro_tc_ltc_render_ch_s24le(const ProLtcFrame80 *ltc,
                                    ProTcFpsMode fps_mode,
                                    ProLtcModState *mod,
                                    uint8_t *lpcm_s24le_stereo,
                                    uint32_t max_stereo_frames);

/* Host-testable live tick core using injected source pointers (zero MMIO). */
uint32_t pro_tc_live_tick_from(const ProTcLiveSources *src,
                               ProTcLiveCtrl *ctrl,
                               ProTcTelem *telem);

/* 0 = stock passthrough, 1 = display, 2 = display + replace right channel. */
void gfx_pro_tc_set_menu_mode(uint32_t mode);
uint32_t gfx_pro_tc_ltc_requested(void);
/* Atomic LCD snapshot. Bit 31 marks valid HH MM SS FF bytes (MSB first). */
uint32_t gfx_pro_tc_display_word(void);

/* Fail-open live tick reading stock GFX100S 2.13 RAM (RTC cache 0x018796B8,
 * HDMI TC rc 0x01CC5DB8, modes 0x01C9844E, recmvr singleton 0x02F3BDEC).
 * Returns 0 immediately when g_pro_tc_live_ctrl.enabled == 0 (default OFF). */
uint32_t gfx_pro_tc_live_tick(void);

/* Fail-open TSK_WAVE helper: writes -18 dBFS SMPTE 12M LTC onto RIGHT channel
 * of packed 24-bit 48 kHz stereo LPCM ONLY when both enabled & ltc_out_en are
 * set. Leaves LEFT mic channel untouched. Returns samples rendered (0=OFF). */
uint32_t gfx_pro_tc_wave_ltc_apply(uint8_t *lpcm_s24le_stereo,
                                   uint32_t n_stereo_frames);

#ifdef __cplusplus
}
#endif

#endif /* PRO_TIMECODE_SYNC_H */

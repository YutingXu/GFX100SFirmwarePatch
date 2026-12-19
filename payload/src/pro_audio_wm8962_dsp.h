/*
 * GFX100S Pro Firmware Suite (v0.1) — WM8962 Hardware Codec RAM-Mirror Unlocks
 * & D0..D15-Safe NEON 24-bit 48 kHz LPCM Post-Capture DSP Engine.
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-Os -mfpu=vfpv3-d16 -mfloat-abi=softfp`):
 *   - ZERO D16..D31 / Q8..Q15 registers (ThreadX context-switch safe!)
 *   - ZERO libc / malloc / float / libm / __aeabi_ldivmod / __aeabi_uldivmod
 *   - ZERO flash / BKUP writes (all codec tuning writes strictly to volatile
 *     SDRAM EEPROM mirror `*(u8**)0x018C3CF0` or live WM8962 SPI registers,
 *     with full stock snapshot & restore!)
 *   - Strict DCCIMVAC on unaligned head/tail 64 B DMA cache lines
 *
 * Binary-verified GFX100S v2.13 addresses (`stock v2.13 RAM`):
 *   - Codec IC: Wolfson / Cirrus Logic WM8962 (R15=0x6243 @ 0x016dc8a0[0],
 *     4,133-word DSP2 firmware @ 0x016d880c, 127 EEPROM DSP2 params @ 0x016d840c)
 *   - Codec SPI RW driver:      0x01291ef8 (u16 reg, u16 *val) [129 callers]
 *   - Codec live DRC/DSP2 sync: 0x01295bbc (void)
 *   - TSK_AUDIO state struct:   0x01ca9670 (+0xf52 hp_vol, +0xf54 int_lvl,
 *     +0xf58 ext_lvl, +0xf5c limiter, +0xf5d wind, +0xf5e lowcut, +0xf64 mic/line)
 *   - SDRAM EEPROM mirror ptr:  0x018c3cf0 (dereferenced by 0x0129d2d8)
 *   - XP4 I2S0 (WM8962) MMIO:   0xfff4f000 | I2S1 (HDMI) MMIO: 0xfff78000
 *   - TSK_WAVE 24-bit LPCM hook:0x0129b7dc (720 stereo frames / 4,320 B @ 15.0 ms)
 *   - UI 20-bar meter callback: *(void(**)(u32 peak_r, u32 peak_l))0x018c29fc
 */

#ifndef GFX100S_PRO_AUDIO_WM8962_DSP_H
#define GFX100S_PRO_AUDIO_WM8962_DSP_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t  u8;
typedef int8_t   i8;
typedef uint16_t u16;
typedef int16_t  i16;
typedef uint32_t u32;
typedef int32_t  i32;
typedef uint64_t u64;
typedef int64_t  i64;

/* ============================================================================
 * 1. Verified GFX100S v2.13 Firmware & WM8962 Hardware Constants
 * ============================================================================ */

#define PRO_AUD_FW_CODEC_RW_ADDR        0x01291EF8u /* i32 wm8962_rw(u16 reg, u16 *val) — SPI bus 0, task-context ONLY (blocking loops!) */
#define PRO_AUD_FW_LIVE_SYNC_ADDR       0x01295BBCu /* void sync_with_cb(void (**cb_slot)(void)) — TAKES r0 PTR, DO NOT CALL AS void(void)! */
#define PRO_AUD_FW_APPLY_INT_GAIN_ADDR  0x01294934u /* void apply_int_gain_drc(i32 int_lvl) [-1..25], checks +0xF63==0 */
#define PRO_AUD_FW_APPLY_INT_WIND_ADDR  0x012944F4u /* void apply_int_wind_lowcut(void), checks +0xF5D/+0xF5E */
#define PRO_AUD_FW_APPLY_EXT_GAIN_ADDR  0x01294AF4u /* void apply_ext_gain_drc(i32 ext_lvl) [-1..25], checks +0xF63==1 */
#define PRO_AUD_FW_APPLY_EXT_WIND_ADDR  0x012946C4u /* void apply_ext_wind_lowcut(void), checks +0xF5D/+0xF5E */
#define PRO_AUD_FW_TSK_AUDIO_CTX_ADDR   0x01CA9670u /* TSK_AUDIO runtime struct */
#define PRO_AUD_FW_EEPROM_PTR_ADDR      0x018C3CF0u /* u8 ** -> writable SDRAM EEPROM mirror */
#define PRO_AUD_FW_METER_CB_PTR_ADDR    0x018C29FCu /* void (**cb)(u32 bar_r, u32 bar_l) */
#define PRO_AUD_FW_LPCM_HOOK_ADDR       0x0129B7DCu /* In-loop 24-bit packed stereo RX peak scan (NOT a function entry!) */
#define PRO_AUD_FW_I2S0_MMIO_BASE       0xFFF4F000u /* XP4 I2S0 (WM8962) */
#define PRO_AUD_FW_I2S1_MMIO_BASE       0xFFF78000u /* XP4 I2S1 (HDMI TX) */

/* Minimum valid SDRAM pointer floor on GFX100S (guards against uninit flags) */
#define PRO_AUD_MIN_VALID_SDRAM_PTR     0x00040000u

/* WM8962 silicon register map (16-bit addr, 16-bit data; bit 15 = SPI read) */
#define WM8962_REG_LEFT_INPUT_VOL       0x0000u /* [5:0] -23.25..+24.00 dB (0.75 dB/step), [8] IN_VU */
#define WM8962_REG_RIGHT_INPUT_VOL      0x0001u
#define WM8962_REG_HPOUTL_VOL           0x0002u /* [6:0] -68..+6 dB (1 dB/step), [8] HPOUT_VU */
#define WM8962_REG_HPOUTR_VOL           0x0003u
#define WM8962_REG_ADC_DAC_CTRL_1       0x0005u /* [3] DAC_MUTE (0x0008) */
#define WM8962_REG_AUDIO_IF_1           0x0009u /* 0x0301 = digital loopback ON, 0x0300 = OFF */
#define WM8962_REG_SW_RESET             0x000Fu /* Reset magic = 0x6243 */
#define WM8962_REG_ALC1                 0x0011u
#define WM8962_REG_ALC2                 0x0012u
#define WM8962_REG_ALC3                 0x0013u
#define WM8962_REG_NOISE_GATE           0x0014u
#define WM8962_REG_LEFT_ADC_VOL         0x0015u
#define WM8962_REG_RIGHT_ADC_VOL        0x0016u
#define WM8962_REG_PWR_MGMT_1           0x0019u
#define WM8962_REG_PWR_MGMT_2           0x001Au
#define WM8962_REG_INPUT_MIXER_1        0x001Fu /* 0x0003 = MIXINL_ENA | MIXINR_ENA */
#define WM8962_REG_ADD_CTRL_4           0x0030u /* MICBIAS / plug-in power */
#define WM8962_REG_ANALOGUE_HP_0        0x0045u /* 0x11 -> 0x33 -> 0x77 -> 0xFF ramp */
#define WM8962_REG_CHARGE_PUMP_1        0x0048u /* 0x0001 = CP_ENA */
#define WM8962_REG_HPMIX_CTRL_1         0x0063u /* R99  MIXER_ENABLES: [3:2] HPMIXL/R_ENA (0x0C), [1:0] SPKMIXL/R */
#define WM8962_REG_HPMIXL_1             0x0064u /* R100 HPMIXL routing: [8] MUTE, [5:4] DACL/R, [3] MIXINL */
#define WM8962_REG_HPMIXR_1             0x0065u /* R101 HPMIXR routing: [8] MUTE, [5:4] DACL/R, [2] MIXINR */
#define WM8962_REG_HPMIXL_VOL           0x0066u /* R102 HPMIXL vol: [2] MIXINL_TO_HPMIXL_VOL (0=0dB, 1=-6dB) */
#define WM8962_REG_HPMIXR_VOL           0x0067u /* R103 HPMIXR vol: [1] MIXINR_TO_HPMIXR_VOL (0=0dB, 1=-6dB) */
#define WM8962_REG_DRC_1                0x0114u /* R276 DRC1: [8] NG_ENA, [7] SIG_DET_MODE, [4] QR, [3] ANTICLIP, [2] ENA */
#define WM8962_REG_DRC_2                0x0115u /* R277 DRC2: [12:9] ATK, [8:5] DCY, [4:2] MIN_GAIN, [1:0] MAX_GAIN */
#define WM8962_REG_DRC_3                0x0116u /* R278 DRC3: Hi/Lo compressor slopes, NG/QR params */
#define WM8962_REG_DRC_4                0x0117u /* R279 DRC4: [10:5] KNEE_IP, [4:0] KNEE_OP (0.75 dB/step) */
#define WM8962_REG_DRC_5                0x0118u /* R280 DRC5: [9:5] KNEE2_IP, [4:0] KNEE2_OP */
#define WM8962_REG_DSP2_CTRL_4005       0x4005u /* DSP2 Wind-Noise & Low-Cut bitmask */

/* WM8962 Headphone Mixer bitfields (strictly R99..R103 — NEVER Speaker Mixers R105/107/109!) */
#define WM8962_HPMIX_ENA_MASK           0x000Cu /* R99  [3:2] HPMIXL_ENA | HPMIXR_ENA */
#define WM8962_HPMIX_MUTE_BIT           0x0100u /* R100/R101 [8] HPMIXL/R_MUTE */
#define WM8962_HPMIX_DAC_MASK           0x0030u /* R100/R101 [5:4] DACL/R_TO_HPMIX */
#define WM8962_MIXINL_TO_HPMIXL_BIT     0x0008u /* R100 [3] MIXINL -> HPMIXL */
#define WM8962_MIXINR_TO_HPMIXR_BIT     0x0004u /* R101 [2] MIXINR -> HPMIXR */
#define WM8962_MIXINL_HPMIXL_M6DB_BIT   0x0004u /* R102 [2] 0 = 0 dB, 1 = -6 dB */
#define WM8962_MIXINR_HPMIXR_M6DB_BIT   0x0002u /* R103 [1] 0 = 0 dB, 1 = -6 dB */

#define WM8962_READ_FLAG                0x8000u
#define WM8962_AIF1_DIGITAL_LOOPBACK_ON 0x0301u
#define WM8962_AIF1_DIGITAL_LOOPBACK_OFF 0x0300u
#define WM8962_DAC_MUTE_BIT             0x0008u
#define WM8962_IN_VU_BIT                0x0100u
#define WM8962_PGA_CODE_MAX             0x3Fu   /* +24.00 dB (64 steps x 0.75 dB) */
#define WM8962_PGA_CODE_0DB             0x1Fu   /*  0.00 dB */

/* Verified writable SDRAM EEPROM mirror offsets (base = *(u8**)0x018C3CF0) */
#define PRO_AUD_EEP_EXT_LINE_PGA_BASE   0x14440u /* 25 bytes (0x14440..0x14458) */
#define PRO_AUD_EEP_EXT_LINE_DRC4_BASE  0x1446Bu /* 25 bytes (0x1446B..0x14483) */
#define PRO_AUD_EEP_EXT_LINE_DRC_BASE   0x14484u /* 10 bytes (0x14484..0x1448D: DRC1..5) */
#define PRO_AUD_EEP_INT_DRC4_BASE       0x14508u /* 25 bytes (0x14508..0x14520) */
#define PRO_AUD_EEP_INT_DRC_BASE        0x14521u /* 15 bytes (0x14521..0x1452F: DRC1..5 + AUTO/LIM) */
#define PRO_AUD_EEP_EXT_MIC_PGA_BASE    0x14532u /* 25 bytes (0x14532..0x1454A) */
#define PRO_AUD_EEP_EXT_MIC_DRC4_BASE   0x1455Du /* 25 bytes (0x1455D..0x14575) */
#define PRO_AUD_EEP_EXT_MIC_DRC_BASE    0x14576u /* 10 bytes (0x14576..0x1457F: DRC1..5) */
#define PRO_AUD_EEP_HP_VOL_BASE         0x14589u /* 11 bytes (0x14589..0x14593) */
#define PRO_AUD_EEP_MIN_SIZE            0x146C0u /* Minimum EEPROM mirror size covering audio block */

#define PRO_AUD_GAIN_STEPS              25u
#define PRO_AUD_HP_VOL_STEPS            11u
#define PRO_AUD_METER_BARS              20u

/* Audio stream geometry (verified in TSK_WAVE @ 0x0129894c..0x012989b0) */
#define PRO_AUD_SAMPLE_RATE_HZ          48000u
#define PRO_AUD_DMA_BLOCK_FRAMES        720u    /* Exact 15.000 ms @ 48 kHz */
#define PRO_AUD_DMA_BLOCK_BYTES_24B     4320u   /* 720 * 6 bytes (packed 24-bit stereo) */
#define PRO_AUD_LOOKAHEAD_FRAMES        96u     /* Exact 2.000 ms @ 48 kHz */
#define PRO_AUD_LOOKAHEAD_RING_MASK     127u    /* Power-of-2 ring >= 96 */
#define PRO_AUD_LOOKAHEAD_RING_LEN      128u
#define PRO_AUD_LUFS_SHORT_BLOCKS       200u    /* 200 * 15 ms = 3,000.0 ms exact */
#define PRO_AUD_LUFS_MOMENTARY_BLOCKS   27u     /* 27 * 15 ms = 405.0 ms */

/* ============================================================================
 * 2. Configuration Enums & Hardware Abstraction Ops
 * ============================================================================ */

typedef enum {
    PRO_AUD_HPF_OFF    = 0u,
    PRO_AUD_HPF_60HZ   = 1u,
    PRO_AUD_HPF_80HZ   = 2u,
    PRO_AUD_HPF_100HZ  = 3u,
    PRO_AUD_HPF_120HZ  = 4u,
    PRO_AUD_HPF_160HZ  = 5u,
    PRO_AUD_HPF_COUNT  = 6u
} ProAudHpfMode;

typedef enum {
    PRO_AUD_SAFETY_OFF             = 0u, /* Standard stereo L/R */
    PRO_AUD_SAFETY_L_TO_R_M12DB    = 1u, /* Dual-Mono: R = L >> 2 (-12.04 dB safety track) */
    PRO_AUD_SAFETY_L_TO_R_M6DB     = 2u, /* Dual-Mono: R = L >> 1 (-6.02 dB safety track) */
    PRO_AUD_SAFETY_R_TO_L_M12DB    = 3u, /* Dual-Mono: L = R >> 2 (-12.04 dB safety track) */
    PRO_AUD_SAFETY_MONO_SUM        = 4u  /* Centered mono sum on both L & R */
} ProAudSafetyMode;

typedef enum {
    PRO_AUD_LIM_OFF                = 0u, /* Bit-exact passthrough (still runs meter) */
    PRO_AUD_LIM_M03_DBTP           = 1u, /* -0.3 dBTP brickwall (broadcast ceiling) */
    PRO_AUD_LIM_M10_DBTP           = 2u, /* -1.0 dBTP brickwall (streaming/cinema ceiling) */
    PRO_AUD_LIM_M30_DBTP           = 3u  /* -3.0 dBTP mastering safety ceiling */
} ProAudLimiterMode;

typedef enum {
    PRO_AUD_MON_STOCK_DIGITAL_LB   = 0u, /* Stock WM8962 R9=0x0301 (~1.5-2.0 ms) */
    PRO_AUD_MON_ANALOG_SIDETONE_0MS= 1u  /* Direct WM8962 analog HPMIX bypass (~0.0 ms) */
} ProAudMonitorMode;

/* Hardware callbacks (pass NULL for defaults, or mock in unit tests/Dynarmic) */
typedef i32  (*ProWm8962RwFn)(u16 reg, u16 *val);
typedef void (*ProWm8962SyncFn)(void);
typedef void (*ProAudMeterCbFn)(u32 bar_r, u32 bar_l);

typedef struct {
    u8             *eeprom_mirror;  /* Writable SDRAM EEPROM mirror base (0x018C3CF0) */
    u32             eeprom_size;    /* Mirror size in bytes (must be >= PRO_AUD_EEP_MIN_SIZE) */
    ProWm8962RwFn   codec_rw;       /* WM8962 SPI read/write (stock 0x01291ef8) */
    ProWm8962SyncFn live_sync;      /* Optional live DRC/DSP2 reload (stock 0x01295bbc) */
    ProAudMeterCbFn meter_cb;       /* Optional 20-bar UI meter callback */
} ProWm8962Ops;

/* ============================================================================
 * 3. WM8962 RAM-Mirror Snapshot & Live Unlock State (Zero Flash Writes!)
 * ============================================================================ */

#define PRO_AUD_SNAP_MAGIC              0x574D3839u /* "WM89" */

typedef struct {
    u32 magic;
    u8  snapshot_taken;
    u8  soft_knee_active;
    u8  fine_pga_active;
    u8  analog_sidetone_active;

    /* Saved stock SDRAM EEPROM mirror slices for exact 1-click restore */
    u8  stock_ext_mic_pga[PRO_AUD_GAIN_STEPS];
    u8  stock_ext_line_pga[PRO_AUD_GAIN_STEPS];
    u8  stock_int_drc4[PRO_AUD_GAIN_STEPS];
    u8  stock_ext_mic_drc4[PRO_AUD_GAIN_STEPS];
    u8  stock_ext_line_drc4[PRO_AUD_GAIN_STEPS];
    u8  stock_int_drc[15];
    u8  stock_ext_mic_drc[10];
    u8  stock_ext_line_drc[10];

    /* Saved stock WM8962 Headphone Mixer registers (R99..R103) for clickless restore */
    u16 stock_hpmix_ctrl1;   /* R99  (0x0063) MIXER_ENABLES */
    u16 stock_hpmixl_1;      /* R100 (0x0064) HPMIXL routing */
    u16 stock_hpmixr_1;      /* R101 (0x0065) HPMIXR routing */
    u16 stock_hpmixl_vol;    /* R102 (0x0066) HPMIXL volume */
    u16 stock_hpmixr_vol;    /* R103 (0x0067) HPMIXR volume */
    u8  stock_hpmix_saved;
    u8  pad0;
    u16 active_pga_code;     /* Last applied 0.75 dB PGA step (0..63) */
    u16 stock_audio_if1;     /* R9  (0x0009) AUDIO_IF_1 */
    u16 stock_input_mixer1;  /* R31 (0x001F) INPUT_MIXER_1 */
} ProWm8962UnlockState;

/* ============================================================================
 * 4. 24-bit LPCM Post-Capture DSP State & Telemetry
 * ============================================================================ */

typedef struct {
    u8 hpf_mode;            /* ProAudHpfMode (0=OFF, 1..5 = 60/80/100/120/160 Hz LR4) */
    u8 safety_mode;         /* ProAudSafetyMode (Dual-Mono -12 dB safety track, etc.) */
    u8 limiter_mode;        /* ProAudLimiterMode (2 ms lookahead true-peak brickwall) */
    u8 meter_enable;        /* 1 = compute True-Peak + BS.1770-4 LUFS + 20-bar UI */
    i16 limiter_release_ms; /* 30..500 ms smooth release (0 -> default 120 ms) */
    u16 pad0;
} ProAudioDspConfig;

typedef struct {
    i32 peak_l_lin;         /* 24-bit sample peak L (0..8388608) */
    i32 peak_r_lin;         /* 24-bit sample peak R (0..8388608) */
    i32 true_peak_l_lin;    /* 2x oversampled inter-sample true peak L */
    i32 true_peak_r_lin;    /* 2x oversampled inter-sample true peak R */
    i16 peak_l_dbfs_x10;    /* Sample peak L in tenths of dBFS (e.g. -60 = -6.0 dBFS) */
    i16 peak_r_dbfs_x10;    /* Sample peak R in tenths of dBFS */
    i16 true_peak_l_dbtp_x10; /* True peak L in tenths of dBTP */
    i16 true_peak_r_dbtp_x10; /* True peak R in tenths of dBTP */
    i16 lufs_momentary_x10; /* BS.1770-4 400 ms Momentary LUFS x10 (e.g. -230 = -23.0) */
    i16 lufs_short_term_x10;/* BS.1770-4 3.0 s Short-Term LUFS x10 */
    i16 gain_reduction_db_x10; /* Current limiter GR in tenths of dB (<= 0, e.g. -35 = -3.5 dB) */
    u8  bar_l;              /* Stock 0..20 UI meter bar L */
    u8  bar_r;              /* Stock 0..20 UI meter bar R */
    u8  clip_flag_l;        /* 1 if true-peak hit ceiling/0 dBFS on L */
    u8  clip_flag_r;        /* 1 if true-peak hit ceiling/0 dBFS on R */
    u16 blocks_processed;   /* Rolling 15 ms block counter */
} ProAudioMeterTelemetry;

/* Direct Form I stereo biquad state in Q5 (29-bit signed: sample24 << 5) */
typedef struct {
    i32 x1_l, x1_r;
    i32 x2_l, x2_r;
    i32 y1_l, y1_r;
    i32 y2_l, y2_r;
} ProAudBiquadStereoState;

typedef struct {
    u32 magic;
    ProAudioDspConfig cfg;

    /* Stage 1: 24 dB/oct Linkwitz-Riley HPF (2 cascaded Butterworth stages) */
    ProAudBiquadStereoState hpf_s1;
    ProAudBiquadStereoState hpf_s2;

    /* Stage 3: 2 ms (96-sample) Lookahead True-Peak Limiter */
    i32 la_l[PRO_AUD_LOOKAHEAD_RING_LEN];
    i32 la_r[PRO_AUD_LOOKAHEAD_RING_LEN];
    i32 la_tp[PRO_AUD_LOOKAHEAD_RING_LEN]; /* Per-sample 2x true-peak magnitude */
    u32 la_wr_idx;          /* Write cursor in [0..127] */
    i32 tp_hist_l[3];       /* 4-tap Catmull-Rom true-peak history L (x[n-3..n-1]) */
    i32 tp_hist_r[3];       /* 4-tap Catmull-Rom true-peak history R */
    u32 env_gain_q30;       /* Smoothed linear gain in Q30 (0x40000000 = 1.0) */
    u32 min_gain_q30_block; /* Minimum gain applied in current block (for GR meter) */

    /* Stage 4: ITU-R BS.1770-4 K-Weighting + 3.0 s / 400 ms LUFS energy rings
     * + 3-sample output history for seamless cross-chunk Catmull-Rom True-Peak */
    i32 out_tp_hist_l[3];
    i32 out_tp_hist_r[3];
    ProAudBiquadStereoState kw_s1; /* +4 dB high-shelf pre-filter */
    ProAudBiquadStereoState kw_s2; /* 38 Hz RLB high-pass */
    u32 lufs_ring[PRO_AUD_LUFS_SHORT_BLOCKS]; /* mean_sq >> 16 per 15 ms block */
    u64 lufs_sum_short;     /* Running sum of up to 200 blocks (3.0 s) */
    u64 lufs_sum_momentary; /* Running sum of up to 27 blocks (405 ms) */
    u16 lufs_wr_idx;
    u16 lufs_count;         /* Valid blocks filled (0..200) */

    /* Chunk scratch buffers kept out of ThreadX stack (32 * 4B * 2 = 256 B) */
    i32 work_lr[32];
    i32 work_kw[32];

    ProAudioMeterTelemetry last_meter;
} ProAudioDspState;

/* ============================================================================
 * 5. Public API
 * ============================================================================ */

/* --- DMA Cache Maintenance (Strict DCCIMVAC on unaligned head/tail lines) --- */
void pro_audio_dma_dcache_clean(uintptr_t addr, u32 len);
void pro_audio_dma_dcache_inv(uintptr_t addr, u32 len);

/* --- WM8962 RAM-Mirror Unlocks & Hardware Control (Zero Flash / Zero BKUP) --- */
i32  pro_wm8962_unlock_init(ProWm8962UnlockState *st, const ProWm8962Ops *ops);

/* Apply soft-knee -3 dBFS mastering limiter to WM8962 DRC1..5 in RAM mirror.
 * knee_db_neg_x100: e.g. 300 -> -3.00 dBFS (clamped 75..1800, 0.75 dB HW grid). */
i32  pro_wm8962_apply_soft_knee_limiter(ProWm8962UnlockState *st,
                                        const ProWm8962Ops *ops,
                                        u16 knee_db_neg_x100);

/* Unlock 0.75 dB fine PGA step curve in RAM mirror (Ext MIC & LINE 25-step LUTs)
 * centered around `base_code` (0..63; 31 = 0.00 dB, 0.75 dB/step). */
i32  pro_wm8962_apply_fine_pga_curve(ProWm8962UnlockState *st,
                                     const ProWm8962Ops *ops,
                                     u8 base_code,
                                     u8 apply_to_line);

/* Directly write a 0.75 dB PGA gain step (-23.25..+24.00 dB -> code 0..63) to R0/R1. */
i32  pro_wm8962_set_pga_fine_db_x100(ProWm8962UnlockState *st,
                                     const ProWm8962Ops *ops,
                                     i16 gain_db_x100);

/* Toggle between stock digital loopback (R9=0x0301, ~1.5-2.0 ms) and direct
 * WM8962 analog HPMIX sidetone bypass (R9=0x0300, ~0.0 ms). */
i32  pro_wm8962_set_monitor_mode(ProWm8962UnlockState *st,
                                 const ProWm8962Ops *ops,
                                 ProAudMonitorMode mode,
                                 u8 sidetone_atten_step);

/* Restore ALL modified RAM EEPROM mirror bytes & HPMIX/R9 registers to stock. */
i32  pro_wm8962_restore_stock(ProWm8962UnlockState *st, const ProWm8962Ops *ops);

/* --- 24-bit 48 kHz LPCM Post-Capture DSP Engine (0x0129b7dc hook point) --- */
void pro_audio_dsp_init(ProAudioDspState *st, const ProAudioDspConfig *cfg);
void pro_audio_dsp_set_config(ProAudioDspState *st, const ProAudioDspConfig *cfg);

/* Process `num_frames` packed 24-bit signed little-endian stereo frames in-place
 * (`6 * num_frames` bytes; standard TSK_WAVE block = 720 frames / 4,320 B @ 15 ms).
 * Runs: LR4 HPF -> Dual-Mono Safety -> 2 ms Lookahead True-Peak Limiter ->
 *       BS.1770-4 K-weighted LUFS + 2x True-Peak + 20-bar UI meter callback.
 * Returns 0 on success, <0 on invalid arguments. */
i32  pro_audio_dsp_process_packed24(ProAudioDspState *st,
                                    u8 *packed24_buf,
                                    u32 num_frames,
                                    ProAudMeterCbFn meter_cb_opt);

/* Utility: convert 24-bit linear magnitude (0..8388608) to tenths of dBFS (-960..0). */
i16  pro_audio_lin24_to_dbfs_x10(u32 mag24);

/* Utility: convert 24-bit linear magnitude (0..8388608) to stock 0..20 UI bar index. */
u8   pro_audio_lin24_to_ui_bar(u32 mag24);

/* ============================================================================
 * 6. Live GFX100S 2.13 TSK_AUDIO / TSK_WAVE Hook Integration (0-NEON, Fail-Open)
 *    Menu ID: PRO_MENU_AUDIO_PRO_DSP = 31 (0x7F4):
 *      0 = STOCK (passthrough + restore WM8962 mirror if previously unlocked)
 *      1 = HPF 80HZ (LR4 24 dB/oct @ 80 Hz)
 *      2 = LIM -1DB (2 ms lookahead -1.0 dBTP + WM8962 HW soft-knee -3 dBFS)
 *      3 = HPF+LIM+EQ (HPF 80 Hz + -1.0 dBTP + WM8962 HW soft-knee + 0.75 dB PGA)
 * ============================================================================ */

#define PRO_AUD_MENU_ID_DSP             31u
#define PRO_AUD_HOOK_INT_GAIN_ADDR      0x01294934u /* exp 0xE92D4800 */
#define PRO_AUD_HOOK_EXT_GAIN_ADDR      0x01294AF4u /* exp 0xE240301A */
#define PRO_AUD_HOOK_WAVE_FIRST_ADDR    0x0129B7D0u /* exp 0xE3A0E000 (once/wakeup) */
#define PRO_AUD_HOOK_WAVE_WRAP_ADDR     0x0129B870u /* exp 0xE1A0C004 (on ring wrap) */

typedef struct {
    u32 hook_addr;
    u32 tramp_addr;
    u32 exp_orig;
} ProAudioHookDesc;

/* Shared telemetry (28 B, .pro_shared_state) */
typedef struct {
    u32 last_mode;
    u32 hw_syncs;
    u32 hw_restores;
    u32 wave_blocks;
    u32 wave_frames;
    i32 last_gr_db_x10;
    i32 last_lufs_m_x10;
} ProAudioLiveTelemetry;

extern volatile ProAudioLiveTelemetry g_pro_audio_live_telem;

/* Apply/restore WM8962 HW codec unlock per active menu mode (TSK_AUDIO context only). */
void gfx_pro_audio_hw_sync_hook(void);

/* Process one packed 24-bit LE stereo DMA block in-place (TSK_WAVE context, ~66.7 Hz). */
void gfx_pro_audio_wave_block_hook(u8 *packed24_ptr, u32 byte_len);

/* Retrieve all 4 verified GFX100S 2.13 live hook descriptors. Returns count (4). */
u32  gfx_pro_audio_get_hooks(ProAudioHookDesc *out_hooks, u32 max_hooks);

/* Naked ARMv7 entry trampolines (only defined on __arm__). */
void gfx_pro_tramp_audio_int_gain(void);
void gfx_pro_tramp_audio_ext_gain(void);
void gfx_pro_tramp_wave_first(void);
void gfx_pro_tramp_wave_wrap(void);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_AUDIO_WM8962_DSP_H */

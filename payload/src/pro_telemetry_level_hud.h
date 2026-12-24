/*
 * GFX100S 2.13 Pro Live-View Telemetry (Battery %, USB-C PD, PWB/BAT Thermal °C)
 * & 3-Axis Electronic Level (Roll + Pitch + Relative Gyro ΔYaw°) OSD Module
 * (`pro_telemetry_level_hud.h`)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-Os -mfpu=vfpv3-d16 -Wall -Wextra -Werror`):
 *   - ZERO VFP / NEON / D16..D31 / Q8..Q15 instructions (100% pure integer math -> ISR-safe)
 *   - ZERO undefined external symbols (*UND*)
 *   - ZERO 64-bit EABI division (__aeabi_ldivmod)
 *   - ZERO BKUP / NAND flash writes
 *   - STRICTLY READ-ONLY on hardware thermal / power state (NEVER bypasses PWBTEMP_LIMIT)
 *
 * Verified GFX100S v2.13 Live RAM Addresses (audited on live 4-core snapshot):
 *   - Battery / Fuel Gauge (MAX17048 I2C1 0x36, TSK_BATTERY 0x012147ac..0x0121541c):
 *       0x01878F68 (u8)  : fuel-gauge valid flag (1 = valid)
 *       0x01878F6C (u8)  : smart-battery present/valid flag (0x0120AF54; 0 -> BATT_STS_NONE)
 *       0x01878F72 (u8)  : USB-C PD external power active flag (getter 0x0120d10c)
 *       0x01879066 (u8)  : [0x01879014 + 0x52] USB-C charging active state (0x0120B1AC: 0x8082/0x8083)
 *       0x01878FCC (u16) : battery temperature in 0.1 K (2982 = 25.0 °C)
 *       0x01878FD4 (s32) : battery temperature in °C = (raw_dK - 2732) / 10
 *       0x01879062 (u8)  : packed USB-C status [0x01879014 + 0x4E] (bit0=PD_PWR, bit1=BATT_PRESENT)
 *       0x01C5F134 (u32) : [0x01C5F0E0 + 0x54] MAX17048 State-of-Charge % (0..100, u32!)
 *       0x01C5F13C (u8)  : [0x01C5F0E0 + 0x5C] BATT_STS_* (0..10; 10=BATT_STS_AC)
 *       0x01C5F13D (u8)  : [0x01C5F0E0 + 0x5D] BATT_THERM_STS_* (0=NORMAL, 1=HIGH, 2=LIMIT)
 *       0x01C5F19C (u8)  : [0x01C5F0E0 + 0xBC] battery present/thermistor valid (copy of 0x01878F6C)
 *       0x01C5F1A8 (s16) : [0x01C5F0E0 + 0xC8] live battery temperature (°C, copy of 0x01878FD4)
 *       0x01C5F1B4 (u16) : [0x01C5F0E0 + 0xD4] SubCPU battery/DC terminal ADC (820 >= 752 -> AC)
 *   - The 2.13 event dispatcher at 0x020AD238 updates the five status bytes
 *     read at 0x03C03968. Order: CMOS, CPU, battery, external, PWB. The
 *     separate +0x6A7 and +0x6B1 display fields are not temperature levels.
 *   - 3-Axis Accelerometer & Filtered Pitch/Roll (TSK_LEVELSENS 0x01216D00, getters 0x01216000):
 *       0x018798E8 (s32) : [0x018798D0 + 0x18] filtered Roll angle (0.1° decideg 0..3599, -1=invalid)
 *       0x0187991C (s32) : [0x018798D0 + 0x4C] filtered Pitch angle (0.1° decideg 0..3599, -1=invalid)
 *       0x0187995E (s16[3]): [0x018798D0 + 0x8E] raw 3-axis accel (X, Y, Z)
 *       0x018799F0 (u8)  : [0x018798D0 + 0x120] camera orientation (0..4)
 *   - IBIS 6-Axis IMU / Z-Axis Gyro (TSK_BISCOM 0x01BE6480 / 0x01C66974):
 *       GFX100S has NO magnetometer/compass IC (`TSK_ECOMPASS` is GPS-only stub);
 *       3rd axis is physically truthful relative Z-axis gyro panning ΔYaw° with 1-press Zero.
 *
 * Verified Stock-HUD Collision-Free Canvas Coordinates (1024x768 active / 1024x864 Still):
 *   - Zone A (Battery % + USB-C PD/CHG): x=928..1016, y=704..742 (88x38, right of stock [IIII])
 *   - Zone B (PWB / BAT °C Thermal)    : x=842..1016, y=634..666 (174x32, strictly above Movie 16:9 line)
 *   - Zone Y (Relative ΔYaw° Pan Arc)  : x=362..662,  y=148..198 (300x50, clear of top bar, date warn, 9-grid)
 *   - Zone L (Roll + Pitch Crosshair)  : x=312..712,  y=284..484 (centered at 512,384, clears AF box center)
 */

#ifndef GFX100S_PRO_TELEMETRY_LEVEL_HUD_H
#define GFX100S_PRO_TELEMETRY_LEVEL_HUD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Verified GFX100S v2.13 Firmware RAM Constants
 * ========================================================================= */
#define PRO_FW_BATT_GAUGE_VALID_ADDR    0x01878F68u /* u8: 1 = MAX17048 valid */
#define PRO_FW_BATT_PRESENT_ADDR        0x01878F6Cu /* u8: 1 = smart-batt present/valid (0x0120AF54) */
#define PRO_FW_USBC_CHG_ACTIVE_ADDR     0x01879066u /* u8: [0x01879014+0x52] 1 = USB-C chg (0x0120B1AC) */
#define PRO_FW_USBC_PD_PWR_ADDR         0x01878F72u /* u8: 1 = USB-C PD external supply */
#define PRO_FW_BATT_TEMP_DK_ADDR        0x01878FCCu /* u16: 0.1 K (2982 = 25.0 C) */
#define PRO_FW_BATT_TEMP_C_ADDR         0x01878FD4u /* s32: (raw_dK - 2732) / 10 */
#define PRO_FW_USBC_PACKED_BITS_ADDR    0x01879062u /* u8: [0x01879014 + 0x4E] b0=PD b1=BATT_PRESENT */

#define PRO_FW_BATT_CTRL_BASE           0x01C5F0E0u
#define PRO_FW_BATT_SOC_PCT_ADDR        (PRO_FW_BATT_CTRL_BASE + 0x54u) /* u32: 0..100% */
#define PRO_FW_BATT_STS_ADDR            (PRO_FW_BATT_CTRL_BASE + 0x5Cu) /* u8: BATT_STS_* */
#define PRO_FW_BATT_THERM_STS_ADDR      (PRO_FW_BATT_CTRL_BASE + 0x5Du) /* u8: 0/1/2 */
#define PRO_FW_BATT_THERM_VALID_ADDR    (PRO_FW_BATT_CTRL_BASE + 0xBCu) /* u8: 1=present/valid */
#define PRO_FW_BATT_THERM_C_S16_ADDR    (PRO_FW_BATT_CTRL_BASE + 0xC8u) /* s16: deg C */
#define PRO_FW_BATT_VBAT_ADC_ADDR       (PRO_FW_BATT_CTRL_BASE + 0xD4u) /* u16: ADC */
#define PRO_FW_CFGDATA_PTR_ADDR         0x018C3CF0u /* *(u32*) dynamic CFGDATA mirror ptr (0x0129D2D8) */
#define PRO_FW_CFG_AC_THRESHOLD_OFF     0x03EBu     /* CFGDATA[0x03EB] u16 = 752 (0x02F0) */
#define PRO_FW_CFG_AC_THRESHOLD_DEFAULT 752u        /* Fallback AC/DC-coupler threshold */

#define PRO_FW_TELEM_UI_PTR_ADDR        0x01C66078u
#define PRO_FW_TELEM_UI_BASE            0x01CB6B70u
#define PRO_FW_BAT_EVENT_ADDR           (PRO_FW_TELEM_UI_BASE + 0xF238u)
#define PRO_FW_PWB_EVENT_ADDR           (PRO_FW_TELEM_UI_BASE + 0xF23Au)
#define PRO_FW_LEVELSENS_BASE           0x018798D0u
#define PRO_FW_LEVEL_ROLL_CDEG_ADDR     (PRO_FW_LEVELSENS_BASE + 0x18u) /* s32: 0.1 deg (0..3599) */
#define PRO_FW_LEVEL_PITCH_CDEG_ADDR    (PRO_FW_LEVELSENS_BASE + 0x4Cu) /* s32: 0.1 deg (0..3599) */
#define PRO_FW_LEVEL_ORIENT_ADDR        (PRO_FW_LEVELSENS_BASE + 0x120u)/* u8: 0..4 */
#define PRO_FW_BISCOM_CTRL_ADDR         0x01BE6480u
#define PRO_FW_BISCOM_LIVE_PKT_ADDR     0x01C66974u

/* Stock BATT_STS_* enum (0x0142B124) */
enum {
    PRO_BATT_STS_FULL    = 0u,
    PRO_BATT_STS_MK4     = 1u,
    PRO_BATT_STS_MK3     = 2u,
    PRO_BATT_STS_HALF    = 3u,
    PRO_BATT_STS_LOW     = 4u,
    PRO_BATT_STS_PREEND  = 5u,
    PRO_BATT_STS_END     = 6u,
    PRO_BATT_STS_HIGH    = 7u,
    PRO_BATT_STS_NONE    = 8u,
    PRO_BATT_STS_UNKNOWN = 9u,
    PRO_BATT_STS_AC      = 10u
};

/* Stock BATT_THERM_STS_* / PWBTEMP_* severity levels (read-only mirror) */
enum {
    PRO_THERM_NORMAL = 0u,
    PRO_THERM_WARM   = 1u,
    PRO_THERM_LIMIT  = 2u
};

/* Widget enable flags */
#define PRO_HUD_FLAG_BATTERY_PCT        (1u << 0) /* Zone A: 928,704 (88x38) */
#define PRO_HUD_FLAG_THERMAL_C          (1u << 1) /* Zone B: 842,634 (174x32) */
#define PRO_HUD_FLAG_LEVEL_ROLL_PITCH   (1u << 2) /* Center crosshair (312..712, 284..484) */
#define PRO_HUD_FLAG_LEVEL_YAW_ARC      (1u << 3) /* Upper-center ΔYaw° arc (362..662, 148..198) */
#define PRO_HUD_FLAG_ALL                0x0Fu

/* Verified collision-free bounding boxes on 1024x768 active canvas */
#define PRO_HUD_ZONE_BATT_X             928u
#define PRO_HUD_ZONE_BATT_Y             704u
#define PRO_HUD_ZONE_BATT_W             88u
#define PRO_HUD_ZONE_BATT_H             38u

#define PRO_HUD_ZONE_THERM_X            842u
#define PRO_HUD_ZONE_THERM_Y            634u
#define PRO_HUD_ZONE_THERM_W            174u
#define PRO_HUD_ZONE_THERM_H            32u

#define PRO_HUD_ZONE_YAW_X              362u
#define PRO_HUD_ZONE_YAW_Y              148u
#define PRO_HUD_ZONE_YAW_W              300u
#define PRO_HUD_ZONE_YAW_H              50u

#define PRO_HUD_ZONE_LEVEL_X            312u
#define PRO_HUD_ZONE_LEVEL_Y            284u
#define PRO_HUD_ZONE_LEVEL_W            400u
#define PRO_HUD_ZONE_LEVEL_H            200u

/* Thermal warning thresholds (display color ONLY; hardware shutdown untouched!) */
#define PRO_PWB_WARN_C                  50
#define PRO_PWB_LIMIT_C                 60
#define PRO_BAT_WARN_C                  42
#define PRO_BAT_LIMIT_C                 50

/* Level lock tolerance in centidegrees (50 = +/-0.50 deg) */
#define PRO_LEVEL_LOCK_CDEG             50

/* =========================================================================
 * Public Data Structures
 * ========================================================================= */

/* Power & Thermal sensor snapshot (read from live RAM or injected by tests) */
typedef struct {
    uint8_t  soc_pct;            /* 0..100 % (clamped); >100 = invalid */
    uint8_t  batt_sts;           /* PRO_BATT_STS_* (0..10) */
    uint8_t  gauge_valid;        /* 1 = MAX17048 SOC valid */
    uint8_t  usbc_pd_power;      /* 1 = external USB-C PD power active (0x01878F72) */
    uint8_t  usbc_charging;      /* 1 = USB-C charging battery (0x01878F6C) */
    uint8_t  dc_coupler;         /* 1 = vbat_adc >= 752 (CFGDATA[0x03EB]) */
    uint8_t  pwb_hw_warn;        /* Stock board event, when UI base is bound */
    uint8_t  bat_hw_warn;        /* Higher of pack thermal status and battery event */
    int16_t  pwb_temp_c;         /* Mainboard PWB temperature in °C (-40..125) */
    int16_t  bat_temp_c;         /* Battery pack temperature in °C (-40..125) */
    uint8_t  pwb_temp_valid;     /* 1 = pwb_temp_c valid */
    uint8_t  bat_temp_valid;     /* 1 = bat_temp_c valid */
    uint16_t vbat_adc;           /* Raw SubCPU battery ADC (0..1023) */
} ProPowerThermalSample;

/* 6-Axis IMU input sample (TSK_LEVELSENS Pitch/Roll + TSK_BISCOM Z-Gyro rate) */
typedef struct {
    int32_t  roll_cdeg;          /* Roll angle in 0.01° (-18000..+18000; 0 = level) */
    int32_t  pitch_cdeg;         /* Pitch angle in 0.01° (-9000..+9000; 0 = level) */
    int32_t  yaw_rate_mdps;      /* Z-axis gyro angular rate in 0.001 °/s (millideg/s) */
    uint32_t dt_ms;              /* Elapsed time since previous sample (1..250 ms) */
    uint8_t  accel_valid;        /* 1 = Roll/Pitch valid */
    uint8_t  gyro_valid;         /* 1 = Z-gyro rate valid */
    uint8_t  orientation;        /* 0=Landscape, 1=Portrait-CW, 2=Portrait-CCW, 3=Inverted */
    uint8_t  reserved;
} ProImuSample;

/* Persistent 3-Axis Level + Gyro Yaw integrator state */
typedef struct {
    int32_t  roll_cdeg;          /* Smoothed roll in 0.01° (-18000..+18000) */
    int32_t  pitch_cdeg;         /* Smoothed pitch in 0.01° (-9000..+9000) */
    int32_t  yaw_rel_mdeg;       /* Relative integrated yaw in 0.001° (-180000..+180000) */
    int32_t  yaw_bias_mdps;      /* Auto-estimated stationary Z-gyro bias (0.001 °/s) */
    int32_t  prev_yaw_rate_mdps; /* Previous bias-corrected rate for trapezoidal step */
    uint32_t stationary_ms;      /* Consecutive stationary duration for bias update */
    uint32_t update_count;
    uint8_t  roll_locked;        /* 1 = |roll| <= 0.50° */
    uint8_t  pitch_locked;       /* 1 = |pitch| <= 0.50° */
    uint8_t  yaw_zeroed_lock;    /* 1 = |rel_yaw| <= 0.50° */
    uint8_t  valid_mask;         /* bit0=roll/pitch valid, bit1=gyro yaw valid */
} ProLevel3AxisState;

/* Dirty rectangle reported for bounded Cortex-A7 DCCMVAC D-cache clean */
typedef struct {
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
} ProHudDirtyRect;

/* Target ABGR8888 OSD framebuffer descriptor */
typedef struct {
    uint32_t *fb;                /* ABGR8888 pixels (byte0=A, byte1=B, byte2=G, byte3=R) */
    uint32_t  width;             /* Active width (typically 1024) */
    uint32_t  height;            /* Active height (768 Movie or 864 Still) */
    uint32_t  stride_px;         /* Row stride in uint32_t pixels (>= width) */
} ProOsdCanvas;

/* Render summary + dirty rects for bounded cache maintenance */
typedef struct {
    ProHudDirtyRect rects[4];
    uint32_t        rect_count;
    uint32_t        pixels_written;
    uint8_t         pwb_severity;   /* PRO_THERM_NORMAL / WARM / LIMIT */
    uint8_t         bat_severity;   /* PRO_THERM_NORMAL / WARM / LIMIT */
    uint8_t         power_source;   /* 0=BATT, 1=USB_CHG, 2=USB_PD, 3=DC_AC */
    uint8_t         level_locked;   /* bit0=roll, bit1=pitch, bit2=yaw_zero */
} ProHudRenderResult;

/* =========================================================================
 * Public API
 * ========================================================================= */

/* Initialize 3-axis level & gyro yaw integrator state. */
void pro_telem_level_init(ProLevel3AxisState *st);

/* Reset relative ΔYaw° reference to 0.00° (1-press panorama / pan zero). */
void pro_telem_level_zero_yaw(ProLevel3AxisState *st);

/* Feed one 6-axis IMU sample; performs deadband + stationary bias estimation,
 * trapezoidal ΔYaw° integration (wrapped cleanly to [-180.000°, +180.000°]),
 * and 2-axis/3-axis lock evaluation. Returns 1 on valid update, 0 on bad args. */
uint32_t pro_telem_level_update(ProLevel3AxisState *st, const ProImuSample *sample);

/* Classify PWB or Battery thermal severity (display color ONLY — read-only). */
uint8_t pro_telem_classify_pwb_temp(int16_t temp_c, uint8_t hw_warn_flag);
uint8_t pro_telem_classify_bat_temp(int16_t temp_c, uint8_t hw_warn_flag);

/* Classify active power source (0=BATT, 1=USB_CHG, 2=USB_PD, 3=DC_AC). */
uint8_t pro_telem_classify_power_source(const ProPowerThermalSample *pwr);

/* Read live Power/Thermal & Level samples from GFX100S 2.13 RAM (non-host ARM target). */
void pro_telem_read_fw_power_thermal(ProPowerThermalSample *out,
                                     int16_t pwb_temp_c_override,
                                     uint8_t pwb_temp_valid);
void pro_telem_read_fw_level_sample(ProImuSample *out,
                                    int32_t biscom_yaw_rate_mdps,
                                    uint32_t dt_ms,
                                    uint8_t gyro_valid);

/* Compute resolved HUD zone rectangle for Rear LCD (1024x768/864) or EVF (1280x960+).
 * zone_idx: 0=BATT, 1=THERM, 2=LEVEL, 3=YAW. Returns 1 on valid zone, 0 otherwise. */
uint32_t pro_telem_get_zone_rect(uint32_t zone_idx, uint32_t canvas_w, uint32_t canvas_h,
                                 ProHudDirtyRect *out_rect);

/* Render all enabled Pro Telemetry & 3-Axis Level HUD widgets onto ABGR8888 canvas.
 * Writes strictly within verified collision-free zones and populates `out_res`
 * with exact dirty rectangles for bounded DCCMVAC cache cleaning.
 * Returns number of widgets rendered (0..4). */
uint32_t pro_telem_level_render(const ProOsdCanvas *canvas,
                                const ProPowerThermalSample *pwr,
                                const ProLevel3AxisState *lvl,
                                uint32_t flags,
                                ProHudRenderResult *out_res);

/* Fixed-point sin/cos in Q14 (-16384..+16384) for any angle in centidegrees.
 * Exposed for unit verification (exact integer math, zero VFP). */
void pro_telem_sincos_cdeg_q14(int32_t angle_cdeg, int32_t *out_sin_q14, int32_t *out_cos_q14);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_TELEMETRY_LEVEL_HUD_H */

/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro Firmware Suite (v0.1) — WM8962 Microphone Limiter & Gain Values
 * & D0..D15-Safe NEON 24-bit 48 kHz LPCM Post-Capture DSP Engine.
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-Os -mfpu=vfpv3-d16 -mfloat-abi=softfp`):
 *   - ZERO D16..D31 / Q8..Q15 instructions (caller-saved D0..D7 ONLY!)
 *   - ZERO libc / malloc / float / libm / __aeabi_ldivmod / __aeabi_uldivmod
 *   - ZERO flash / BKUP writes
 *   - Strict DCCIMVAC on unaligned head/tail 64 B DMA cache lines
 */

#include "pro_audio_wm8962_dsp.h"

/* ============================================================================
 * 1. Internal Helpers & DMA Cache Maintenance
 * ============================================================================ */

#define PRO_AUD_DSP_MAGIC         0x41554432u /* "AUD2" */
#define PRO_AUD_Q30_ONE           0x40000000u /* 1.0 in Q30 */
#define PRO_AUD_LIN24_MAX_POS     8388607     /* +0x7FFFFF */
#define PRO_AUD_LIN24_MIN_NEG    (-8388608)   /* -0x800000 */
#define PRO_AUD_CHUNK_FRAMES      16u         /* 16 stereo frames = 128 B stack */

static void aud_zero_bytes(void *dst, u32 n) {
    u8 *p = (u8 *)dst;
    while (n > 0u && (((uintptr_t)p) & 3u) != 0u) {
        *p++ = 0u;
        n--;
    }
    u32 *w = (u32 *)p;
    while (n >= 4u) {
        *w++ = 0u;
        n -= 4u;
    }
    p = (u8 *)w;
    while (n--) {
        *p++ = 0u;
    }
}

static inline i32 aud_abs32(i32 v) {
    if (v == (-2147483647 - 1)) {
        return 2147483647;
    }
    return (v < 0) ? -v : v;
}

static inline i32 aud_clamp24(i32 v) {
    if (v > PRO_AUD_LIN24_MAX_POS) {
        return PRO_AUD_LIN24_MAX_POS;
    }
    if (v < PRO_AUD_LIN24_MIN_NEG) {
        return PRO_AUD_LIN24_MIN_NEG;
    }
    return v;
}

/* Strict ARMv7 Cortex-A7 64-byte DMA cache line maintenance (wrap-proof countdown):
 *   - Unaligned head/tail lines ALWAYS issue DCCIMVAC (clean+invalidate) so
 *     adjacent live data sharing a 64 B line is NEVER silently discarded!
 *   - Full interior lines issue DCIMVAC on invalidate / DCCMVAC on clean.
 *   - Rejects 32-bit wraparound (`last < start`) and emits leading/trailing `dsb sy`. */
void pro_audio_dma_dcache_clean(uintptr_t addr, u32 len) {
#if defined(__arm__) && !defined(__thumb__)
    if (len == 0u) {
        return;
    }
    u32 start = (u32)addr;
    u32 last  = start + (len - 1u);
    if (last < start) {
        return;
    }
    u32 cur   = start & ~63u;
    u32 last_line = last & ~63u;
    u32 lines = ((last_line - cur) >> 6) + 1u;
    while (lines-- > 0u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(cur) : "memory");
        if (lines > 0u) {
            cur += 64u;
        }
    }
    __asm__ volatile("dsb sy" : : : "memory");
#else
    (void)addr;
    (void)len;
#endif
}

void pro_audio_dma_dcache_inv(uintptr_t addr, u32 len) {
#if defined(__arm__) && !defined(__thumb__)
    if (len == 0u) {
        return;
    }
    u32 start = (u32)addr;
    u32 last  = start + (len - 1u);
    if (last < start) {
        return;
    }
    __asm__ volatile("dsb sy" : : : "memory");
    u32 cur       = start & ~63u;
    u32 last_line = last & ~63u;
    u32 lines     = ((last_line - cur) >> 6) + 1u;
    while (lines-- > 0u) {
        u32 is_head = (cur < start) ? 1u : 0u;
        u32 is_tail = ((last - cur) < 63u) ? 1u : 0u;
        if ((is_head | is_tail) != 0u) {
            __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(cur) : "memory");
        } else {
            __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(cur) : "memory");
        }
        if (lines > 0u) {
            cur += 64u;
        }
    }
    __asm__ volatile("dsb sy" : : : "memory");
#else
    (void)addr;
    (void)len;
#endif
}

/* ============================================================================
 * 2. Fixed-Point Log10 & dBFS / LUFS / Stock 20-Bar UI Meter Utilities
 * ============================================================================ */

/* 33-entry LUT of round(1000 * log10(1 + i/32)) for i = 0..32 (max = 301).
 * Linear interpolation across [1.0, 2.0) gives < 0.01 dB error across 144 dB. */
static const u16 kLog10MantLut33[33] = {
      0u,  13u,  26u,  39u,  51u,  63u,  75u,  86u,
     97u, 108u, 118u, 128u, 138u, 148u, 158u, 167u,
    176u, 185u, 194u, 202u, 211u, 219u, 227u, 235u,
    243u, 251u, 258u, 266u, 273u, 280u, 287u, 294u,
    301u
};

/* Compute round(100 * 10 * log10(val)) = 1000 * log10(val) for u64 val > 0.
 * Zero float, zero libm, zero 64-bit division! */
static i32 aud_log10_x1000_u64(u64 val) {
    if (val == 0u) {
        return -120000;
    }
    u32 lz = (u32)__builtin_clzll(val);
    u32 msb = 63u - lz;
    /* Normalize val into [1<<20, 2<<20) so frac20 = (val_norm - (1<<20)) in [0, 1<<20) */
    u32 norm20;
    if (msb >= 20u) {
        norm20 = (u32)(val >> (msb - 20u));
    } else {
        norm20 = (u32)(val << (20u - msb));
    }
    u32 frac20 = norm20 & 0xFFFFFu;
    u32 idx = frac20 >> 15;             /* 0..31 */
    u32 sub = frac20 & 0x7FFFu;         /* 0..32767 */
    u32 y0 = (u32)kLog10MantLut33[idx];
    u32 y1 = (u32)kLog10MantLut33[idx + 1u];
    u32 mant_x1000 = y0 + (((y1 - y0) * sub + 16384u) >> 15);
    /* 1000 * log10(2) = 301.02999566... -> (msb * 301030 + 500) / 1000;
     * use shift approximation: 301.030 * msb = (msb * 19728301u) >> 16 (~0.0005 error!) */
    u32 exp_x1000 = ((msb * 19728301u) + 32768u) >> 16;
    return (i32)(exp_x1000 + mant_x1000);
}

/* 24-bit linear magnitude (0..8388608) -> tenths of dBFS (-960..0).
 * 20 * log10(mag / 2^23) = (2 * (1000*log10(mag) - 1000*log10(2^23))) / 100.
 * 1000 * log10(2^23) = 23 * 301.02999566 = 6923.69 -> 6924. */
i16 pro_audio_lin24_to_dbfs_x10(u32 mag24) {
    if (mag24 == 0u) {
        return (i16)-960;
    }
    if (mag24 >= 8388608u) {
        return (i16)0;
    }
    i32 l10 = aud_log10_x1000_u64((u64)mag24);
    /* dB * 10 = (2 * (l10 - 6924)) / 10 -> integer div by 10 via 32-bit sdiv */
    i32 diff2 = (l10 - 6924) * 2;
    i32 db_x10 = (diff2 >= 0) ? ((diff2 + 5) / 10) : ((diff2 - 5) / 10);
    if (db_x10 < -960) {
        db_x10 = -960;
    }
    if (db_x10 > 0) {
        db_x10 = 0;
    }
    return (i16)db_x10;
}

/* 20-bar UI peak threshold table (16-bit magnitude = mag24 >> 8, -40..0 dBFS in 2 dB steps)
 * matching stock TSK_WAVE 0x0129b8a8..0x0129b8f4 (20 bars, 0..20 output). */
static const u16 kUiMeterBarThresh16[PRO_AUD_METER_BARS] = {
      328u,   413u,   520u,   654u,   824u,  1037u,  1305u,  1643u,
     2068u,  2603u,  3277u,  4125u,  5193u,  6538u,  8231u, 10362u,
    13045u, 16423u, 20675u, 26029u
};

u8 pro_audio_lin24_to_ui_bar(u32 mag24) {
    u32 m16 = mag24 >> 8;
    u8 bar = 0u;
    for (u32 i = 0u; i < PRO_AUD_METER_BARS; ++i) {
        if (m16 >= (u32)kUiMeterBarThresh16[i]) {
            bar = (u8)(i + 1u);
        } else {
            break;
        }
    }
    return bar;
}

/* Exact Q30 ratio `floor((num << 30) / den)` for 0 <= num < den <= 0x01FFFFFFu
 * using strictly 32-bit unsigned divisions (ZERO __aeabi_uldivmod!). */
__attribute__((noinline))
static u32 aud_ratio_q30_u32(u32 num, u32 den) {
    if (den == 0u || num >= den) {
        return PRO_AUD_Q30_ONE;
    }
    /* Keep den < 2^25 so (r << 7) < 2^32 never overflows u32 */
    while (den >= 0x02000000u) {
        num >>= 1;
        den >>= 1;
    }
    u32 n0 = num << 7;
    u32 q0 = n0 / den;
    u32 r0 = n0 - q0 * den;
    u32 n1 = r0 << 7;
    u32 q1 = n1 / den;
    u32 r1 = n1 - q1 * den;
    u32 n2 = r1 << 7;
    u32 q2 = n2 / den;
    u32 r2 = n2 - q2 * den;
    u32 n3 = r2 << 7;
    u32 q3 = n3 / den;
    return (q0 << 23) | (q1 << 16) | (q2 << 9) | (q3 << 2);
}

/* ============================================================================
 * 3. WM8962 Microphone Limiter & Gain Values (stock's parameter copy is only read)
 * ============================================================================ */

/* AUDIO FILTER, LIMIT and VOICE. Stock builds each chip value from its parameter copy and hands it to the chip.
 * On that way it is replaced here. The copy itself is never written, because stock's service functions save
 * all of it to flash.
 *   DRC1 0x008D  peak detector, anti-clip, limiter on, no quick release
 *   DRC2 0x0AA4  attack 2.9 ms, decay 372 ms, gain -18..+12 dB
 *   DRC3 0x0010  4:1 above the knee, 1:1 below. With stock's own LIMITER off only its noise gate byte is cleared
 *   DRC4 0x0084  knee at -3.00 dBFS in and out (code 4, 0.75 dB each), so unity gain below it at every level
 *   DRC5 0x0000  no second knee
 * With the level on AUTO (-1) stock's own DRC3 and DRC4 stay.
 * VOICE also has 0.75 dB steps around 0 dB for a microphone at the external input. The line input keeps stock's. */
enum { AUD_KNEE = 4 };

static u16 aud_voice_gain(const u8 *copy, u32 step) {
    const u8 *stock = copy + PRO_AUD_EEP_EXT_MIC_PGA_BASE;
    i32 up = stock[PRO_AUD_GAIN_STEPS - 1u] >= stock[0] ? 1 : -1;
    i32 code = (i32)WM8962_PGA_CODE_0DB + up * ((i32)step - 12);
    return (u16)(code < 0 ? 0 : code > (i32)WM8962_PGA_CODE_MAX ? (i32)WM8962_PGA_CODE_MAX : code);
}

u16 pro_audio_chip_value(const ProAudChipState *s, u32 reg, u16 stock) {
    if (s->mode != 2u && s->mode != 3u) return stock;
    switch (reg) {
    case WM8962_REG_DRC_1: return 0x008Du;
    case WM8962_REG_DRC_2: return 0x0AA4u;
    case WM8962_REG_DRC_3: return s->level == -1 ? stock : s->limiter ? 0x0010u : (u16)(stock & 0xFFu);
    case WM8962_REG_DRC_4:
        if (s->level == -1) return stock;
        /* At level 0 stock looks one entry before the internal microphone's knee table. The byte there is the
         * last step of the external gain curve. Kept as it is. */
        if (!s->external && s->level == 0)
            return (u16)((u32)(s->mode == 3u ? aud_voice_gain(s->copy, PRO_AUD_GAIN_STEPS - 1u)
                : s->copy[PRO_AUD_EEP_EXT_MIC_PGA_BASE + PRO_AUD_GAIN_STEPS - 1u]) << 5 | AUD_KNEE);
        return (u16)(AUD_KNEE << 5 | AUD_KNEE);
    case WM8962_REG_DRC_5: return 0u;
    case WM8962_REG_LEFT_INPUT_VOL:
    case WM8962_REG_RIGHT_INPUT_VOL:
        if (s->mode != 3u || !s->external || s->line) return stock;
        return (u16)(aud_voice_gain(s->copy, s->level == -1 ? 20u : s->level ? (u32)s->level - 1u : 0u) |
                     (reg == WM8962_REG_RIGHT_INPUT_VOL ? WM8962_IN_VU_BIT : 0u));
    default: return stock;
    }
}

static ProWm8962RwFn aud_resolve_codec_rw(const ProWm8962Ops *ops) {
    if (ops != NULL && ops->codec_rw != NULL) {
        return ops->codec_rw;
    }
#if defined(__arm__)
    return (ProWm8962RwFn)(uintptr_t)PRO_AUD_FW_CODEC_RW_ADDR;
#else
    return NULL;
#endif
}

__attribute__((noinline))
static i32 aud_codec_write(ProWm8962RwFn rw, u16 reg, u16 val) {
    if (rw == NULL) {
        return -10;
    }
    u16 tmp = val;
    return rw((u16)(reg & 0x7FFFu), &tmp);
}

__attribute__((noinline))
static i32 aud_codec_read(ProWm8962RwFn rw, u16 reg, u16 *out_val) {
    if (rw == NULL || out_val == NULL) {
        return -10;
    }
    u16 tmp = 0u;
    i32 rc = rw((u16)(reg | WM8962_READ_FLAG), &tmp);
    *out_val = tmp;
    return rc;
}

/* Direct 0.75 dB PGA write to WM8962 R0/R1 with IN_VU strobe (0x100), matching 0x01293bb8..d8. */
i32 pro_wm8962_set_pga_fine_db_x100(ProWm8962UnlockState *st,
                                    const ProWm8962Ops *ops,
                                    i16 gain_db_x100) {
    if (st == NULL) {
        return -1;
    }
    ProWm8962RwFn rw = aud_resolve_codec_rw(ops);
    if (rw == NULL) {
        return -10;
    }
    /* Clamp to WM8962 hardware PGA range [-23.25 dB .. +24.00 dB] */
    i32 g = (i32)gain_db_x100;
    if (g < -2325) {
        g = -2325;
    }
    if (g > 2400) {
        g = 2400;
    }
    /* code 0 = -2325, code 31 = 0, code 63 = +2400 (exact 0.75 dB/step!) */
    u32 code = (u32)((g + 2325 + 37) / 75);
    if (code > WM8962_PGA_CODE_MAX) {
        code = WM8962_PGA_CODE_MAX;
    }
    i32 rc = aud_codec_write(rw, WM8962_REG_LEFT_INPUT_VOL, (u16)code);
    if (rc != 0) {
        return rc;
    }
    rc = aud_codec_write(rw, WM8962_REG_RIGHT_INPUT_VOL, (u16)(code | WM8962_IN_VU_BIT));
    if (rc == 0) {
        st->active_pga_code = (u16)code;
    }
    return rc;
}

/* Clickless toggle between stock WM8962 digital loopback (R9=0x0301, ~1.5-2.0 ms)
 * and zero-latency direct analog Headphone Mixer sidetone bypass (R9=0x0300, ~0.0 ms).
 * Strictly drives Headphone Mixers R99..R103 (NEVER Speaker Mixers R105/107/109) and
 * read-modify-writes R5 DAC_MUTE (bit 3) so ADCHPD / DAC_SOFTMUTE bits stay intact! */
i32 pro_wm8962_set_monitor_mode(ProWm8962UnlockState *st,
                                const ProWm8962Ops *ops,
                                ProAudMonitorMode mode,
                                u8 sidetone_atten_step) {
    if (st == NULL) {
        return -1;
    }
    ProWm8962RwFn rw = aud_resolve_codec_rw(ops);
    if (rw == NULL) {
        return -10;
    }

    /* Read-modify-write R5 (ADC_DAC_CTRL_1) so ADCHPD / DEEMPH / SOFTMUTE are preserved */
    u16 orig_r5 = 0u;
    i32 rc = aud_codec_read(rw, WM8962_REG_ADC_DAC_CTRL_1, &orig_r5);
    if (rc != 0) {
        return rc;
    }

    if (mode == PRO_AUD_MON_ANALOG_SIDETONE_0MS) {
        /* Save stock Headphone Mixer (R99..R103), AIF1 (R9) & INPUT_MIXER_1 (R31) once */
        if (st->stock_hpmix_saved == 0u) {
            if (aud_codec_read(rw, WM8962_REG_AUDIO_IF_1,    &st->stock_audio_if1)    != 0 ||
                aud_codec_read(rw, WM8962_REG_INPUT_MIXER_1, &st->stock_input_mixer1) != 0 ||
                aud_codec_read(rw, WM8962_REG_HPMIX_CTRL_1,  &st->stock_hpmix_ctrl1)  != 0 ||
                aud_codec_read(rw, WM8962_REG_HPMIXL_1,      &st->stock_hpmixl_1)     != 0 ||
                aud_codec_read(rw, WM8962_REG_HPMIXR_1,      &st->stock_hpmixr_1)     != 0 ||
                aud_codec_read(rw, WM8962_REG_HPMIXL_VOL,    &st->stock_hpmixl_vol)   != 0 ||
                aud_codec_read(rw, WM8962_REG_HPMIXR_VOL,    &st->stock_hpmixr_vol)   != 0) {
                return -11;
            }
            st->stock_hpmix_saved = 1u;
        }
        /* WM8962 HPMIX analog bypass attenuation: 0 -> 0 dB, non-zero -> -6 dB pad */
        u16 l_vol = (u16)((st->stock_hpmixl_vol & (u16)~WM8962_MIXINL_HPMIXL_M6DB_BIT)
                          | ((sidetone_atten_step != 0u) ? WM8962_MIXINL_HPMIXL_M6DB_BIT : 0u));
        u16 r_vol = (u16)((st->stock_hpmixr_vol & (u16)~WM8962_MIXINR_HPMIXR_M6DB_BIT)
                          | ((sidetone_atten_step != 0u) ? WM8962_MIXINR_HPMIXR_M6DB_BIT : 0u));

        /* 1. Soft-mute DAC via RMW on R5[3] during routing switch to eliminate click/pop */
        rc = aud_codec_write(rw, WM8962_REG_ADC_DAC_CTRL_1, (u16)(orig_r5 | WM8962_DAC_MUTE_BIT));
        if (rc != 0) return rc;
        /* 2. Disable digital ADC->DAC loopback (R9 = 0x0300) */
        rc = aud_codec_write(rw, WM8962_REG_AUDIO_IF_1, WM8962_AIF1_DIGITAL_LOOPBACK_OFF);
        if (rc != 0) goto restore_r5_err;
        /* 3. Enable MIXINL/MIXINR analog input mixers (R31 = 0x0003) */
        rc = aud_codec_write(rw, WM8962_REG_INPUT_MIXER_1, 0x0003u);
        if (rc != 0) goto restore_r5_err;
        /* 4. Route analog MIXINL -> HPMIXL (R100[3]) & MIXINR -> HPMIXR (R101[2]), unmuted */
        u16 hpmixl_cfg = (u16)((st->stock_hpmixl_1 & (u16)~(WM8962_HPMIX_MUTE_BIT | WM8962_HPMIX_DAC_MASK))
                               | WM8962_MIXINL_TO_HPMIXL_BIT);
        u16 hpmixr_cfg = (u16)((st->stock_hpmixr_1 & (u16)~(WM8962_HPMIX_MUTE_BIT | WM8962_HPMIX_DAC_MASK))
                               | WM8962_MIXINR_TO_HPMIXR_BIT);
        rc = aud_codec_write(rw, WM8962_REG_HPMIXL_1,   hpmixl_cfg);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_HPMIXR_1,   hpmixr_cfg);
        if (rc != 0) goto restore_r5_err;
        /* 5. Program Headphone Mixer volume registers R102 (0x66) & R103 (0x67) */
        rc = aud_codec_write(rw, WM8962_REG_HPMIXL_VOL, l_vol);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_HPMIXR_VOL, r_vol);
        if (rc != 0) goto restore_r5_err;
        /* 6. Enable Headphone Mixers R99[3:2] = HPMIXL_ENA | HPMIXR_ENA (0x000C) */
        rc = aud_codec_write(rw, WM8962_REG_HPMIX_CTRL_1, (u16)(st->stock_hpmix_ctrl1 | WM8962_HPMIX_ENA_MASK));
        if (rc != 0) goto restore_r5_err;
        /* 7. Restore R5 (clearing DAC_MUTE while preserving all other R5 bits) */
        rc = aud_codec_write(rw, WM8962_REG_ADC_DAC_CTRL_1, (u16)(orig_r5 & (u16)~WM8962_DAC_MUTE_BIT));
        if (rc == 0) {
            st->analog_sidetone_active = 1u;
        }
        return rc;
    }

    /* Restore stock digital loopback mode (R9/R31/HPMIX saved registers) */
    rc = aud_codec_write(rw, WM8962_REG_ADC_DAC_CTRL_1, (u16)(orig_r5 | WM8962_DAC_MUTE_BIT));
    if (rc != 0) return rc;
    if (st->stock_hpmix_saved != 0u) {
        rc = aud_codec_write(rw, WM8962_REG_HPMIXL_1,      st->stock_hpmixl_1);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_HPMIXR_1,      st->stock_hpmixr_1);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_HPMIXL_VOL,    st->stock_hpmixl_vol);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_HPMIXR_VOL,    st->stock_hpmixr_vol);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_HPMIX_CTRL_1,  st->stock_hpmix_ctrl1);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_INPUT_MIXER_1, st->stock_input_mixer1);
        if (rc != 0) goto restore_r5_err;
        rc = aud_codec_write(rw, WM8962_REG_AUDIO_IF_1,    st->stock_audio_if1);
        if (rc != 0) goto restore_r5_err;
    } else {
        rc = aud_codec_write(rw, WM8962_REG_AUDIO_IF_1, WM8962_AIF1_DIGITAL_LOOPBACK_ON);
        if (rc != 0) goto restore_r5_err;
    }
    rc = aud_codec_write(rw, WM8962_REG_ADC_DAC_CTRL_1, (u16)(orig_r5 & (u16)~WM8962_DAC_MUTE_BIT));
    if (rc == 0) {
        st->analog_sidetone_active = 0u;
    }
    return rc;

restore_r5_err:
    /* Never leave DAC permanently muted if a mid-sequence SPI write fails! */
    (void)aud_codec_write(rw, WM8962_REG_ADC_DAC_CTRL_1, orig_r5);
    return rc;
}

/* ============================================================================
 * 4. Q28 Fixed-Point Coefficients (48 kHz Exact)
 * ============================================================================ */

/* 24 dB/oct Linkwitz-Riley HPF (2x cascaded 2nd-order Butterworth Q=0.7071):
 * Since b1 = -2*b0 and b2 = b0 identically, each stage needs ONLY 3 coeffs:
 *   { b0_q28, a1_q28, a2_q28 } -> y[n] = (b0*(x[n] - 2*x[n-1] + x[n-2]) - a1*y[n-1] - a2*y[n-2]) >> 28.
 * Verified: -6.02 dB @ fc, -24.61 dB @ fc/2, -0.00 dB @ 1 kHz! */
typedef struct {
    i32 b0;
    i32 a1;
    i32 a2;
} ProAudHpfCoeffsQ28;

static const ProAudHpfCoeffsQ28 kLr4HpfCoeffsQ28[PRO_AUD_HPF_COUNT] = {
    { 268435456,          0,          0 }, /* 0: OFF (unused) */
    { 266948804, -533889374,  265470385 }, /* 1:  60 Hz */
    { 266455085, -532895559,  264489324 }, /* 2:  80 Hz */
    { 265962279, -531901772,  263511889 }, /* 3: 100 Hz */
    { 265470385, -530908017,  262538066 }, /* 4: 120 Hz */
    { 264489323, -528920632,  260601202 }  /* 5: 160 Hz */
};

/* ITU-R BS.1770-4 K-Weighting @ 48 kHz (Q28 exact, +0.6910 dB @ 997 Hz):
 *   Stage 1 (High Shelf +4 dB @ 1681.97 Hz): b0, b1, b2, a1, a2
 *   Stage 2 (RLB 38 Hz HPF, b0=1, b1=-2, b2=1): a1, a2 */
static const i32 kBs1770S1Q28[5] = {
     412081942, /* b0 =  1.53512486 */
    -722546694, /* b1 = -2.69169619 */
     321691121, /* b2 =  1.19839281 */
    -453832898, /* a1 = -1.69065929 */
     196623811  /* a2 =  0.73248077 */
};

/* Brickwall limiter ceilings in 24-bit linear magnitude (full scale = 8,388,608):
 *   -0.3 dBTP = 8,103,803 | -1.0 dBTP = 7,476,374 | -3.0 dBTP = 5,938,681 */
static const i32 kLimiterCeilLin24[4] = {
    8388607,   /* OFF */
    8103803,   /* -0.3 dBTP */
    7476374,   /* -1.0 dBTP */
    5938681    /* -3.0 dBTP */
};

/* ============================================================================
 * 5. D0..D7-Only NEON Kernels (Compiled with -mfpu=vfpv3-d16, ZERO D16..D31!)
 * ============================================================================ */

/* Unpack `n_frames` (multiple of 4) packed 24-bit signed LE stereo frames (6 B/frame)
 * into interleaved `i32 lr[2 * n_frames]` (`L0, R0, L1, R1, ...`). */
__attribute__((noinline))
static void aud_unpack24_stereo_block(const u8 *src, i32 *dst_lr, u32 n_frames) {
#if defined(__arm__) && defined(__ARM_NEON) && !defined(__thumb__)
    u32 n4 = n_frames >> 2; /* 4 stereo frames = 8 x 24-bit samples = 24 bytes */
    if (n4 > 0u) {
        __asm__ volatile(
            ".fpu neon\n\t"
            "1:\n\t"
            "vld3.8    {d0, d1, d2}, [%[s]]!\n\t"
            "vmovl.u8  q2, d0\n\t"
            "vmovl.u8  q3, d1\n\t"
            "vsli.16   q2, q3, #8\n\t"
            "vmovl.s8  q3, d2\n\t"
            "vmovl.u16 q0, d4\n\t"
            "vmovl.s16 q1, d6\n\t"
            "vsli.32   q0, q1, #16\n\t"
            "vst1.32   {q0}, [%[d]]!\n\t"
            "vmovl.u16 q0, d5\n\t"
            "vmovl.s16 q1, d7\n\t"
            "vsli.32   q0, q1, #16\n\t"
            "vst1.32   {q0}, [%[d]]!\n\t"
            "subs      %[cnt], %[cnt], #1\n\t"
            "bne       1b\n\t"
            ".fpu vfpv3-d16\n\t"
            : [s] "+r"(src), [d] "+r"(dst_lr), [cnt] "+r"(n4)
            :
            : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory"
        );
    }
    u32 rem = n_frames & 3u;
#else
    u32 rem = n_frames;
#endif
    while (rem--) {
        u32 l = (u32)src[0] | ((u32)src[1] << 8) | ((u32)src[2] << 16);
        u32 r = (u32)src[3] | ((u32)src[4] << 8) | ((u32)src[5] << 16);
        if ((l & 0x00800000u) != 0u) l |= 0xFF000000u;
        if ((r & 0x00800000u) != 0u) r |= 0xFF000000u;
        dst_lr[0] = (i32)l;
        dst_lr[1] = (i32)r;
        src += 6;
        dst_lr += 2;
    }
}

/* Pack `n_frames` interleaved `i32 lr[2 * n_frames]` into packed 24-bit signed LE
 * stereo frames (6 B/frame) with exact signed 24-bit saturation [-8388608, +8388607]. */
__attribute__((noinline))
static void aud_pack24_stereo_block(const i32 *src_lr, u8 *dst, u32 n_frames) {
#if defined(__arm__) && defined(__ARM_NEON) && !defined(__thumb__)
    u32 n4 = n_frames >> 2;
    if (n4 > 0u) {
        __asm__ volatile(
            ".fpu neon\n\t"
            "1:\n\t"
            "vld1.32   {q0, q1}, [%[s]]!\n\t"
            "vqshl.s32 q0, q0, #8\n\t"
            "vqshl.s32 q1, q1, #8\n\t"
            "vshr.s32  q0, q0, #8\n\t"
            "vshr.s32  q1, q1, #8\n\t"
            "vmovn.i32 d4, q0\n\t"
            "vmovn.i32 d5, q1\n\t"
            "vshrn.i32 d6, q0, #16\n\t"
            "vshrn.i32 d7, q1, #16\n\t"
            "vmovn.i16 d0, q2\n\t"
            "vshrn.i16 d1, q2, #8\n\t"
            "vmovn.i16 d2, q3\n\t"
            "vst3.8    {d0, d1, d2}, [%[d]]!\n\t"
            "subs      %[cnt], %[cnt], #1\n\t"
            "bne       1b\n\t"
            ".fpu vfpv3-d16\n\t"
            : [s] "+r"(src_lr), [d] "+r"(dst), [cnt] "+r"(n4)
            :
            : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory"
        );
    }
    u32 rem = n_frames & 3u;
#else
    u32 rem = n_frames;
#endif
    while (rem--) {
        u32 l = (u32)aud_clamp24(src_lr[0]);
        u32 r = (u32)aud_clamp24(src_lr[1]);
        dst[0] = (u8)(l & 0xFFu);
        dst[1] = (u8)((l >> 8) & 0xFFu);
        dst[2] = (u8)((l >> 16) & 0xFFu);
        dst[3] = (u8)(r & 0xFFu);
        dst[4] = (u8)((r >> 8) & 0xFFu);
        dst[5] = (u8)((r >> 16) & 0xFFu);
        src_lr += 2;
        dst += 6;
    }
}

/* Shift `n_frames` interleaved stereo i32 samples left by 5 (Q0 -> Q5) or right by 5 (Q5 -> Q0, rounded). */
__attribute__((noinline))
static void aud_stereo_shift_q5(i32 *lr, u32 n_frames, u32 to_q5) {
#if defined(__arm__) && defined(__ARM_NEON) && !defined(__thumb__)
    u32 n2 = n_frames >> 1; /* 2 stereo frames = 4 x i32 = 1 q-reg */
    if (n2 > 0u) {
        if (to_q5 != 0u) {
            __asm__ volatile(
                ".fpu neon\n\t"
                "1:\n\t"
                "vld1.32  {q0}, [%[p]]\n\t"
                "vshl.s32 q0, q0, #5\n\t"
                "vst1.32  {q0}, [%[p]]!\n\t"
                "subs     %[cnt], %[cnt], #1\n\t"
                "bne      1b\n\t"
                ".fpu vfpv3-d16\n\t"
                : [p] "+r"(lr), [cnt] "+r"(n2)
                :
                : "d0", "d1", "cc", "memory"
            );
        } else {
            __asm__ volatile(
                ".fpu neon\n\t"
                "1:\n\t"
                "vld1.32   {q0}, [%[p]]\n\t"
                "vrshr.s32 q0, q0, #5\n\t"
                "vst1.32   {q0}, [%[p]]!\n\t"
                "subs      %[cnt], %[cnt], #1\n\t"
                "bne       1b\n\t"
                ".fpu vfpv3-d16\n\t"
                : [p] "+r"(lr), [cnt] "+r"(n2)
                :
                : "d0", "d1", "cc", "memory"
            );
        }
    }
    u32 rem = n_frames & 1u;
#else
    u32 rem = n_frames;
#endif
    while (rem--) {
        if (to_q5 != 0u) {
            lr[0] = (i32)((u32)lr[0] << 5);
            lr[1] = (i32)((u32)lr[1] << 5);
        } else {
            lr[0] = (lr[0] + 16) >> 5;
            lr[1] = (lr[1] + 16) >> 5;
        }
        lr += 2;
    }
}

/* Stereo-parallel 2nd-order HPF biquad stage (`b1 = -2*b0, b2 = b0`) with Q28 coeffs
 * and 64-bit MAC. Strictly caller-saved D0..D7 NEON on ARMv7 (~14 insns/stereo frame!). */
__attribute__((noinline))
static void aud_hpf_biquad_stereo_q28(ProAudBiquadStereoState *bq,
                                      const ProAudHpfCoeffsQ28 *c,
                                      i32 *lr,
                                      u32 n_frames) {
    if (n_frames == 0u) {
        return;
    }
#if defined(__arm__) && defined(__ARM_NEON) && !defined(__thumb__)
    i32 b0 = c->b0;
    i32 a1 = c->a1;
    i32 a2 = c->a2;
    i32 *p = lr;
    u32 cnt = n_frames;
    __asm__ volatile(
        ".fpu neon\n\t"
        "vld1.32   {d3, d4, d5, d6}, [%[st]]\n\t"
        "1:\n\t"
        "vld1.32   {d2}, [%[p]]\n\t"
        "vsub.s32  d7, d2, d3\n\t"
        "vsub.s32  d7, d7, d3\n\t"
        "vadd.s32  d7, d7, d4\n\t"
        "vmov      d4, d3\n\t"
        "vmov      d3, d2\n\t"
        "vdup.32   d2, %[b0]\n\t"
        "vmull.s32 q0, d7, d2\n\t"
        "vdup.32   d2, %[a1]\n\t"
        "vmlsl.s32 q0, d5, d2\n\t"
        "vdup.32   d2, %[a2]\n\t"
        "vmlsl.s32 q0, d6, d2\n\t"
        "vrshrn.s64 d2, q0, #28\n\t"
        "vmov      d6, d5\n\t"
        "vmov      d5, d2\n\t"
        "vst1.32   {d2}, [%[p]]!\n\t"
        "subs      %[cnt], %[cnt], #1\n\t"
        "bne       1b\n\t"
        "vst1.32   {d3, d4, d5, d6}, [%[st]]\n\t"
        ".fpu vfpv3-d16\n\t"
        : [p] "+r"(p), [cnt] "+r"(cnt)
        : [st] "r"(bq), [b0] "r"(b0), [a1] "r"(a1), [a2] "r"(a2)
        : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory"
    );
#else
    i32 x1_l = bq->x1_l, x1_r = bq->x1_r;
    i32 x2_l = bq->x2_l, x2_r = bq->x2_r;
    i32 y1_l = bq->y1_l, y1_r = bq->y1_r;
    i32 y2_l = bq->y2_l, y2_r = bq->y2_r;
    const i64 b0 = (i64)c->b0;
    const i64 a1 = (i64)c->a1;
    const i64 a2 = (i64)c->a2;

    for (u32 i = 0u; i < n_frames; ++i) {
        i32 x0_l = lr[i * 2u];
        i32 x0_r = lr[i * 2u + 1u];

        i64 dl = (i64)x0_l - 2 * (i64)x1_l + (i64)x2_l;
        i64 dr = (i64)x0_r - 2 * (i64)x1_r + (i64)x2_r;

        i64 accl = dl * b0 - (i64)y1_l * a1 - (i64)y2_l * a2;
        i64 accr = dr * b0 - (i64)y1_r * a1 - (i64)y2_r * a2;

        i32 y0_l = (i32)((accl + (1LL << 27)) >> 28);
        i32 y0_r = (i32)((accr + (1LL << 27)) >> 28);

        x2_l = x1_l; x1_l = x0_l;
        y2_l = y1_l; y1_l = y0_l;
        x2_r = x1_r; x1_r = x0_r;
        y2_r = y1_r; y1_r = y0_r;

        lr[i * 2u]      = y0_l;
        lr[i * 2u + 1u] = y0_r;
    }
    bq->x1_l = x1_l; bq->x1_r = x1_r;
    bq->x2_l = x2_l; bq->x2_r = x2_r;
    bq->y1_l = y1_l; bq->y1_r = y1_r;
    bq->y2_l = y2_l; bq->y2_r = y2_r;
#endif
}

/* ITU-R BS.1770-4 K-Weighting (Stage 1 High-Shelf +4 dB in D0..D7 NEON + Stage 2 RLB HPF)
 * + stereo energy sum (`sum(L^2 + R^2)` in `u64`). Uses caller-provided `kbuf` (0 stack!). */
__attribute__((noinline))
static u64 aud_kweight_energy_chunk(ProAudBiquadStereoState *s1,
                                    ProAudBiquadStereoState *s2,
                                    const i32 *lr,
                                    i32 *kbuf,
                                    u32 n_frames) {
    u64 sum_sq = 0u;
    if (n_frames == 0u || n_frames > PRO_AUD_CHUNK_FRAMES) {
        return 0u;
    }

#if defined(__arm__) && defined(__ARM_NEON) && !defined(__thumb__)
    {
        const i32 *src = lr;
        i32 *dst = kbuf;
        u32 cnt = n_frames;
        const i32 *cp = kBs1770S1Q28;
        __asm__ volatile(
            ".fpu neon\n\t"
            "vld1.32   {d3, d4, d5, d6}, [%[st]]\n\t"
            "1:\n\t"
            "vld1.32   {d2}, [%[src]]!\n\t"
            "vshl.s32  d2, d2, #3\n\t"
            "vld1.32   {d7[]}, [%[cp]]\n\t"
            "vmull.s32 q0, d2, d7\n\t"
            "add       %[cp], %[cp], #4\n\t"
            "vld1.32   {d7[]}, [%[cp]]\n\t"
            "vmlal.s32 q0, d3, d7\n\t"
            "add       %[cp], %[cp], #4\n\t"
            "vld1.32   {d7[]}, [%[cp]]\n\t"
            "vmlal.s32 q0, d4, d7\n\t"
            "add       %[cp], %[cp], #4\n\t"
            "vld1.32   {d7[]}, [%[cp]]\n\t"
            "vmlsl.s32 q0, d5, d7\n\t"
            "add       %[cp], %[cp], #4\n\t"
            "vld1.32   {d7[]}, [%[cp]]\n\t"
            "vmlsl.s32 q0, d6, d7\n\t"
            "sub       %[cp], %[cp], #16\n\t"
            "vmov      d4, d3\n\t"
            "vmov      d3, d2\n\t"
            "vrshrn.s64 d2, q0, #28\n\t"
            "vmov      d6, d5\n\t"
            "vmov      d5, d2\n\t"
            "vst1.32   {d2}, [%[dst]]!\n\t"
            "subs      %[cnt], %[cnt], #1\n\t"
            "bne       1b\n\t"
            "vst1.32   {d3, d4, d5, d6}, [%[st]]\n\t"
            ".fpu vfpv3-d16\n\t"
            : [src] "+r"(src), [dst] "+r"(dst), [cnt] "+r"(cnt), [cp] "+r"(cp)
            : [st] "r"(s1)
            : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory"
        );
    }
#else
    {
        i32 x1_l = s1->x1_l, x1_r = s1->x1_r;
        i32 x2_l = s1->x2_l, x2_r = s1->x2_r;
        i32 y1_l = s1->y1_l, y1_r = s1->y1_r;
        i32 y2_l = s1->y2_l, y2_r = s1->y2_r;
        const i64 b0 = (i64)kBs1770S1Q28[0];
        const i64 b1 = (i64)kBs1770S1Q28[1];
        const i64 b2 = (i64)kBs1770S1Q28[2];
        const i64 a1 = (i64)kBs1770S1Q28[3];
        const i64 a2 = (i64)kBs1770S1Q28[4];

        for (u32 i = 0u; i < n_frames; ++i) {
            i32 x0_l = (i32)((u32)lr[i * 2u] << 3);
            i32 x0_r = (i32)((u32)lr[i * 2u + 1u] << 3);
            i64 accl = (i64)x0_l * b0 + (i64)x1_l * b1 + (i64)x2_l * b2
                     - (i64)y1_l * a1 - (i64)y2_l * a2;
            i64 accr = (i64)x0_r * b0 + (i64)x1_r * b1 + (i64)x2_r * b2
                     - (i64)y1_r * a1 - (i64)y2_r * a2;
            i32 y0_l = (i32)((accl + (1LL << 27)) >> 28);
            i32 y0_r = (i32)((accr + (1LL << 27)) >> 28);
            x2_l = x1_l; x1_l = x0_l; y2_l = y1_l; y1_l = y0_l;
            x2_r = x1_r; x1_r = x0_r; y2_r = y1_r; y1_r = y0_r;
            kbuf[i * 2u]      = y0_l;
            kbuf[i * 2u + 1u] = y0_r;
        }
        s1->x1_l = x1_l; s1->x1_r = x1_r;
        s1->x2_l = x2_l; s1->x2_r = x2_r;
        s1->y1_l = y1_l; s1->y1_r = y1_r;
        s1->y2_l = y2_l; s1->y2_r = y2_r;
    }
#endif

    /* Stage 2: 38 Hz RLB HPF (D0..D7 NEON stereo biquad!) */
    static const ProAudHpfCoeffsQ28 kRlbC = { 268435456, -534199296, 265770496 };
    aud_hpf_biquad_stereo_q28(s2, &kRlbC, kbuf, n_frames);

    /* Accumulate sum(L^2 + R^2) back in 24-bit scale (kbuf is Q3 -> vrshr #3) */
#if defined(__arm__) && defined(__ARM_NEON) && !defined(__thumb__)
    {
        u32 n2 = n_frames; /* n_frames stereo pairs = 2*n_frames i32s */
        const i32 *kp = kbuf;
        u64 acc_pair[2];
        __asm__ volatile(
            ".fpu neon\n\t"
            "vmov.i64  q0, #0\n\t"
            "1:\n\t"
            "vld1.32   {d2}, [%[kp]]!\n\t"
            "vrshr.s32 d2, d2, #3\n\t"
            "vmlal.s32 q0, d2, d2\n\t"
            "subs      %[cnt], %[cnt], #1\n\t"
            "bne       1b\n\t"
            "vst1.64   {q0}, [%[out]]\n\t"
            ".fpu vfpv3-d16\n\t"
            : [kp] "+r"(kp), [cnt] "+r"(n2)
            : [out] "r"(acc_pair)
            : "d0", "d1", "d2", "cc", "memory"
        );
        sum_sq = acc_pair[0] + acc_pair[1];
    }
#else
    for (u32 i = 0u; i < n_frames * 2u; ++i) {
        i32 v = (kbuf[i] + 4) >> 3;
        sum_sq += (u64)((i64)v * (i64)v);
    }
#endif
    return sum_sq;
}

/* D0..D7-only NEON stereo peak scan: returns max(|L|) in *out_l and max(|R|) in *out_r. */
__attribute__((noinline))
static void aud_stereo_peak_chunk(const i32 *lr, u32 n_frames, i32 *out_l, i32 *out_r) {
    i32 pl = 0, pr = 0;
#if defined(__arm__) && defined(__ARM_NEON) && !defined(__thumb__)
    u32 n2 = n_frames >> 1; /* 2 stereo frames = 4 x i32 = 1 q-reg */
    if (n2 > 0u) {
        i32 tmp[2];
        __asm__ volatile(
            ".fpu neon\n\t"
            "vmov.i32  q0, #0\n\t"
            "1:\n\t"
            "vld1.32   {q1}, [%[p]]!\n\t"
            "vqabs.s32 q1, q1\n\t"
            "vmax.s32  q0, q0, q1\n\t"
            "subs      %[cnt], %[cnt], #1\n\t"
            "bne       1b\n\t"
            "vmax.s32  d0, d0, d1\n\t"
            "vst1.32   {d0}, [%[out]]\n\t"
            ".fpu vfpv3-d16\n\t"
            : [p] "+r"(lr), [cnt] "+r"(n2)
            : [out] "r"(tmp)
            : "d0", "d1", "d2", "d3", "cc", "memory"
        );
        pl = tmp[0];
        pr = tmp[1];
    }
    u32 rem = n_frames & 1u;
#else
    u32 rem = n_frames;
#endif
    while (rem--) {
        i32 al = aud_abs32(lr[0]);
        i32 ar = aud_abs32(lr[1]);
        if (al > pl) pl = al;
        if (ar > pr) pr = ar;
        lr += 2;
    }
    *out_l = pl;
    *out_r = pr;
}

/* Scan max of 96-sample lookahead ring window */
__attribute__((noinline))
static i32 aud_lookahead_window_max(const i32 *tp_ring, u32 rd_idx, u32 len) {
    i32 best = 0;
    /* Split ring [rd_idx .. (rd_idx + len) & 127) into at most 2 contiguous spans */
    u32 first = PRO_AUD_LOOKAHEAD_RING_LEN - rd_idx;
    if (first > len) {
        first = len;
    }
    const i32 *p = tp_ring + rd_idx;
    for (u32 i = 0u; i < first; ++i) {
        if (p[i] > best) best = p[i];
    }
    u32 second = len - first;
    for (u32 i = 0u; i < second; ++i) {
        if (tp_ring[i] > best) best = tp_ring[i];
    }
    return best;
}

/* ============================================================================
 * 6. DSP Engine Init, Config & Main 24-bit Packed Block Processor
 * ============================================================================ */

void pro_audio_dsp_init(ProAudioDspState *st, const ProAudioDspConfig *cfg) {
    if (st == NULL) {
        return;
    }
    aud_zero_bytes(st, (u32)sizeof(*st));
    st->magic = PRO_AUD_DSP_MAGIC;
    st->env_gain_q30 = PRO_AUD_Q30_ONE;
    st->min_gain_q30_block = PRO_AUD_Q30_ONE;
    st->last_meter.peak_l_dbfs_x10      = (i16)-960;
    st->last_meter.peak_r_dbfs_x10      = (i16)-960;
    st->last_meter.true_peak_l_dbtp_x10 = (i16)-960;
    st->last_meter.true_peak_r_dbtp_x10 = (i16)-960;
    st->last_meter.lufs_momentary_x10   = (i16)-700;
    st->last_meter.lufs_short_term_x10  = (i16)-700;
    if (cfg != NULL) {
        pro_audio_dsp_set_config(st, cfg);
    } else {
        st->cfg.limiter_release_ms = 120;
        st->cfg.meter_enable = 1u;
    }
}

void pro_audio_dsp_set_config(ProAudioDspState *st, const ProAudioDspConfig *cfg) {
    if (st == NULL || cfg == NULL) {
        return;
    }
    u8 old_hpf = st->cfg.hpf_mode;
    st->cfg = *cfg;
    if (st->cfg.hpf_mode >= (u8)PRO_AUD_HPF_COUNT) {
        st->cfg.hpf_mode = (u8)PRO_AUD_HPF_OFF;
    }
    if (st->cfg.safety_mode > (u8)PRO_AUD_SAFETY_MONO_SUM) {
        st->cfg.safety_mode = (u8)PRO_AUD_SAFETY_OFF;
    }
    if (st->cfg.limiter_mode > (u8)PRO_AUD_LIM_M30_DBTP) {
        st->cfg.limiter_mode = (u8)PRO_AUD_LIM_M10_DBTP;
    }
    if (st->cfg.limiter_release_ms < 30) {
        st->cfg.limiter_release_ms = (st->cfg.limiter_release_ms == 0) ? 120 : 30;
    }
    if (st->cfg.limiter_release_ms > 500) {
        st->cfg.limiter_release_ms = 500;
    }
    /* Clear HPF state cleanly on cutoff change to prevent transient thump */
    if (st->cfg.hpf_mode != old_hpf) {
        aud_zero_bytes(&st->hpf_s1, (u32)sizeof(st->hpf_s1));
        aud_zero_bytes(&st->hpf_s2, (u32)sizeof(st->hpf_s2));
    }
}

__attribute__((noinline))
static i32 aud_limiter_chunk(ProAudioDspState *st,
                             i32 *lr,
                             u32 chunk,
                             i32 ceiling,
                             u32 rel_coeff_q16,
                             u32 *wr_io,
                             i32 *win_max_io,
                             u32 *min_gain_io) {
    u32 wr = *wr_io;
    i32 win_max_tp = *win_max_io;
    u32 env_q30 = st->env_gain_q30;
    u32 min_gain_q30 = *min_gain_io;
    i32 m_hl0 = st->tp_hist_l[0], m_hl1 = st->tp_hist_l[1], m_hl2 = st->tp_hist_l[2];
    i32 m_hr0 = st->tp_hist_r[0], m_hr1 = st->tp_hist_r[1], m_hr2 = st->tp_hist_r[2];

    i32 c_pl = 0, c_pr = 0;
    aud_stereo_peak_chunk(lr, chunk, &c_pl, &c_pr);
    i32 c_max = (c_pl > c_pr) ? c_pl : c_pr;
    i32 safe_thresh = (ceiling >> 2) * 3; /* 0.75 * ceiling < 0.80 * ceiling */
    i32 h_max = aud_abs32(m_hl0);
    i32 t;
    if ((t = aud_abs32(m_hl1)) > h_max) h_max = t;
    if ((t = aud_abs32(m_hl2)) > h_max) h_max = t;
    if ((t = aud_abs32(m_hr0)) > h_max) h_max = t;
    if ((t = aud_abs32(m_hr1)) > h_max) h_max = t;
    if ((t = aud_abs32(m_hr2)) > h_max) h_max = t;

    if (c_max <= safe_thresh && h_max <= safe_thresh &&
        win_max_tp <= ceiling && env_q30 == PRO_AUD_Q30_ONE) {
        for (u32 i = 0u; i < chunk; ++i) {
            u32 rd = (wr + PRO_AUD_LOOKAHEAD_RING_LEN - PRO_AUD_LOOKAHEAD_FRAMES) & PRO_AUD_LOOKAHEAD_RING_MASK;
            i32 in_l = lr[i * 2u];
            i32 in_r = lr[i * 2u + 1u];
            lr[i * 2u]      = st->la_l[rd];
            lr[i * 2u + 1u] = st->la_r[rd];
            st->la_l[wr]  = in_l;
            st->la_r[wr]  = in_r;
            st->la_tp[wr] = c_max;
            wr = (wr + 1u) & PRO_AUD_LOOKAHEAD_RING_MASK;
        }
        u32 t0 = (wr + PRO_AUD_LOOKAHEAD_RING_LEN - 3u) & PRO_AUD_LOOKAHEAD_RING_MASK;
        u32 t1 = (wr + PRO_AUD_LOOKAHEAD_RING_LEN - 2u) & PRO_AUD_LOOKAHEAD_RING_MASK;
        u32 t2 = (wr + PRO_AUD_LOOKAHEAD_RING_LEN - 1u) & PRO_AUD_LOOKAHEAD_RING_MASK;
        m_hl0 = st->la_l[t0]; m_hl1 = st->la_l[t1]; m_hl2 = st->la_l[t2];
        m_hr0 = st->la_r[t0]; m_hr1 = st->la_r[t1]; m_hr2 = st->la_r[t2];
        if (c_max > win_max_tp) win_max_tp = c_max;
    } else {
        for (u32 i = 0u; i < chunk; ++i) {
            i32 in_l = lr[i * 2u];
            i32 in_r = lr[i * 2u + 1u];

            i32 mid_l = (9 * (m_hl1 + m_hl2) - (m_hl0 + in_l) + 8) >> 4;
            i32 mid_r = (9 * (m_hr1 + m_hr2) - (m_hr0 + in_r) + 8) >> 4;
            m_hl0 = m_hl1; m_hl1 = m_hl2; m_hl2 = in_l;
            m_hr0 = m_hr1; m_hr1 = m_hr2; m_hr2 = in_r;

            i32 tp_in = aud_abs32(in_l);
            if ((t = aud_abs32(in_r))  > tp_in) tp_in = t;
            if ((t = aud_abs32(mid_l)) > tp_in) tp_in = t;
            if ((t = aud_abs32(mid_r)) > tp_in) tp_in = t;

            u32 rd = (wr + PRO_AUD_LOOKAHEAD_RING_LEN - PRO_AUD_LOOKAHEAD_FRAMES) & PRO_AUD_LOOKAHEAD_RING_MASK;
            i32 del_l  = st->la_l[rd];
            i32 del_r  = st->la_r[rd];
            i32 del_tp = st->la_tp[rd];

            st->la_l[wr]  = in_l;
            st->la_r[wr]  = in_r;
            st->la_tp[wr] = tp_in;
            wr = (wr + 1u) & PRO_AUD_LOOKAHEAD_RING_MASK;

            if (tp_in >= win_max_tp) {
                win_max_tp = tp_in;
            } else if (del_tp >= win_max_tp && win_max_tp > ceiling) {
                u32 rd_next = (wr + PRO_AUD_LOOKAHEAD_RING_LEN - PRO_AUD_LOOKAHEAD_FRAMES) & PRO_AUD_LOOKAHEAD_RING_MASK;
                win_max_tp = aud_lookahead_window_max(st->la_tp, rd_next, PRO_AUD_LOOKAHEAD_FRAMES);
            }

            if (win_max_tp <= ceiling && env_q30 == PRO_AUD_Q30_ONE && del_tp <= ceiling) {
                lr[i * 2u]      = del_l;
                lr[i * 2u + 1u] = del_r;
                continue;
            }

            u32 tgt_q30 = (win_max_tp > ceiling)
                ? aud_ratio_q30_u32((u32)ceiling, (u32)win_max_tp)
                : PRO_AUD_Q30_ONE;

            if (tgt_q30 < env_q30) {
                u32 diff = env_q30 - tgt_q30;
                u32 step = (diff + 15u) >> 4;
                env_q30 = (step >= diff) ? tgt_q30 : (env_q30 - step);
            } else if (tgt_q30 > env_q30) {
                u32 diff = tgt_q30 - env_q30;
                u32 step = (u32)(((u64)diff * (u64)rel_coeff_q16 + 32768u) >> 16);
                if (step == 0u) step = 1u;
                env_q30 = (step >= diff) ? tgt_q30 : (env_q30 + step);
            }

            if (del_tp > ceiling) {
                u32 hard_q30 = aud_ratio_q30_u32((u32)ceiling, (u32)del_tp);
                if (env_q30 > hard_q30) {
                    env_q30 = hard_q30;
                }
            }
            if (env_q30 < min_gain_q30) {
                min_gain_q30 = env_q30;
            }

            i32 out_l = (i32)(((i64)del_l * (i64)env_q30 + (1LL << 29)) >> 30);
            i32 out_r = (i32)(((i64)del_r * (i64)env_q30 + (1LL << 29)) >> 30);
            if (out_l >  ceiling) out_l =  ceiling;
            if (out_l < -ceiling) out_l = -ceiling;
            if (out_r >  ceiling) out_r =  ceiling;
            if (out_r < -ceiling) out_r = -ceiling;

            lr[i * 2u]      = out_l;
            lr[i * 2u + 1u] = out_r;
        }
        st->env_gain_q30 = env_q30;
    }

    st->tp_hist_l[0] = m_hl0; st->tp_hist_l[1] = m_hl1; st->tp_hist_l[2] = m_hl2;
    st->tp_hist_r[0] = m_hr0; st->tp_hist_r[1] = m_hr1; st->tp_hist_r[2] = m_hr2;
    *wr_io = wr;
    *win_max_io = win_max_tp;
    *min_gain_io = min_gain_q30;
    return 0;
}

__attribute__((noinline))
static i16 aud_sum_to_lufs_x10(u64 sum, u32 count) {
    if (sum == 0u) return (i16)-700;
    i32 v = aud_log10_x1000_u64(sum) - aud_log10_x1000_u64((u64)count) - 9100;
    i32 x10 = (v >= 0) ? ((v + 5) / 10) : ((v - 5) / 10);
    if (x10 < -700) x10 = -700;
    if (x10 >   30) x10 =   30;
    return (i16)x10;
}

i32 pro_audio_dsp_process_packed24(ProAudioDspState *st,
                                   u8 *packed24_buf,
                                   u32 num_frames,
                                   ProAudMeterCbFn meter_cb_opt) {
    if (st == NULL || packed24_buf == NULL) {
        return -1;
    }
    if (st->magic != PRO_AUD_DSP_MAGIC) {
        return -2;
    }
    if (num_frames == 0u) {
        return 0;
    }

    const u8  hpf_mode    = st->cfg.hpf_mode;
    const u8  safety_mode = st->cfg.safety_mode;
    const u8  lim_mode    = st->cfg.limiter_mode;
    const u8  meter_en    = st->cfg.meter_enable;
    const i32 ceiling     = kLimiterCeilLin24[lim_mode & 3u];

    /* Release coefficient in Q16: 65536 / (release_ms * 48) */
    u32 rel_samples = (u32)st->cfg.limiter_release_ms * 48u;
    if (rel_samples < 1440u) {
        rel_samples = 1440u;
    }
    const u32 rel_coeff_q16 = (65536u + (rel_samples >> 1)) / rel_samples;

    i32 peak_l = 0, peak_r = 0;
    i32 tp_l_max = 0, tp_r_max = 0;
    u64 k_sum_sq = 0u;
    u32 min_gain_q30 = PRO_AUD_Q30_ONE;

    /* Track current lookahead window max lazily to avoid O(96) scans on quiet audio */
    u32 wr = st->la_wr_idx & PRO_AUD_LOOKAHEAD_RING_MASK;
    i32 win_max_tp = 0;
    if (lim_mode != (u8)PRO_AUD_LIM_OFF) {
        u32 rd0 = (wr + PRO_AUD_LOOKAHEAD_RING_LEN - PRO_AUD_LOOKAHEAD_FRAMES) & PRO_AUD_LOOKAHEAD_RING_MASK;
        win_max_tp = aud_lookahead_window_max(st->la_tp, rd0, PRO_AUD_LOOKAHEAD_FRAMES);
    }

    i32 *lr = st->work_lr;
    u32 processed = 0u;

    while (processed < num_frames) {
        u32 chunk = num_frames - processed;
        if (chunk > PRO_AUD_CHUNK_FRAMES) {
            chunk = PRO_AUD_CHUNK_FRAMES;
        }
        u8 *chunk_ptr = packed24_buf + processed * 6u;

        /* 0. D0..D7 NEON unpack 24-bit packed stereo -> interleaved i32 L/R */
        aud_unpack24_stereo_block(chunk_ptr, lr, chunk);

        /* 1. Stage 1: 24 dB/oct Linkwitz-Riley HPF (2 cascaded Q5 x Q28 Butterworth stages) */
        if (hpf_mode != (u8)PRO_AUD_HPF_OFF && hpf_mode < (u8)PRO_AUD_HPF_COUNT) {
            const ProAudHpfCoeffsQ28 *hc = &kLr4HpfCoeffsQ28[hpf_mode];
            aud_stereo_shift_q5(lr, chunk, 1u);
            aud_hpf_biquad_stereo_q28(&st->hpf_s1, hc, lr, chunk);
            aud_hpf_biquad_stereo_q28(&st->hpf_s2, hc, lr, chunk);
            aud_stereo_shift_q5(lr, chunk, 0u);
        }

        /* 2. Stage 2: Dual-Mono Safety Track (runs pre-limiter so safety preserves -12 dB!) */
        if (safety_mode != (u8)PRO_AUD_SAFETY_OFF) {
            if (safety_mode == (u8)PRO_AUD_SAFETY_L_TO_R_M12DB) {
                for (u32 i = 0u; i < chunk; ++i) {
                    lr[i * 2u + 1u] = lr[i * 2u] >> 2;
                }
            } else if (safety_mode == (u8)PRO_AUD_SAFETY_L_TO_R_M6DB) {
                for (u32 i = 0u; i < chunk; ++i) {
                    lr[i * 2u + 1u] = lr[i * 2u] >> 1;
                }
            } else if (safety_mode == (u8)PRO_AUD_SAFETY_R_TO_L_M12DB) {
                for (u32 i = 0u; i < chunk; ++i) {
                    lr[i * 2u] = lr[i * 2u + 1u] >> 2;
                }
            } else if (safety_mode == (u8)PRO_AUD_SAFETY_MONO_SUM) {
                for (u32 i = 0u; i < chunk; ++i) {
                    i32 m = (lr[i * 2u] + lr[i * 2u + 1u]) >> 1;
                    lr[i * 2u] = m;
                    lr[i * 2u + 1u] = m;
                }
            }
        }

        /* 3. Stage 3: 2 ms (96-sample) Lookahead True-Peak Brickwall Limiter */
        if (lim_mode != (u8)PRO_AUD_LIM_OFF) {
            (void)aud_limiter_chunk(st, lr, chunk, ceiling, rel_coeff_q16,
                                    &wr, &win_max_tp, &min_gain_q30);
        }

        /* 4. Stage 4: D0..D7 NEON Sample Peak + Seamless Cross-Chunk 2x True-Peak + BS.1770-4 LUFS */
        if (meter_en != 0u) {
            i32 c_pl = 0, c_pr = 0;
            aud_stereo_peak_chunk(lr, chunk, &c_pl, &c_pr);
            if (c_pl > peak_l) peak_l = c_pl;
            if (c_pr > peak_r) peak_r = c_pr;
            if (c_pl > tp_l_max) tp_l_max = c_pl;
            if (c_pr > tp_r_max) tp_r_max = c_pr;

            /* Carry 3-sample output history across 16-frame chunk boundaries so ZERO
             * inter-sample midpoints are missed! Only run 4-tap Catmull-Rom when
             * 1.25 * max(chunk, hist) can exceed current tp_max. */
            i32 ol0 = st->out_tp_hist_l[0], ol1 = st->out_tp_hist_l[1], ol2 = st->out_tp_hist_l[2];
            i32 or0 = st->out_tp_hist_r[0], or1 = st->out_tp_hist_r[1], or2 = st->out_tp_hist_r[2];
            i32 hl_max = c_pl, hr_max = c_pr;
            i32 tv;
            if ((tv = aud_abs32(ol0)) > hl_max) hl_max = tv;
            if ((tv = aud_abs32(ol1)) > hl_max) hl_max = tv;
            if ((tv = aud_abs32(ol2)) > hl_max) hl_max = tv;
            if ((tv = aud_abs32(or0)) > hr_max) hr_max = tv;
            if ((tv = aud_abs32(or1)) > hr_max) hr_max = tv;
            if ((tv = aud_abs32(or2)) > hr_max) hr_max = tv;

            if ((hl_max + (hl_max >> 2)) > tp_l_max || (hr_max + (hr_max >> 2)) > tp_r_max) {
                for (u32 i = 0u; i < chunk; ++i) {
                    i32 xl = lr[i * 2u];
                    i32 xr = lr[i * 2u + 1u];
                    i32 cl = aud_abs32((9 * (ol1 + ol2) - (ol0 + xl) + 8) >> 4);
                    i32 cr = aud_abs32((9 * (or1 + or2) - (or0 + xr) + 8) >> 4);
                    if (cl > tp_l_max) tp_l_max = cl;
                    if (cr > tp_r_max) tp_r_max = cr;
                    ol0 = ol1; ol1 = ol2; ol2 = xl;
                    or0 = or1; or1 = or2; or2 = xr;
                }
            } else if (chunk >= 3u) {
                ol0 = lr[(chunk - 3u) * 2u];      or0 = lr[(chunk - 3u) * 2u + 1u];
                ol1 = lr[(chunk - 2u) * 2u];      or1 = lr[(chunk - 2u) * 2u + 1u];
                ol2 = lr[(chunk - 1u) * 2u];      or2 = lr[(chunk - 1u) * 2u + 1u];
            } else {
                for (u32 i = 0u; i < chunk; ++i) {
                    ol0 = ol1; ol1 = ol2; ol2 = lr[i * 2u];
                    or0 = or1; or1 = or2; or2 = lr[i * 2u + 1u];
                }
            }
            st->out_tp_hist_l[0] = ol0; st->out_tp_hist_l[1] = ol1; st->out_tp_hist_l[2] = ol2;
            st->out_tp_hist_r[0] = or0; st->out_tp_hist_r[1] = or1; st->out_tp_hist_r[2] = or2;

            k_sum_sq += aud_kweight_energy_chunk(&st->kw_s1, &st->kw_s2, lr, st->work_kw, chunk);
        }

        /* 5. D0..D7 NEON pack back to 24-bit signed LE stereo (with 24-bit saturation) */
        if (hpf_mode != (u8)PRO_AUD_HPF_OFF ||
            safety_mode != (u8)PRO_AUD_SAFETY_OFF ||
            lim_mode != (u8)PRO_AUD_LIM_OFF) {
            aud_pack24_stereo_block(lr, chunk_ptr, chunk);
        }

        processed += chunk;
    }

    st->la_wr_idx = wr;
    st->min_gain_q30_block = min_gain_q30;

    /* Update LUFS 400 ms Momentary & 3.0 s Short-Term rings & telemetry */
    if (meter_en != 0u) {
        /* Compute block mean square >> 16 (`e_blk` in [0 .. 2^31]) with ZERO 64-bit div!
         * For standard 720-frame block: k_sum_sq / (720 * 2^16) = ((k_sum_sq >> 20) * 0x05B05B05ULL) >> 32.
         * For general num_frames: shift down until fits in u32, then 32-bit udiv! */
        u32 e_blk;
        if (num_frames == PRO_AUD_DMA_BLOCK_FRAMES && k_sum_sq <= (1ULL << 56)) {
            u64 q20 = k_sum_sq >> 20; /* <= 2^36; q20 * 95443718 <= 6.56e18 < UINT64_MAX */
            /* 2^32 / 45 = 95,443,717.688 -> 0x05B05B06u */
            u64 scaled = (q20 * 95443718ULL) >> 32;
            e_blk = (scaled <= 0x80000000ULL) ? (u32)scaled : 0x80000000u;
        } else {
            u64 s16 = k_sum_sq >> 16;
            u32 sh = 0u;
            while (s16 > 0xFFFFFFFFULL) {
                s16 >>= 1;
                sh += 1u;
            }
            u32 q = (u32)s16 / num_frames;
            u64 scaled = (u64)q << sh;
            e_blk = (sh < 31u && scaled <= 0x80000000ULL) ? (u32)scaled : 0x80000000u;
        }

        u16 lwr = st->lufs_wr_idx;
        if (st->lufs_count >= PRO_AUD_LUFS_SHORT_BLOCKS) {
            st->lufs_sum_short -= (u64)st->lufs_ring[lwr];
        }
        if (st->lufs_count >= PRO_AUD_LUFS_MOMENTARY_BLOCKS) {
            u32 old_m = ((u32)lwr + PRO_AUD_LUFS_SHORT_BLOCKS - PRO_AUD_LUFS_MOMENTARY_BLOCKS)
                        % PRO_AUD_LUFS_SHORT_BLOCKS;
            st->lufs_sum_momentary -= (u64)st->lufs_ring[old_m];
        }
        st->lufs_ring[lwr] = e_blk;
        st->lufs_sum_short     += (u64)e_blk;
        st->lufs_sum_momentary += (u64)e_blk;

        st->lufs_wr_idx = (u16)((lwr + 1u) % PRO_AUD_LUFS_SHORT_BLOCKS);
        if (st->lufs_count < PRO_AUD_LUFS_SHORT_BLOCKS) {
            st->lufs_count++;
        }

        /* Convert mean e_blk -> BS.1770-4 LUFS x 10:
         * Reference full-scale 24-bit unit power = 2^46 >> 16 = 2^30 (`10*log10(2^30) = 90.309 dB`).
         * LUFS = -0.691 + 10*log10(mean_e_blk / 2^30) = 10*log10(mean_e_blk) - 91.000 dB!
         * Note: 90.3090 + 0.6910 = 91.0000 dB EXACTLY!! */
        u32 n_short = (u32)st->lufs_count;
        u32 n_mom   = (n_short < PRO_AUD_LUFS_MOMENTARY_BLOCKS) ? n_short : PRO_AUD_LUFS_MOMENTARY_BLOCKS;

        i16 lufs_m_x10 = aud_sum_to_lufs_x10(st->lufs_sum_momentary, n_mom);
        i16 lufs_s_x10 = aud_sum_to_lufs_x10(st->lufs_sum_short, n_short);

        ProAudioMeterTelemetry *m = &st->last_meter;
        m->peak_l_lin           = peak_l;
        m->peak_r_lin           = peak_r;
        m->true_peak_l_lin      = tp_l_max;
        m->true_peak_r_lin      = tp_r_max;
        m->peak_l_dbfs_x10      = pro_audio_lin24_to_dbfs_x10((u32)peak_l);
        m->peak_r_dbfs_x10      = pro_audio_lin24_to_dbfs_x10((u32)peak_r);
        m->true_peak_l_dbtp_x10 = pro_audio_lin24_to_dbfs_x10((u32)tp_l_max);
        m->true_peak_r_dbtp_x10 = pro_audio_lin24_to_dbfs_x10((u32)tp_r_max);
        m->lufs_momentary_x10   = lufs_m_x10;
        m->lufs_short_term_x10  = lufs_s_x10;
        m->gain_reduction_db_x10 = (min_gain_q30 >= PRO_AUD_Q30_ONE)
            ? (i16)0
            : pro_audio_lin24_to_dbfs_x10(min_gain_q30 >> 7); /* Q30 >> 7 = Q23 (0..8388608) */
        m->bar_l                = pro_audio_lin24_to_ui_bar((u32)tp_l_max);
        m->bar_r                = pro_audio_lin24_to_ui_bar((u32)tp_r_max);
        m->clip_flag_l          = (tp_l_max >= ceiling) ? 1u : 0u;
        m->clip_flag_r          = (tp_r_max >= ceiling) ? 1u : 0u;
        m->blocks_processed++;

        /* Stock 0x0129b910 ABI: callback(r0 = bar_r, r1 = bar_l)! */
        if (meter_cb_opt != NULL) {
            meter_cb_opt((u32)m->bar_r, (u32)m->bar_l);
        }
    }
    return 0;
}

/* ============================================================================
 * 6. Live GFX100S 2.13 TSK_AUDIO / TSK_WAVE Hook Integration (0-NEON, Fail-Open)
 * ========================================================================== */

#if defined(__arm__)
#include "pro_ab_slots.h"
#endif

#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE
#endif

PRO_SHARED_STATE volatile ProAudioLiveTelemetry g_pro_audio_live_telem;

static ProAudioDspState     g_aud_dsp_st;
static volatile u32         g_aud_wave_busy = 0u;
static volatile u32         g_aud_dsp_mode_applied = 0u;

extern u32 gfx_pro_native_menus_get_val(u32 menu_id) __attribute__((weak));
extern u32 gfx_pro_tc_wave_ltc_apply(u8 *lpcm_s24le_stereo, u32 n_stereo_frames) __attribute__((weak));
extern u32 gfx_pro_tc_ltc_requested(void) __attribute__((weak));

static inline u32 aud_tc_ltc_is_active(void) {
    return gfx_pro_tc_wave_ltc_apply && gfx_pro_tc_ltc_requested && gfx_pro_tc_ltc_requested();
}

static inline u32 aud_live_get_mode(void) {
    if (gfx_pro_native_menus_get_val != (u32 (*)(u32))0) {
        u32 v = gfx_pro_native_menus_get_val(PRO_AUD_MENU_ID_DSP);
        return (v <= 3u) ? v : 0u;
    }
    return 0u;
}

static inline void aud_mode_to_dsp_cfg(u32 mode, ProAudioDspConfig *out) {
    out->hpf_mode           = (mode == 1u || mode == 3u) ? (u8)PRO_AUD_HPF_80HZ : (u8)PRO_AUD_HPF_OFF;
    out->safety_mode        = (u8)PRO_AUD_SAFETY_OFF;
    out->limiter_mode       = (mode == 2u || mode == 3u) ? (u8)PRO_AUD_LIM_M10_DBTP : (u8)PRO_AUD_LIM_OFF;
    out->meter_enable       = (mode != 0u) ? 1u : 0u;
    out->limiter_release_ms = 120;
    out->pad0               = 0u;
}

static inline u32 aud_live_valid_sdram_span(const u8 *ptr, u32 byte_len) {
    if (ptr == NULL || byte_len == 0u) {
        return 0u;
    }
#if defined(__arm__)
    u32 addr = (u32)(uintptr_t)ptr;
    u32 last = addr + (byte_len - 1u);
    if (last < addr || addr < PRO_AUD_MIN_VALID_SDRAM_PTR || last > 0x3FF00000u) {
        return 0u;
    }
#endif
    return 1u;
}

#if defined(__arm__)
#define AUD_CTX(type, at) (*(const volatile type *)(uintptr_t)(PRO_AUD_FW_TSK_AUDIO_CTX_ADDR + (at)))
#define AUD_RW   ((ProWm8962RwFn)(uintptr_t)PRO_AUD_FW_CODEC_RW_ADDR)

static u32 g_aud_int_all;   /* the internal microphone's gain step also has to write its other limiter registers */

static u32 g_aud_clip_mode; /* the choice an open clip keeps from start to end */
static u32 g_aud_pending;   /* a choice the chip does not have yet */

/* Stock's recorder task puts the clip's context here when it opens a clip, and all ones when it is closed. The
 * word is 0 before the first clip. */
static u32 aud_clip_open(void) {
    return *(const volatile u32 *)(uintptr_t)PRO_AUD_FW_REC_LINK_ADDR + 1u > 1u;
}

/* The choice to use now, for the chip and for the samples: the menu's, or in a clip the one it started with. */
static u32 aud_mode(void) {
    return aud_clip_open() ? __atomic_load_n(&g_aud_clip_mode, __ATOMIC_ACQUIRE) : aud_live_get_mode();
}

/* In stock's audio task, in place of its call that writes one chip register. No lock and no wait. */
static i32 aud_write(u32 reg, u16 *val, u32 external) {
    u32 mode = aud_mode();
    u32 copy = *(const volatile u32 *)(uintptr_t)PRO_AUD_FW_EEPROM_PTR_ADDR;
    if (mode < 2u || copy < PRO_AUD_MIN_VALID_SDRAM_PTR || copy > 0x3FF00000u) return AUD_RW((u16)reg, val);
    ProAudChipState s = {
        .copy = (const u8 *)(uintptr_t)copy, .level = external ? AUD_CTX(i32, 0xF58u) : AUD_CTX(i32, 0xF54u),
        .mode = (u8)mode, .external = (u8)external, .line = AUD_CTX(u8, 0xF64u), .limiter = AUD_CTX(u8, 0xF5Cu)
    };
    u16 ours = pro_audio_chip_value(&s, reg, *val);
    g_pro_audio_live_telem.last_mode = mode;
    __atomic_fetch_add(&g_pro_audio_live_telem.chip_writes, 1u, __ATOMIC_RELAXED);
    return AUD_RW((u16)reg, &ours);
}

i32 gfx_pro_audio_write_int(u32 reg, u16 *val) {
    /* Only stock's full set writes this register, and it writes the others too. */
    if (reg == WM8962_REG_DRC_2) __atomic_store_n(&g_aud_int_all, 0u, __ATOMIC_RELEASE);
    return aud_write(reg, val, 0u);
}

i32 gfx_pro_audio_write_ext(u32 reg, u16 *val) { return aud_write(reg, val, 1u); }

/* The last limiter register of an internal gain step. A full set still due when a clip has just opened is
 * written all the same: it holds the choice of this clip, and without it the limiter would run with a mix. */
i32 gfx_pro_audio_write_int_last(u32 reg, u16 *val) {
    i32 result = aud_write(reg, val, 0u);
    if (__atomic_load_n(&g_aud_int_all, __ATOMIC_ACQUIRE))
        ((void (*)(void))(uintptr_t)PRO_AUD_FW_INT_LIMITER_ADDR)();
    return result;
}

/* Take a new choice over, unless a clip is open. Sends stock's own message for a new level, with the level in
 * use, so its audio task writes the chip again. */
static void aud_take_over(void) {
    if (aud_clip_open()) return;
    u32 mode = aud_live_get_mode();
    if (__atomic_load_n(&g_aud_clip_mode, __ATOMIC_ACQUIRE) != mode)
        __atomic_store_n(&g_aud_clip_mode, mode, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&g_aud_pending, __ATOMIC_ACQUIRE) ||
        !__atomic_exchange_n(&g_aud_pending, 0u, __ATOMIC_ACQ_REL)) return;
    u32 external = AUD_CTX(u8, 0xF63u);
    i32 level = external ? AUD_CTX(i32, 0xF58u) : AUD_CTX(i32, 0xF54u);
    if (external > 1u || level < -1 || level > 25) return;
    __atomic_store_n(&g_aud_int_all, !external, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_pro_audio_live_telem.chip_refreshes, 1u, __ATOMIC_RELAXED);
    ((i32 (*)(i32))(uintptr_t)(external ? PRO_AUD_FW_SEND_EXT_LEVEL_ADDR : PRO_AUD_FW_SEND_INT_LEVEL_ADDR))(level);
}

/* AUDIO FILTER has just been chosen. In a clip it waits for the recorder task, see the receive hook. */
void gfx_pro_audio_filter_chosen(void) {
    __atomic_store_n(&g_aud_pending, 1u, __ATOMIC_RELEASE);
    aud_take_over();
}
#else
#define aud_mode aud_live_get_mode
#endif

static void aud_wave_block(u8 *packed24_ptr, u32 byte_len, u32 mode, u32 ltc_on) {
    if (packed24_ptr == NULL || byte_len < 6u || byte_len % 6u != 0u) {
        return;
    }
    u32 frames = byte_len / 6u;
    if (frames == 0u || frames > 4096u) {
        return;
    }
    u32 aligned_bytes = frames * 6u;
    if (aud_live_valid_sdram_span(packed24_ptr, aligned_bytes) == 0u) {
        return;
    }
    u32 expected = 0u;
    if (!__atomic_compare_exchange_n(&g_aud_wave_busy, &expected, 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return;
    }

    u32 dsp_ok = 0u;
    if (mode != 0u) {
        if (g_aud_dsp_st.magic != PRO_AUD_DSP_MAGIC || g_aud_dsp_mode_applied != mode) {
            ProAudioDspConfig cfg;
            aud_mode_to_dsp_cfg(mode, &cfg);
            if (g_aud_dsp_st.magic != PRO_AUD_DSP_MAGIC) {
                pro_audio_dsp_init(&g_aud_dsp_st, &cfg);
            } else {
                pro_audio_dsp_set_config(&g_aud_dsp_st, &cfg);
            }
            g_aud_dsp_mode_applied = mode;
        }
    }

    pro_audio_dma_dcache_inv((uintptr_t)packed24_ptr, aligned_bytes);
    if (mode != 0u) {
        if (pro_audio_dsp_process_packed24(&g_aud_dsp_st, packed24_ptr, frames, NULL) == 0) {
            dsp_ok = 1u;
        }
    }
    u32 ltc_rendered = 0u;
    if (ltc_on != 0u) {
        ltc_rendered = gfx_pro_tc_wave_ltc_apply(packed24_ptr, frames);
    }
    if (dsp_ok != 0u || ltc_rendered != 0u) {
        pro_audio_dma_dcache_clean((uintptr_t)packed24_ptr, aligned_bytes);
    }
    if (dsp_ok != 0u) {
        __atomic_fetch_add(&g_pro_audio_live_telem.wave_blocks, 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_pro_audio_live_telem.wave_frames, frames, __ATOMIC_RELAXED);
        g_pro_audio_live_telem.last_mode       = mode;
        g_pro_audio_live_telem.last_gr_db_x10  = (i32)g_aud_dsp_st.last_meter.gain_reduction_db_x10;
        g_pro_audio_live_telem.last_lufs_m_x10 = (i32)g_aud_dsp_st.last_meter.lufs_momentary_x10;
    }

    __atomic_store_n(&g_aud_wave_busy, 0u, __ATOMIC_RELEASE);
}

/* The 24-bit capture run of the wave task at 0x018C2A00. The meter at 0x0129B6C8
 * and the recorder's "block finished" message 0x128E both bring the samples up to
 * date, whichever comes first, so the recorder never gets an unfiltered block. */
typedef struct { u32 start, frames, tag; } AudBlock;
typedef struct {
    u8 other[0x48];
    volatile u32 meter_i, meter_at, bits, finished, supplied, queued;
    u8 more[8];
    AudBlock block[128];
} AudRun;
_Static_assert(__builtin_offsetof(AudRun, finished) == 0x54 && __builtin_offsetof(AudRun, block) == 0x68, "stock layout");
static struct { u32 lock, i, meter; uintptr_t at; } aud_cur; /* next sample to process; at 0: nothing known */

static uintptr_t aud_block_end(const AudRun *r, u32 i) { return r->block[i].start + r->block[i].frames * 6u; }

/* Process up to `end` in block `last`. The DMA may still be writing the cache line
 * of `end`: cleaning that line would put old bytes over new samples, so it waits. */
static void aud_catch_up(const AudRun *r, u32 last, uintptr_t end, u32 mode, u32 ltc_on) {
    uintptr_t safe = end & ~(uintptr_t)63u;
    i32 ahead = (i32)((last - aud_cur.i) << 25) >> 25;
    for (; ahead >= 0; ahead--) {
        uintptr_t stop = ahead ? aud_block_end(r, aud_cur.i) : end;
        if (stop > safe && stop <= end) stop = safe;
        while (aud_cur.at + 6u <= stop) {
            u32 n = (u32)(stop - aud_cur.at) / 6u;
            if (n > 4096u) n = 4096u;
            aud_wave_block((u8 *)aud_cur.at, n * 6u, mode, ltc_on);
            aud_cur.at += n * 6u;
        }
        if (!ahead || aud_cur.at != aud_block_end(r, aud_cur.i)) return;
        aud_cur.i = (aud_cur.i + 1u) & 127u;
        aud_cur.at = r->block[aud_cur.i].start;
    }
}

static u32 aud_enter(void) {
    for (u32 n = 0; __atomic_exchange_n(&aud_cur.lock, 1u, __ATOMIC_ACQUIRE); n++) {
        if (n == 20u) return 0u;
#if defined(__arm__)
        ((void (*)(u32))0x012B60A4u)(1u);
#endif
    }
    return 1u;
}

/* Meter pass: it scans from block i, address at, to the DMA position. */
void gfx_pro_audio_meter_hook(const AudRun *r, u32 i, uintptr_t at, uintptr_t position) {
    u32 mode = aud_mode(), ltc_on = aud_tc_ltc_is_active();
    if ((mode == 0u && ltc_on == 0u) || !aud_enter()) {
        if (mode == 0u && ltc_on == 0u) aud_cur.at = 0u;
        aud_cur.meter = 0u; /* keep the place next time */
        return; /* 100% stock passthrough */
    }
    if (!aud_cur.at || (aud_cur.meter && aud_cur.meter != at)) { /* a new run, or just switched on */
        aud_cur.i = i;
        aud_cur.at = i ? at : r->block[0].start;
    }
    aud_cur.meter = (u32)position;
    for (u32 n = 0; n < 128u; n++, i = (i + 1u) & 127u)
        if (position > r->block[i].start && position <= aud_block_end(r, i)) {
            aud_catch_up(r, i, position, mode, ltc_on);
            break;
        }
    __atomic_store_n(&aud_cur.lock, 0u, __ATOMIC_RELEASE);
}

/* The recorder task received message 0x128E: every block before `finished` is complete. */
void gfx_pro_audio_block_hook(const AudRun *r) {
    u32 mode = aud_mode(), ltc_on = aud_tc_ltc_is_active();
    if ((mode == 0u && ltc_on == 0u) || r->bits != 24u || !aud_enter()) return;
    u32 finished = r->finished, last = (finished - 1u) & 127u;
    /* First block of a new run (stock clears the table at each start) that the meter has not begun. */
    if (finished - 1u < 2u && !r->block[127].start && (!aud_cur.at || aud_cur.meter != r->meter_at)) {
        aud_cur.i = 0u;
        aud_cur.meter = r->meter_at;
        aud_cur.at = r->block[0].start;
    }
    if (aud_cur.at) aud_catch_up(r, last, aud_block_end(r, last), mode, ltc_on);
    __atomic_store_n(&aud_cur.lock, 0u, __ATOMIC_RELEASE);
}

#if defined(__arm__)
/* Hook @ 0x0129B7D0 (exp 0xE3A0E000 `mov lr, #0`): r12=cur, r4=desc_start, r6=desc_frames, r5=end */
__attribute__((naked)) void gfx_pro_tramp_wave_first(void) {
    __asm__ volatile(
        "push  {r0-r12, lr}\n"
        "mov   r0, r10\n"
        "mov   r1, r9\n"
        "mov   r2, r12\n"
        "mov   r3, r5\n"
        "bl    gfx_pro_audio_meter_hook\n"
        "pop   {r0-r12, lr}\n"
        ".word 0xe3a0e000\n" /* mov lr, #0 */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0129b7d4\n"
    );
}

/* Replaces the recorder task's receive call at 0x0232C824 (queue 32, buffer 0x02D6A730). This task also opens and
 * closes every clip while it handles a message. So a choice made in a clip is taken over before the task waits
 * again, once the clip is closed, or else when the next message arrives, before that one can open a clip. */
i32 gfx_pro_audio_recorder_receive(u32 queue, u16 *message, i32 wait) {
    aud_take_over();
    i32 result = ((i32 (*)(u32, u16 *, i32))0x012B6EE8u)(queue, message, wait);
    aud_take_over();
    if (!result && *message == 0x128Eu) gfx_pro_audio_block_hook((const AudRun *)0x018C2A00u);
    return result;
}
#else
void gfx_pro_tramp_wave_first(void) {}
i32 gfx_pro_audio_recorder_receive(u32 queue, u16 *message, i32 wait) { (void)queue; (void)message; (void)wait; return -1; }
#endif

u32 gfx_pro_audio_get_hooks(ProAudioHookDesc *out_hooks, u32 max_hooks) {
    if (out_hooks == NULL || max_hooks < 2u) {
        return 0u;
    }
    out_hooks[0].hook_addr  = PRO_AUD_HOOK_WAVE_FIRST_ADDR;
    out_hooks[0].tramp_addr = (u32)(uintptr_t)&gfx_pro_tramp_wave_first;
    out_hooks[0].exp_orig   = 0xE3A0E000u;

    out_hooks[1].hook_addr  = PRO_AUD_HOOK_RECEIVE_ADDR;
    out_hooks[1].tramp_addr = (u32)(uintptr_t)&gfx_pro_audio_recorder_receive;
    out_hooks[1].exp_orig   = 0xEBBE29AFu;
    return 2u;
}

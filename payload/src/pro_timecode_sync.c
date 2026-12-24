/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro v0.1 — Timecode Engine Implementation
 *
 * Strictly freestanding ARMv7 Cortex-A7:
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31 / VFP
 *   - ZERO libc / *UND*, ZERO 64-bit EABI division, ZERO flash/BKUP writes
 */

#include "pro_timecode_sync.h"
#include "pro_ab_slots.h"
#include "pro_native_menus.h"

/* ============================================================================
 * 1. Frame Rate & SMPTE 29.97 Drop-Frame Helpers (Zero 64-bit Div)
 * ========================================================================== */

uint32_t pro_tc_fps_nominal(ProTcFpsMode fps_mode) {
    switch (fps_mode) {
        case PRO_TC_FPS_24:      return 24u;
        case PRO_TC_FPS_25:      return 25u;
        case PRO_TC_FPS_2997_DF: return 30u;
        case PRO_TC_FPS_30:      return 30u;
        default:                 return 0u;
    }
}

static uint32_t samples_per_frame_48k(ProTcFpsMode fps_mode) {
    switch (fps_mode) {
        case PRO_TC_FPS_24:      return 2000u; /* 48000 / 24 */
        case PRO_TC_FPS_25:      return 1920u; /* 48000 / 25 */
        case PRO_TC_FPS_2997_DF: return 1600u; /* nominal 48000 / 30 */
        case PRO_TC_FPS_30:      return 1600u; /* 48000 / 30 */
        default:                 return 1600u;
    }
}

static uint32_t is_df(const ProTimecode *tc) {
    return (tc && tc->fps_mode == (uint8_t)PRO_TC_FPS_2997_DF && tc->drop_frame != 0u) ? 1u : 0u;
}

/* ============================================================================
 * 2. One-Tap RTC Time-of-Day Free-Run Auto-Jam
 * ========================================================================== */

uint32_t pro_tc_jam_from_rtc(ProTimecode *tc,
                             uint32_t rtc_hh, uint32_t rtc_mm,
                             uint32_t rtc_ss, uint32_t rtc_ms,
                             ProTcFpsMode fps_mode, uint32_t run_mode) {
    uint32_t fps = pro_tc_fps_nominal(fps_mode);
    if (!tc || fps == 0u) return 0u;

    uint32_t hh = rtc_hh % 24u;
    uint32_t mm = rtc_mm % 60u;
    uint32_t ss = rtc_ss % 60u;
    uint32_t ms = rtc_ms % 1000u;

    /* Integer floor(ms * fps / 1000), zero float/div64 */
    uint32_t ff = (ms * fps) / 1000u;
    if (ff >= fps) ff = fps - 1u;

    uint32_t df = (fps_mode == PRO_TC_FPS_2997_DF) ? 1u : 0u;
    /* In 29.97 DF, frames ;00 and ;01 do not exist at start of non-10th minutes */
    if (df && ss == 0u && (mm % 10u) != 0u && ff < 2u) {
        ff = 2u;
    }

    tc->hh         = (uint8_t)hh;
    tc->mm         = (uint8_t)mm;
    tc->ss         = (uint8_t)ss;
    tc->ff         = (uint8_t)ff;
    tc->fps_mode   = (uint8_t)fps_mode;
    tc->drop_frame = (uint8_t)df;
    tc->run_mode   = (uint8_t)(run_mode ? PRO_TC_RUN_FREE : PRO_TC_RUN_REC);
    return 1u;
}

/* ============================================================================
 * 3. Exact SMPTE Frame Advance & Bijective Frame Count <-> Timecode
 * ========================================================================== */

void pro_tc_advance_frame(ProTimecode *tc) {
    if (!tc) return;
    uint32_t fps = pro_tc_fps_nominal((ProTcFpsMode)tc->fps_mode);
    if (fps == 0u) return;

    uint32_t hh = tc->hh;
    uint32_t mm = tc->mm;
    uint32_t ss = tc->ss;
    uint32_t ff = tc->ff + 1u;

    if (ff >= fps) {
        ff = 0u;
        ss++;
        if (ss >= 60u) {
            ss = 0u;
            mm++;
            if (mm >= 60u) {
                mm = 0u;
                hh++;
                if (hh >= 24u) {
                    hh = 0u;
                }
            }
            /* SMPTE 29.97 DF: skip ;00 and ;01 at start of every minute not divisible by 10 */
            if (is_df(tc) && (mm % 10u) != 0u) {
                ff = 2u;
            }
        }
    }

    tc->hh = (uint8_t)hh;
    tc->mm = (uint8_t)mm;
    tc->ss = (uint8_t)ss;
    tc->ff = (uint8_t)ff;
}

uint32_t pro_tc_to_frame_count(const ProTimecode *tc) {
    if (!tc) return 0u;
    uint32_t fps = pro_tc_fps_nominal((ProTcFpsMode)tc->fps_mode);
    if (fps == 0u) return 0u;

    uint32_t total_mins = (uint32_t)tc->hh * 60u + (uint32_t)tc->mm;
    uint32_t raw = ((total_mins * 60u) + (uint32_t)tc->ss) * fps + (uint32_t)tc->ff;
    if (is_df(tc)) {
        uint32_t dropped_mins = total_mins - (total_mins / 10u);
        uint32_t drop_frames = 2u * dropped_mins;
        raw = (raw >= drop_frames) ? (raw - drop_frames) : 0u;
    }
    return raw;
}

uint32_t pro_tc_from_frame_count(uint32_t frame_num, ProTcFpsMode fps_mode,
                                 ProTimecode *out_tc) {
    uint32_t fps = pro_tc_fps_nominal(fps_mode);
    if (!out_tc || fps == 0u) return 0u;

    uint32_t df = (fps_mode == PRO_TC_FPS_2997_DF) ? 1u : 0u;
    uint32_t f = frame_num;
    if (df) {
        /* 24h wrap: 2,589,408 frames; 10 min = 17,982 frames; 1 min (non-10th) = 1,798 frames */
        uint32_t frames_24h = 2589408u;
        f %= frames_24h;
        uint32_t d = f / 17982u;
        uint32_t m = f % 17982u;
        if (m < 2u) {
            f += 18u * d;
        } else {
            f += 18u * d + 2u * ((m - 2u) / 1798u);
        }
    } else {
        uint32_t frames_24h = 86400u * fps;
        f %= frames_24h;
    }

    uint32_t ff = f % fps; f /= fps;
    uint32_t ss = f % 60u; f /= 60u;
    uint32_t mm = f % 60u;
    uint32_t hh = (f / 60u) % 24u;

    out_tc->hh         = (uint8_t)hh;
    out_tc->mm         = (uint8_t)mm;
    out_tc->ss         = (uint8_t)ss;
    out_tc->ff         = (uint8_t)ff;
    out_tc->fps_mode   = (uint8_t)fps_mode;
    out_tc->drop_frame = (uint8_t)df;
    return 1u;
}

uint32_t pro_tc_pack_tmcd_be32(const ProTimecode *tc) {
    uint32_t n = pro_tc_to_frame_count(tc);
    return ((n & 0x000000FFu) << 24) |
           ((n & 0x0000FF00u) <<  8) |
           ((n & 0x00FF0000u) >>  8) |
           ((n & 0xFF000000u) >> 24);
}

/* ============================================================================
 * 4. EVF/LCD & Top Sub-LCD Formatting Bridge (Zero libc)
 * ========================================================================== */

static void write_2d(char *dst, uint32_t v) {
    uint32_t tens = (v / 10u) % 10u;
    uint32_t ones = v % 10u;
    dst[0] = (char)('0' + tens);
    dst[1] = (char)('0' + ones);
}

uint32_t pro_tc_format_str(const ProTimecode *tc, char out16[16]) {
    if (!tc || !out16) return 0u;
    write_2d(&out16[0], tc->hh);
    out16[2] = ':';
    write_2d(&out16[3], tc->mm);
    out16[5] = ':';
    write_2d(&out16[6], tc->ss);
    out16[8] = is_df(tc) ? ';' : ':';
    write_2d(&out16[9], tc->ff);
    out16[11] = '\0';
    return 11u;
}

void pro_tc_update_telem(ProTcTelem *telem, const ProTimecode *tc) {
    if (!telem || !tc) return;
    telem->tc        = *tc;
    telem->frame_num = pro_tc_to_frame_count(tc);
    telem->tmcd_be32 = pro_tc_pack_tmcd_be32(tc);
    (void)pro_tc_format_str(tc, telem->text);
}

/* ============================================================================
 * 5. SMPTE 12M 80-Bit LTC Biphase-Mark Audio Encoder (-18 dBFS, 24-bit 48 kHz)
 * ========================================================================== */

static inline void ltc_set_bit(ProLtcFrame80 *f, uint32_t idx, uint32_t val) {
    if (val) {
        f->bits[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
    }
}

static uint32_t ltc_parity_bits(const ProLtcFrame80 *f) {
    uint32_t ones = 0u;
    for (uint32_t i = 0u; i < 80u; i++) {
        ones += (uint32_t)((f->bits[i >> 3] >> (i & 7u)) & 1u);
    }
    return ones & 1u;
}

uint32_t pro_tc_ltc_encode_frame(const ProTimecode *tc, ProLtcFrame80 *out_ltc) {
    if (!tc || !out_ltc) return 0u;
    if (pro_tc_fps_nominal((ProTcFpsMode)tc->fps_mode) == 0u) return 0u;

    for (uint32_t i = 0u; i < 10u; i++) {
        out_ltc->bits[i] = 0u;
    }

    uint32_t fu = tc->ff % 10u, ft = tc->ff / 10u;
    uint32_t su = tc->ss % 10u, st = tc->ss / 10u;
    uint32_t mu = tc->mm % 10u, mt = tc->mm / 10u;
    uint32_t hu = tc->hh % 10u, ht = tc->hh / 10u;

    /* Frame units (0..3) & tens (8..9) */
    for (uint32_t b = 0u; b < 4u; b++) ltc_set_bit(out_ltc, 0u + b, (fu >> b) & 1u);
    for (uint32_t b = 0u; b < 2u; b++) ltc_set_bit(out_ltc, 8u + b, (ft >> b) & 1u);
    /* Drop-frame flag (bit 10) */
    if (is_df(tc)) ltc_set_bit(out_ltc, 10u, 1u);

    /* Seconds units (16..19) & tens (24..26) */
    for (uint32_t b = 0u; b < 4u; b++) ltc_set_bit(out_ltc, 16u + b, (su >> b) & 1u);
    for (uint32_t b = 0u; b < 3u; b++) ltc_set_bit(out_ltc, 24u + b, (st >> b) & 1u);

    /* Minutes units (32..35) & tens (40..42) */
    for (uint32_t b = 0u; b < 4u; b++) ltc_set_bit(out_ltc, 32u + b, (mu >> b) & 1u);
    for (uint32_t b = 0u; b < 3u; b++) ltc_set_bit(out_ltc, 40u + b, (mt >> b) & 1u);

    /* Hours units (48..51) & tens (56..57) */
    for (uint32_t b = 0u; b < 4u; b++) ltc_set_bit(out_ltc, 48u + b, (hu >> b) & 1u);
    for (uint32_t b = 0u; b < 2u; b++) ltc_set_bit(out_ltc, 56u + b, (ht >> b) & 1u);

    /* Fixed 16-bit SMPTE 12M sync word (bits 64..79 = 0x3FFD) */
    for (uint32_t b = 0u; b < 16u; b++) {
        ltc_set_bit(out_ltc, 64u + b, (PRO_TC_LTC_SYNC_WORD >> (15u - b)) & 1u);
    }

    /* Polarity Correction bit (bit 27 for 24/30 fps, bit 59 for 25 fps):
     * ensures an even number of zeros (and therefore even transitions) per 80-bit frame. */
    uint32_t p_bit = (tc->fps_mode == (uint8_t)PRO_TC_FPS_25) ? 59u : 27u;
    if (ltc_parity_bits(out_ltc) != 0u) {
        ltc_set_bit(out_ltc, p_bit, 1u);
    }
    return 1u;
}

static inline void store_s24le(uint8_t *dst, int32_t v) {
    uint32_t u = (uint32_t)v;
    dst[0] = (uint8_t)(u & 0xFFu);
    dst[1] = (uint8_t)((u >> 8) & 0xFFu);
    dst[2] = (uint8_t)((u >> 16) & 0xFFu);
}

/*
 * Biphase-mark (Manchester differential) modulator with gentle 1-sample
 * edge shaping (reduces high-frequency crosstalk into Left mic channel while
 * keeping crisp zero-crossings for NLE / NLE / LTC decoders).
 */
uint32_t pro_tc_ltc_render_ch_s24le(const ProLtcFrame80 *ltc,
                                    ProTcFpsMode fps_mode,
                                    ProLtcModState *mod,
                                    uint8_t *lpcm_s24le_stereo,
                                    uint32_t max_stereo_frames) {
    if (!ltc || !mod || !lpcm_s24le_stereo) return 0u;
    uint32_t n_samp = samples_per_frame_48k(fps_mode);
    if (n_samp > max_stereo_frames) return 0u;

    int8_t pol = (mod->polarity >= 0) ? 1 : -1;
    int32_t amp = (int32_t)PRO_TC_LTC_S24_LEVEL_M18DBFS;
    int32_t prev_val = (int32_t)pol * amp;

    /* Exact bit boundary accumulator: bit_idx = floor(s * 80 / n_samp) without float/div64 */
    uint32_t prev_bit = 0xFFFFFFFFu;
    uint32_t mid_done = 0u;

    for (uint32_t s = 0u; s < n_samp; s++) {
        uint32_t num = s * 80u;
        uint32_t bit = num / n_samp;
        uint32_t rem = num % n_samp; /* phase within bit in [0..n_samp-1] */

        if (bit != prev_bit) {
            /* Mandatory biphase-mark transition at start of every bit cell */
            pol = (int8_t)(-pol);
            prev_bit = bit;
            mid_done = 0u;
        }
        if (!mid_done && (rem * 2u) >= n_samp) {
            uint32_t bval = (uint32_t)((ltc->bits[bit >> 3] >> (bit & 7u)) & 1u);
            if (bval != 0u) {
                /* Logic '1' adds a mid-cell transition */
                pol = (int8_t)(-pol);
            }
            mid_done = 1u;
        }

        int32_t target = (int32_t)pol * amp;
        /* Soften single-sample flip slightly to curb adjacent-channel crosstalk */
        int32_t out = (target != prev_val) ? ((target + prev_val) / 2) : target;
        prev_val = target;

        /* Write strictly RIGHT channel (bytes +3..+5); LEFT mic channel untouched! */
        store_s24le(lpcm_s24le_stereo + s * 6u + 3u, out);
    }

    mod->polarity = pol;
    mod->bit_idx  = 0u;
    mod->sub_idx  = 0u;
    return n_samp;
}

/* ============================================================================
 * 6. Fail-Open Live Tick & TSK_WAVE LTC Helper (0-byte .pro_shared_state shift)
 * ========================================================================== */

ProTcTelem     g_pro_tc_telem;
ProTcLiveCtrl  g_pro_tc_live_ctrl;
ProLtcModState g_pro_tc_ltc_mod;

static ProTcFpsMode fps_from_recmvr(uint8_t fps_enum, uint8_t drop_frame) {
    switch (fps_enum) {
        case 1u:
        case 2u:
            return PRO_TC_FPS_24;
        case 3u:
        case 5u:
            return PRO_TC_FPS_25;
        case 4u:
        case 6u:
            return drop_frame ? PRO_TC_FPS_2997_DF : PRO_TC_FPS_30;
        default:
            return PRO_TC_FPS_24;
    }
}

static uint32_t load_le32_unaligned(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t ptr_in_sdram(uintptr_t addr, uint32_t align_mask) {
    if (addr < 0x00040000u || addr >= 0x3FF00000u) return 0u;
    if ((addr & align_mask) != 0u) return 0u;
    return 1u;
}

uint32_t pro_tc_live_tick_from(const ProTcLiveSources *src,
                               ProTcLiveCtrl *ctrl,
                               ProTcTelem *telem) {
    if (!src || !ctrl || !telem) return 0u;
    if (ctrl->enabled == 0u) return 0u;

    uint32_t run_mode = PRO_TC_RUN_REC;
    uint8_t  df_flag  = 0u;
    if (src->tc_mode_bytes3) {
        run_mode = src->tc_mode_bytes3[0] ? PRO_TC_RUN_FREE : PRO_TC_RUN_REC;
        df_flag  = src->tc_mode_bytes3[1] ? 1u : 0u;
    }
    if (src->hdmi_tc_rc) {
        ctrl->hdmi_tc_rc = *src->hdmi_tc_rc;
    }

    ProTcFpsMode fps_mode = (ctrl->fps_override < (uint8_t)PRO_TC_FPS_COUNT)
        ? (ProTcFpsMode)ctrl->fps_override
        : (df_flag ? PRO_TC_FPS_2997_DF : PRO_TC_FPS_24);

    if (src->recmvr_base) {
        uint8_t active = src->recmvr_base[0xFA4u];
        uint8_t rec_fps = src->recmvr_base[0xFA5u];
        uint8_t rec_df  = src->recmvr_base[0xFA6u];
        if (ctrl->fps_override >= (uint8_t)PRO_TC_FPS_COUNT && rec_fps >= 1u && rec_fps <= 6u) {
            fps_mode = fps_from_recmvr(rec_fps, rec_df ? 1u : 0u);
        }
        if (active == 1u && ctrl->auto_jam_req == 0u) {
            uint32_t fnum = load_le32_unaligned(src->recmvr_base + 0xFA0u);
            ProTimecode rec_tc;
            if (pro_tc_from_frame_count(fnum, fps_mode, &rec_tc)) {
                rec_tc.run_mode = (uint8_t)run_mode;
                rec_tc.ltc_en   = ctrl->ltc_out_en ? 1u : 0u;
                pro_tc_update_telem(telem, &rec_tc);
                ctrl->tick_count++;
                return 1u;
            }
        }
    }

    if (ctrl->auto_jam_req != 0u && src->rtc_dt6) {
        uint32_t hh = src->rtc_dt6[3];
        uint32_t mm = src->rtc_dt6[4];
        uint32_t ss = src->rtc_dt6[5];
        if (hh < 24u && mm < 60u && ss < 60u) {
            ProTimecode jammed = telem->tc;
            if (pro_tc_jam_from_rtc(&jammed, hh, mm, ss, src->rtc_ms % 1000u,
                                    fps_mode, run_mode)) {
                jammed.ltc_en = ctrl->ltc_out_en ? 1u : 0u;
                telem->rtc_jam_count++;
                pro_tc_update_telem(telem, &jammed);
            }
        }
        ctrl->auto_jam_req = 0u;
    } else {
        ProTimecode cur = telem->tc;
        if (pro_tc_fps_nominal((ProTcFpsMode)cur.fps_mode) == 0u) {
            cur.hh = 0u; cur.mm = 0u; cur.ss = 0u; cur.ff = 0u;
            cur.fps_mode = (uint8_t)fps_mode;
            cur.drop_frame = (fps_mode == PRO_TC_FPS_2997_DF) ? 1u : 0u;
        }
        cur.run_mode = (uint8_t)run_mode;
        cur.ltc_en   = ctrl->ltc_out_en ? 1u : 0u;
        pro_tc_update_telem(telem, &cur);
    }

    ctrl->tick_count++;
    return 1u;
}

/* The UI publishes only a request. OSD owns live_ctrl/telem, TSK_WAVE owns
 * stream phase and timecode. Never mutate one task's working state in another. */
extern uint32_t gfx_pro_native_menus_get_val(uint32_t id) __attribute__((weak));
static uint32_t tc_request;
static uint32_t tc_display_word;

uint32_t gfx_pro_tc_display_word(void) {
    return __atomic_load_n(&tc_display_word, __ATOMIC_ACQUIRE);
}

void gfx_pro_tc_set_menu_mode(uint32_t mode) {
    if (mode > 2u) mode = 0u;
    uint32_t old = __atomic_load_n(&tc_request, __ATOMIC_RELAXED);
    if ((old & 3u) != mode)
        __atomic_store_n(&tc_request, ((old + 4u) & ~3u) | mode, __ATOMIC_RELEASE);
}

static uint32_t tc_menu_mode(void) {
    /* Re-read shared menu state after slot swaps, even before the first UI event. */
    if (gfx_pro_native_menus_get_val) return gfx_pro_native_menus_get_val(PRO_MENU_TIMECODE);
    return __atomic_load_n(&tc_request, __ATOMIC_ACQUIRE) & 3u;
}

uint32_t gfx_pro_tc_ltc_requested(void) {
    return tc_menu_mode() == 2u;
}

static const uint8_t *tc_recorder(void) {
    const uint8_t *p = *(const uint8_t *volatile *)(uintptr_t)PRO_TC_ADDR_RECMVR_PTR;
    return ptr_in_sdram((uintptr_t)p, 3u) && (uintptr_t)p <= 0x3FF00000u - 0xFA7u ? p : 0;
}

/* 2.13 recorder: +F94 queued, +F98 current frame, +F9C last frame of the day,
 * +FA0 a stock pointer, +FA4 nonzero while stock keeps no count, +FA5 nonzero
 * for non-drop, +FA6 rate code. Codes 1..6 are 23.98, 24, 25, 29.97, 50 and
 * 59.94 in the movie table 0x028DC99C (byte 3, timescale at +40). 0x0232D620
 * counts 24, 24, 25, 30, 25 and 30 a second, 0x0232D72C drops frames only for
 * codes 4 and 6, and 0x02332850 counts every second frame of codes 5 and 6.
 * Before the first frame the counters and limit are zero. Load frame before
 * queued so a concurrent advance can only widen the difference. */
static uint32_t rec_frame(const uint8_t *rec, uint32_t *frame, ProTcFpsMode *mode) {
    if (!rec) return 0u;
    const volatile uint32_t *w = (const volatile uint32_t *)(const void *)(rec + 0xF94u);
    uint32_t f = w[1], flags = w[4], code = flags >> 16 & 255u, last;
    if ((flags & 255u) || code - 1u > 5u) return 0u;
    *mode = code < 3u ? PRO_TC_FPS_24 : (code & 1u) ? PRO_TC_FPS_25 :
            flags >> 8 & 255u ? PRO_TC_FPS_30 : PRO_TC_FPS_2997_DF;
    last = *mode == PRO_TC_FPS_2997_DF ? 2589407u : 86400u * pro_tc_fps_nominal(*mode) - 1u;
    if (w[2] != last || f > last || w[0] - f > 4u) return 0u;
    *frame = f;
    return code;
}

static uint32_t publish_timecode(uint32_t mode, const uint8_t *rec) {
    uint32_t frame;
    ProTcFpsMode rate;
    g_pro_tc_live_ctrl.fps_override = 0xFFu;
    g_pro_tc_live_ctrl.ltc_out_en = mode == 2u;
    g_pro_tc_live_ctrl.enabled = (mode == 1u || mode == 2u) && rec_frame(rec, &frame, &rate);
    if (!g_pro_tc_live_ctrl.enabled) {
        __atomic_store_n(&tc_display_word, 0u, __ATOMIC_RELEASE);
        return 0u;
    }

    ProTimecode now = {0};
    uint32_t ok = pro_tc_from_frame_count(frame, rate, &now);
    now.ltc_en = mode == 2u;
    pro_tc_update_telem(&g_pro_tc_telem, &now);
    g_pro_tc_live_ctrl.tick_count++;
    const ProTimecode *tc = &g_pro_tc_telem.tc;
    uint32_t word = 0x80000000u | ((uint32_t)tc->hh << 24) | ((uint32_t)tc->mm << 16)
                  | ((uint32_t)tc->ss << 8) | tc->ff;
    __atomic_store_n(&tc_display_word, ok ? word : 0u, __ATOMIC_RELEASE);
    return ok;
}

uint32_t gfx_pro_tc_live_tick(void) {
    return publish_timecode(tc_menu_mode(), tc_recorder());
}

/* 48 kHz samples in one timecode frame. 48000 / (30000/1001) = 1601.6, so five
 * frames always span 8008 samples. */
static uint32_t stream_length(uint32_t frame_num, uint32_t code) {
    if (code < 3u) return code == 1u ? 2002u : 2000u;
    if (code & 1u) return 1920u;
    uint32_t phase = frame_num % 5u;
    return (phase == 0u || phase == 2u) ? 1601u : 1602u;
}

static uint32_t wave_from_recorder(uint8_t *lpcm_s24le_stereo, uint32_t n_stereo_frames,
                                   const uint8_t *rec, uint32_t generation) {
    static ProTimecode audio_tc;
    static uint32_t last_gen, last_request, last_rec, last_code, frame_num, frames_out;
    static const uint8_t *source;
    uint32_t anchor;
    ProTcFpsMode rate;
    uint32_t code = rec_frame(rec, &anchor, &rate);
    if (!code) {
        source = 0;
        return 0u;
    }
    uint32_t request = __atomic_load_n(&tc_request, __ATOMIC_ACQUIRE);
    /* Reseed on recorder restart, discontinuity, mode change or A/B rollback.
     * Between these events audio sample count is the clock, independent of LCDC. */
    if (source != rec || last_gen != generation || last_request != request || last_code != code ||
        audio_tc.fps_mode != (uint8_t)rate || anchor < last_rec || anchor - last_rec > 4u) {
        source = rec;
        last_gen = generation;
        last_request = request;
        last_code = code;
        frame_num = anchor;
        pro_tc_from_frame_count(anchor, rate, &audio_tc);
        g_pro_tc_ltc_mod.sub_idx = 0u;
        g_pro_tc_ltc_mod.polarity = 1;
    }
    last_rec = anchor;
    uint32_t n_samp = stream_length(frame_num, code);
    ProLtcFrame80 frame;
    if (!pro_tc_ltc_encode_frame(&audio_tc, &frame)) return 0u;

    int8_t  pol = (g_pro_tc_ltc_mod.polarity >= 0) ? 1 : -1;
    uint32_t sub = (uint32_t)g_pro_tc_ltc_mod.sub_idx;
    if (sub >= n_samp) sub = 0u;

    const int32_t amp = (int32_t)PRO_TC_LTC_S24_LEVEL_M18DBFS;
    int32_t prev_val = (int32_t)pol * amp;
    /* sub is the NEXT sample. Recover phase from the last emitted one so
     * splitting a DMA block exactly at a bit or half-bit never loses an edge. */
    uint32_t previous = (sub - 1u) * 80u;
    uint32_t prev_bit = sub ? previous / n_samp : 0xFFFFFFFFu;
    uint32_t mid_done = sub && (previous % n_samp) * 2u >= n_samp;

    /* Stream arbitrary DMA chunk sizes (e.g. 720-frame TSK_WAVE blocks) seamlessly */
    for (uint32_t i = 0u; i < n_stereo_frames; i++) {
        uint32_t num = sub * 80u;
        uint32_t bit = num / n_samp;
        uint32_t rem = num % n_samp;

        if (bit != prev_bit) {
            pol = (int8_t)(-pol);
            prev_bit = bit;
            mid_done = 0u;
        }
        if (!mid_done && (rem * 2u) >= n_samp) {
            uint32_t bval = (uint32_t)((frame.bits[bit >> 3] >> (bit & 7u)) & 1u);
            if (bval != 0u) {
                pol = (int8_t)(-pol);
            }
            mid_done = 1u;
        }

        int32_t target = (int32_t)pol * amp;
        int32_t out = (target != prev_val) ? ((target + prev_val) / 2) : target;
        prev_val = target;
        store_s24le(lpcm_s24le_stereo + i * 6u + 3u, out);

        sub++;
        if (sub >= n_samp) {
            sub = 0u;
            prev_bit = 0xFFFFFFFFu;
            mid_done = 0u;
            __atomic_store_n(&g_pro_tc_telem.ltc_frames_out, ++frames_out, __ATOMIC_RELAXED);
            pro_tc_advance_frame(&audio_tc);
            n_samp = stream_length(++frame_num, code);
            (void)pro_tc_ltc_encode_frame(&audio_tc, &frame);
        }
    }

    g_pro_tc_ltc_mod.polarity = pol;
    g_pro_tc_ltc_mod.bit_idx  = (uint8_t)((sub * 80u) / n_samp);
    g_pro_tc_ltc_mod.sub_idx  = (uint16_t)sub;
    return n_stereo_frames;
}

uint32_t gfx_pro_tc_wave_ltc_apply(uint8_t *pcm, uint32_t count) {
    if (!pcm || !count || count > 4096u || !gfx_pro_tc_ltc_requested()) return 0u;
    const volatile ProAbHeader *ab = (const volatile ProAbHeader *)(uintptr_t)PRO_AB_HEADER_VA;
    return wave_from_recorder(pcm, count, tc_recorder(), ab->generation);
}

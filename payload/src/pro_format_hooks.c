/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_format_hooks.h"
#include <stddef.h>

#if defined(__arm__)
#include "pro_ab_slots.h"
#include "pro_gate_table.h"
#include "pro_movie_limit.h"
extern uint32_t pro_gate_table_loaded(void) __attribute__((weak));
#include "pro_cinema_log_luts.h"
#include "pro_real_log.h"
#include "pro_hw_lut_rawconv.h"
#include "pro_native_menus.h"
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#endif
#else
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE
#endif
#endif

#if defined(__arm__) && defined(__clang__)
#define PRO_FMT_NO_NEON __attribute__((target("no-neon,no-d32")))
#else
#define PRO_FMT_NO_NEON
#endif

/* Weak externs to pro_native_menus.c so standalone unit tests and A/B slot
 * builds link cleanly with 0 unexpected *UND*, while full firmware reads live
 * RAM-only menu state lock-free. */
extern __attribute__((weak)) uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id);
extern __attribute__((weak)) uint32_t gfx_pro_native_menus_get_jpeg_hdr(void);

/* ============================================================================
 * Internal State (RAM/BSS only — ZERO flash, ZERO BKUP NVRAM writes)
 * ========================================================================== */

PRO_SHARED_STATE static ProFmtManualCfg      g_fmt_manual_cfg;
PRO_SHARED_STATE ProFmtTelemetry             g_fmt_telem;
PRO_SHARED_STATE static ProFmtJpegRcParam20  g_fmt_jpeg_cow[PRO_FMT_JPEG_COW_SLOTS];
PRO_SHARED_STATE static uint32_t             g_fmt_jpeg_cow_idx;

/* v11 Extended Movie State in fixed .pro_shared_state tail (0x0089E000..0x0089E0FF)
 * so ZERO v10.3-v10.6 .pro_shared_state symbols shift across live A/B swaps! */
typedef struct {
    ProFmtMovieExtManualCfg cfg;
    ProFmtMovieExtTelem     telem;
    uint32_t                cow_row_idx;
    ProFmtMovRow64          cow_rows[PRO_FMT_MOV_ROW_COW_SLOTS];
    ProFmtMovieDiagnostics  diag;
} ProFmtMovieExtState;

_Static_assert(offsetof(ProFmtMovieExtState, diag) ==
               PRO_FMT_MOV_DIAG_ADDR - PRO_FMT_MOV_EXT_STATE_ADDR, "Movie diagnostics moved");
_Static_assert(offsetof(ProFmtMovieExtState, diag.buffers) ==
               PRO_FMT_MOV_BUFFER_DIAG_ADDR - PRO_FMT_MOV_EXT_STATE_ADDR, "Buffer diagnostics moved");
_Static_assert(sizeof(ProFmtMovieExtState) ==
               PRO_FMT_TAIL_VID_BR_MODE_ADDR - PRO_FMT_MOV_EXT_STATE_ADDR, "Movie state overlaps bitrate");

#if defined(__arm__)
#define FMT_MOV_EXT ((ProFmtMovieExtState *)(uintptr_t)PRO_FMT_MOV_EXT_STATE_ADDR)
#else
static ProFmtMovieExtState g_fmt_mov_ext_host;
#define FMT_MOV_EXT (&g_fmt_mov_ext_host)
#endif

/* Direct 500 / 600 / 720 / 50 / 75 Mbps target bps (index 1..5) */
static const uint32_t k_fmt_vid_bps[PRO_FMT_VBR_COUNT] = {
    0u,
    PRO_FMT_VID_BPS_500M,
    PRO_FMT_VID_BPS_600M,
    PRO_FMT_VID_BPS_720M,
    PRO_FMT_VID_BPS_50M,
    PRO_FMT_VID_BPS_75M
};

/* FHD All-I MVE peak bits/frame caps matching k_fmt_vid_bps */
static const uint32_t k_fmt_rc_cap_fhd[PRO_FMT_VBR_COUNT] = {
    PRO_FMT_VID_RC_CAP_FHD_STOCK,
    PRO_FMT_VID_RC_CAP_FHD_500M,
    PRO_FMT_VID_RC_CAP_FHD_600M,
    PRO_FMT_VID_RC_CAP_FHD_720M,
    PRO_FMT_VID_RC_CAP_FHD_50M,
    PRO_FMT_VID_RC_CAP_FHD_75M
};

/* 4K MVE peak bits/frame caps matching k_fmt_vid_bps */
static const uint32_t k_fmt_rc_cap_4k[PRO_FMT_VBR_COUNT] = {
    PRO_FMT_VID_RC_CAP_STOCK,
    PRO_FMT_VID_RC_CAP_500M,
    PRO_FMT_VID_RC_CAP_600M,
    PRO_FMT_VID_RC_CAP_720M,
    PRO_FMT_VID_RC_CAP_50M,
    PRO_FMT_VID_RC_CAP_75M
};

/* H.265 VUI { colour_primaries, transfer_characteristics, matrix_coeffs } */
static const uint16_t k_fmt_vui_triplets[PRO_FMT_VUI_COUNT][3] = {
    { 1u,  6u, 6u }, /* 0: STOCK */
    { 9u,  2u, 9u }, /* 1: OpenLog-14 / BT.2020 NCL */
    { 2u,  2u, 9u }, /* 2: OpenLog-15 / Wide Gamut C */
    { 2u,  2u, 9u }, /* 3: OpenLog-15 + Rec.709 view assist */
    { 9u, 18u, 9u }  /* 4: HLG BT.2020 (ARIB STD-B67) */
};

/* ============================================================================
 * Freestanding Helpers (zero libc, zero 64-bit div)
 * ========================================================================== */

PRO_FMT_NO_NEON static void fmt_zero(void *ptr, uint32_t n) {
    uint8_t *p = (uint8_t *)ptr;
    for (uint32_t i = 0u; i < n; i++) {
        p[i] = 0u;
    }
}

PRO_FMT_NO_NEON static void fmt_copy(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        dst[i] = src[i];
    }
}

PRO_FMT_NO_NEON static uint16_t fmt_read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

PRO_FMT_NO_NEON static void fmt_write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

PRO_FMT_NO_NEON static uint32_t fmt_read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

PRO_FMT_NO_NEON static void fmt_write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

PRO_FMT_NO_NEON static uint32_t fmt_get_lsraw_mode(void) {
    if (__atomic_load_n(&g_fmt_manual_cfg.override_active, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t m = __atomic_load_n(&g_fmt_manual_cfg.lsraw_mode, __ATOMIC_ACQUIRE);
        return (m <= PRO_FMT_LSRAW_MODE_COMPACT_14B) ? m : PRO_FMT_LSRAW_MODE_STOCK;
    }
    if (gfx_pro_native_menus_get_val) {
        uint32_t m = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_RAW_REC);
        return (m <= PRO_FMT_LSRAW_MODE_COMPACT_14B) ? m : PRO_FMT_LSRAW_MODE_STOCK;
    }
    return PRO_FMT_LSRAW_MODE_STOCK;
}

PRO_FMT_NO_NEON static uint32_t fmt_wanted_bitrate_tier(void) {
    if (__atomic_load_n(&g_fmt_manual_cfg.override_active, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t t = __atomic_load_n(&g_fmt_manual_cfg.vid_bitrate_tier, __ATOMIC_ACQUIRE);
        return (t < PRO_FMT_VBR_COUNT) ? t : PRO_FMT_VBR_STOCK;
    }
#if defined(__arm__)
    {
        uint8_t br = __atomic_load_n((const volatile uint8_t *)(uintptr_t)PRO_FMT_TAIL_VID_BR_MODE_ADDR, __ATOMIC_ACQUIRE);
        if (br == 0x20u) return PRO_FMT_VBR_500M;
        if (br == 0x21u) return PRO_FMT_VBR_600M;
        if (br == 0x22u) return PRO_FMT_VBR_720M;
        if (br == 0x23u) return PRO_FMT_VBR_50M;
        if (br == 0x24u) return PRO_FMT_VBR_75M;
    }
#endif
    if (gfx_pro_native_menus_get_val) {
        uint32_t t = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_VID_BITRATE);
        return (t < PRO_FMT_VBR_COUNT) ? t : PRO_FMT_VBR_STOCK;
    }
    return PRO_FMT_VBR_STOCK;
}

/* 600 and 720 Mb/s need a running size of 4K, wherever the request came from:
 * menu, saved byte or manual test setting. See pro_movie_limit.c. */
PRO_FMT_NO_NEON static uint32_t fmt_get_vid_bitrate_tier(void) {
    uint32_t tier = fmt_wanted_bitrate_tier();
#if defined(__arm__)
    if (!pro_movie_rate_fits(k_fmt_vid_bps[tier])) return PRO_FMT_VBR_500M;
#endif
    return tier;
}

/* Menu indices differ from manual preset IDs. Use the same profile for
 * the LUT and for the tags in the encoder and in the clip header. */
PRO_FMT_NO_NEON static uint32_t fmt_get_vid_vui_preset(uint16_t out[3]) {
    uint32_t manual = __atomic_load_n(&g_fmt_manual_cfg.override_active, __ATOMIC_ACQUIRE);
    uint32_t v = manual ? __atomic_load_n(&g_fmt_manual_cfg.vid_vui_preset, __ATOMIC_ACQUIRE)
                        : (gfx_pro_native_menus_get_val ?
                           gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_FLOG2_GAMUT) : 0u);
#if defined(__arm__)
    if (!manual && v && (pro_real_log_value(v) || fuji_stock_log())) return PRO_FMT_VUI_STOCK;   /* F-Log keeps its own label, HLG rests */
    if (!manual && v) {
        uint8_t p, x, m;
        uint32_t valid = v == 7u ? gfx_pro_hwlut_user_flog_vui(&p, &x, &m) :
                                   pro_log_get_vui(pro_log_menu_profile(v), &p, &x, &m);
        if (!valid || p > 32u || x > 32u || m > 32u) return PRO_FMT_VUI_STOCK;
        out[0] = p;
        out[1] = x;
        out[2] = m;
        return v;
    }
#endif
    if (v >= PRO_FMT_VUI_COUNT) return PRO_FMT_VUI_STOCK;
    for (uint32_t i = 0; i < 3u; i++) out[i] = k_fmt_vui_triplets[v][i];
    return v;
}

PRO_FMT_NO_NEON static uint32_t fmt_get_open_gate_mode(void) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    if (__atomic_load_n(&ext->cfg.override_active, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t og = __atomic_load_n(&ext->cfg.open_gate_mode, __ATOMIC_ACQUIRE);
        return (og <= PRO_FMT_OG_4K_CROP_1TO1) ? og : PRO_FMT_OG_OFF;
    }
#if defined(__arm__)
    {
        uint8_t pix = __atomic_load_n((const volatile uint8_t *)(uintptr_t)PRO_FMT_TAIL_MOV_PIX_MODE_ADDR, __ATOMIC_ACQUIRE);
        if (pix == 0x20u) return PRO_FMT_OG_4K_3840x2880;
        if (pix == 0x21u) return PRO_FMT_OG_29K_2880x2160;
        if (pix == 0x22u) return PRO_FMT_OG_4K_CROP_1TO1;
    }
#endif
    if (gfx_pro_native_menus_get_val) {
        uint32_t og = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_OPEN_GATE_43);
        if (og == 1u) return PRO_FMT_OG_4K_3840x2880;
        if (og == 2u) return PRO_FMT_OG_29K_2880x2160;
        if (og == 3u) return PRO_FMT_OG_4K_CROP_1TO1;
        uint32_t rm = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_RECORD_MODE);
        if (rm == 3u) return PRO_FMT_OG_4K_3840x2880;
        if (rm == 4u) return PRO_FMT_OG_29K_2880x2160;
    }
    return PRO_FMT_OG_OFF;
}

PRO_FMT_NO_NEON static uint32_t fmt_get_high_fps_mode(void) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    if (__atomic_load_n(&ext->cfg.override_active, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t hf = __atomic_load_n(&ext->cfg.high_fps_mode, __ATOMIC_ACQUIRE);
        return (hf <= PRO_FMT_HFPS_720P120) ? hf : PRO_FMT_HFPS_OFF;
    }
#if defined(__arm__)
    {
        uint8_t fps = __atomic_load_n((const volatile uint8_t *)(uintptr_t)PRO_FMT_TAIL_MOV_FPS_MODE_ADDR, __ATOMIC_ACQUIRE);
        if (fps == 0x20u) return PRO_FMT_HFPS_1080P75;
        if (fps == 0x21u) return PRO_FMT_HFPS_720P120;
        return PRO_FMT_HFPS_OFF;
    }
#endif
    if (gfx_pro_native_menus_get_val) {
        uint32_t rm = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_RECORD_MODE);
        if (rm == 6u)  return PRO_FMT_HFPS_1080P75;
        if (rm == 10u) return PRO_FMT_HFPS_720P120;
    }
    return PRO_FMT_HFPS_OFF;
}

PRO_FMT_NO_NEON uint32_t pro_format_get_file_format_mode(void) {
#if defined(__arm__)
    {
        uint8_t fmt = __atomic_load_n((const volatile uint8_t *)(uintptr_t)PRO_FMT_TAIL_MOV_FMT_MODE_ADDR, __ATOMIC_ACQUIRE);
        if (fmt == 0x20u) return PRO_FMT_FILE_MJPEG_422;
        if (fmt == 0x21u) return PRO_FMT_FILE_CINEMADNG_12B;
    }
#endif
    if (gfx_pro_native_menus_get_val) {
        uint32_t rm = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_RECORD_MODE);
        if (rm == 7u) return PRO_FMT_FILE_MJPEG_422;
        if (rm == 8u || rm == 9u) return PRO_FMT_FILE_CINEMADNG_12B;
    }
    return PRO_FMT_FILE_STOCK;
}

PRO_FMT_NO_NEON static uint32_t fmt_get_jpeg_hdr_mode(void) {
    if (__atomic_load_n(&g_fmt_manual_cfg.override_active, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t j = __atomic_load_n(&g_fmt_manual_cfg.jpeg_hdr_mode, __ATOMIC_ACQUIRE);
        return (j <= PRO_FMT_JPEG_PQ_HIF) ? j : PRO_FMT_JPEG_STOCK;
    }
    if (gfx_pro_native_menus_get_jpeg_hdr) {
        uint32_t j = gfx_pro_native_menus_get_jpeg_hdr();
        return (j <= PRO_FMT_JPEG_PQ_HIF) ? j : PRO_FMT_JPEG_STOCK;
    }
    if (gfx_pro_native_menus_get_val) {
        uint32_t j = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_JPEG_HDR);
        return (j <= PRO_FMT_JPEG_PQ_HIF) ? j : PRO_FMT_JPEG_STOCK;
    }
    return PRO_FMT_JPEG_STOCK;
}

/* ============================================================================
 * Lifecycle & Config API
 * ========================================================================== */

PRO_FMT_NO_NEON void pro_format_hooks_init(void) {
    fmt_zero(&g_fmt_manual_cfg, (uint32_t)sizeof(g_fmt_manual_cfg));
    fmt_zero(&g_fmt_telem, (uint32_t)sizeof(g_fmt_telem));
    fmt_zero(g_fmt_jpeg_cow, (uint32_t)sizeof(g_fmt_jpeg_cow));
    __atomic_store_n(&g_fmt_jpeg_cow_idx, 0u, __ATOMIC_RELEASE);
    fmt_zero(FMT_MOV_EXT, (uint32_t)sizeof(ProFmtMovieExtState));
}

PRO_FMT_NO_NEON void pro_format_hooks_set_manual_cfg(const ProFmtManualCfg *cfg) {
    if (!cfg) {
        pro_format_hooks_clear_manual_cfg();
        return;
    }
    g_fmt_manual_cfg.lsraw_mode       = cfg->lsraw_mode;
    g_fmt_manual_cfg.vid_bitrate_tier = cfg->vid_bitrate_tier;
    g_fmt_manual_cfg.vid_vui_preset   = cfg->vid_vui_preset;
    g_fmt_manual_cfg.jpeg_hdr_mode    = cfg->jpeg_hdr_mode;
    g_fmt_manual_cfg.unlock_200m_400m = cfg->unlock_200m_400m ? 1u : 0u;
    g_fmt_manual_cfg.pad[0]           = 0u;
    g_fmt_manual_cfg.pad[1]           = 0u;
    __atomic_store_n(&g_fmt_manual_cfg.override_active, 1u, __ATOMIC_RELEASE);
}

PRO_FMT_NO_NEON void pro_format_hooks_clear_manual_cfg(void) {
    __atomic_store_n(&g_fmt_manual_cfg.override_active, 0u, __ATOMIC_RELEASE);
}

PRO_FMT_NO_NEON void pro_format_hooks_set_movie_ext_cfg(const ProFmtMovieExtManualCfg *cfg) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    if (!cfg) {
        pro_format_hooks_clear_movie_ext_cfg();
        return;
    }
    ext->cfg.open_gate_mode  = cfg->open_gate_mode;
    ext->cfg.high_fps_mode   = cfg->high_fps_mode;
    ext->cfg.crop4k_s4_armed = cfg->crop4k_s4_armed ? 1u : 0u;
    __atomic_store_n(&ext->cfg.override_active, 1u, __ATOMIC_RELEASE);
}

PRO_FMT_NO_NEON void pro_format_hooks_clear_movie_ext_cfg(void) {
    __atomic_store_n(&FMT_MOV_EXT->cfg.override_active, 0u, __ATOMIC_RELEASE);
}

PRO_FMT_NO_NEON void pro_format_crop4k_set_s4_armed(uint8_t armed) {
    __atomic_store_n(&FMT_MOV_EXT->cfg.crop4k_s4_armed, armed ? 1u : 0u, __ATOMIC_RELEASE);
}

PRO_FMT_NO_NEON uint32_t pro_format_crop4k_get_sensor_cfg(uint8_t *out_req_id,
                                                          uint16_t *out_vsize,
                                                          uint16_t *out_off_x) {
    if (out_req_id) *out_req_id = PRO_FMT_IMX461_REQ_S3_MIN;
    if (out_vsize)  *out_vsize  = PRO_FMT_IMX461_CROP4K_VSIZE;
    if (out_off_x)  *out_off_x  = PRO_FMT_IMX461_CROP4K_OFF_X;
    return __atomic_load_n(&FMT_MOV_EXT->cfg.crop4k_s4_armed, __ATOMIC_ACQUIRE);
}

PRO_FMT_NO_NEON const ProFmtTelemetry *pro_format_hooks_telemetry(void) {
    return &g_fmt_telem;
}

PRO_FMT_NO_NEON const ProFmtMovieExtTelem *pro_format_hooks_movie_ext_telemetry(void) {
    return &FMT_MOV_EXT->telem;
}

PRO_FMT_NO_NEON const ProFmtMovieDiagnostics *pro_format_movie_diagnostics(void) {
    return &FMT_MOV_EXT->diag;
}

/* ============================================================================
 * 1. HW LSRAW Compact (~45 MB) & Fast (~56 MB) Post-Config Hook (0x02297B64)
 * ========================================================================== */

PRO_FMT_NO_NEON void gfx_pro_lsraw_post_cfg_hook(void *ctx,
                                                 uint32_t stock_lossy,
                                                 ProFmtLsrawDesc *desc) {
    (void)ctx;
    (void)stock_lossy;
    __atomic_fetch_add(&g_fmt_telem.lsraw_calls, 1u, __ATOMIC_RELAXED);

    if (!desc) {
        __atomic_fetch_add(&g_fmt_telem.lsraw_guard_skips, 1u, __ATOMIC_RELAXED);
        return;
    }

    uint32_t mode = fmt_get_lsraw_mode();
    if (mode == PRO_FMT_LSRAW_MODE_STOCK) {
        /* 100% stock passthrough */
        return;
    }

    uint8_t bm = desc->bit_mode;
    if (bm > PRO_FMT_LSRAW_BITMODE_16B) {
        __atomic_fetch_add(&g_fmt_telem.lsraw_guard_skips, 1u, __ATOMIC_RELAXED);
        return;
    }

    if (mode == PRO_FMT_LSRAW_MODE_COMPACT_14B) {
        /* Hold stock bit_mode packing verbatim; apply safe compact budget across 12/14/16-bit. */
        uint16_t b = (bm == PRO_FMT_LSRAW_BITMODE_16B)
                         ? PRO_FMT_LSRAW_BUDGET_16B_COMPACT
                         : PRO_FMT_LSRAW_BUDGET_14B_COMPACT;
        desc->lossless    = 0u;
        desc->budget_even = b;
        desc->budget_odd  = b;
        __atomic_fetch_add(&g_fmt_telem.lsraw_compact_applied, 1u, __ATOMIC_RELAXED);
        return;
    }

    if (mode == PRO_FMT_LSRAW_MODE_FAST_12B) {
        /* NEVER rewrite bit_mode on a 14/16-bit SLVS-EC buffer (corrupts RAF packing!).
         * Hold valid stock bit_mode & apply ~56 MB fast budget across 12/14/16-bit. */
        desc->lossless    = 0u;
        desc->budget_even = PRO_FMT_LSRAW_BUDGET_12B_FAST;
        desc->budget_odd  = PRO_FMT_LSRAW_BUDGET_12B_FAST;
        if (bm == PRO_FMT_LSRAW_BITMODE_12B) {
            __atomic_fetch_add(&g_fmt_telem.lsraw_fast_12b_applied, 1u, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&g_fmt_telem.lsraw_fast_14b_fallback, 1u, __ATOMIC_RELAXED);
        }
        return;
    }
}

/* ============================================================================
 * 2. Video 500/600/720 Mbps 4K RC Cap Hook & Colour Tags of a Log Clip
 * ========================================================================== */

/* The stock rate-control setup copies the effective target to +0x10 before
 * either cap site. A high-speed floor can veto a requested bitrate at
 * 0x0233D678. In that case keep the stock cap as well. */
PRO_FMT_NO_NEON static uint32_t fmt_vid_rc_cap(uint32_t fhd, uint32_t tier) {
    uint32_t *calls = fhd ? &FMT_MOV_EXT->telem.vid_rc_cap_fhd_calls : &g_fmt_telem.vid_rc_cap_calls;
    uint32_t *overrides = fhd ? &FMT_MOV_EXT->telem.vid_rc_cap_fhd_overrides : &g_fmt_telem.vid_rc_cap_overrides;
    __atomic_fetch_add(calls, 1u, __ATOMIC_RELAXED);
    if (tier >= PRO_FMT_VBR_COUNT) tier = PRO_FMT_VBR_STOCK;
    if (tier != PRO_FMT_VBR_STOCK)
        __atomic_fetch_add(overrides, 1u, __ATOMIC_RELAXED);
    return (fhd ? k_fmt_rc_cap_fhd : k_fmt_rc_cap_4k)[tier];
}

PRO_FMT_NO_NEON static uint32_t fmt_vid_tier_for_target(uint32_t bps) {
    uint32_t tier = fmt_get_vid_bitrate_tier();
    if (tier >= PRO_FMT_VBR_COUNT || bps != k_fmt_vid_bps[tier])
        return PRO_FMT_VBR_STOCK;
    return tier;
}

PRO_FMT_NO_NEON __attribute__((used,noinline))
static uint32_t fmt_vid_rc_cap_for_target(uint32_t bps, uint32_t fhd) {
    return fmt_vid_rc_cap(fhd, fmt_vid_tier_for_target(bps));
}

PRO_FMT_NO_NEON uint32_t gfx_pro_vid_rc_cap_4k_hook(void) {
    return fmt_vid_rc_cap(0u, fmt_get_vid_bitrate_tier());
}

/* A clip with a log curve carries that curve's colour tags. Stock takes the tags from its parameter copy
 * (*(u8**)0x018C3CF0) in two places: for the encoder and for the 'colr' box of the clip header. Each place
 * asks here first. The copy itself is never written, because stock's service functions save all of it to
 * flash. 0 means no log curve: stock goes on with its own value. No lock and no wait. */
PRO_FMT_NO_NEON uint32_t gfx_pro_clip_tags_encoder(uint32_t dst[3]) {
    uint16_t t[3];
    uint32_t vui = fmt_get_vid_vui_preset(t);
    if (vui == PRO_FMT_VUI_STOCK) return 0u;
    for (uint32_t i = 0u; i < 3u; i++) dst[i] = t[i];
    __atomic_store_n(&g_fmt_telem.clip_tags_last, vui, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_fmt_telem.clip_tags_encoder, 1u, __ATOMIC_RELAXED);
    return 1u;
}

/* `code` is stock's recording class: 5 = 1280 wide, 6 = 640 wide, 7 = Full HD, 8 = 4K. Class 6 and unknown
 * classes have their own values in the header, which our tags have never replaced. That stays. */
PRO_FMT_NO_NEON uint32_t gfx_pro_clip_tags_header(uint8_t *box, uint32_t code) {
    uint16_t t[3];
    if (code < 5u || code == 6u || code > 9u) return 0u;
    if (fmt_get_vid_vui_preset(t) == PRO_FMT_VUI_STOCK) return 0u;
    for (uint32_t i = 0u; i < 3u; i++) ((volatile uint16_t *)(void *)(box + 12u))[i] = t[i];
    __atomic_fetch_add(&g_fmt_telem.clip_tags_header, 1u, __ATOMIC_RELAXED);
    return 1u;
}

/* ============================================================================
 * 3. Pro JPEG still profile lookup (0x0229CF8C)
 * ========================================================================== */

_Static_assert(sizeof(ProFmtJpegRcParam20) == 20u, "JPEG primary record stride");

PRO_FMT_NO_NEON uint32_t gfx_pro_jpeg_rc_cow_hook(uint32_t selector, uint32_t width, uint32_t height,
                                                  uint32_t image_class, uint32_t quality,
                                                  ProFmtJpegRcParam20 **out_param, const void *secondary) {
    __atomic_fetch_add(&g_fmt_telem.jpeg_param_calls, 1u, __ATOMIC_RELAXED);

    /* The same caller also supplies thumbnails, alternate classes and a second record bank.
     * Accept L and M pictures of any shape, and only when both records belong to the same size
     * and quality. */
    if (selector != 1u || image_class != 1u || quality > 2u || !out_param ||
        width * height < 20000000u) return 0u;
    uint32_t offset = (uint32_t)((uintptr_t)*out_param - PRO_FMT_JPEG_PRIMARY);
    uint32_t key = offset / 80u;
    if (key > 40u || offset != key * 80u + quality * 20u ||
        (uintptr_t)secondary != PRO_FMT_JPEG_SECONDARY + key * 48u + quality * 12u) return 0u;

    uint32_t mode = fmt_get_jpeg_hdr_mode();
    uint32_t q_init = 0u;
    if (mode == PRO_FMT_JPEG_ULTRA_Q98) {
        q_init = PRO_FMT_JPEG_Q98_INIT;
    } else if (mode == PRO_FMT_JPEG_MAX_Q99) {
        q_init = PRO_FMT_JPEG_Q99_INIT;
    } else {
        /* STOCK / ULTRA_HDR / HLG_HIF / PQ_HIF: leave stock global ptr untouched */
        return 0u;
    }

    /* Never coarser than stock: SUPER FINE already lies between 98 and 99. A file over the stock
     * limit is encoded again by stock itself with coarser tables, up to ten times. */
    if ((*out_param)->q_init <= q_init || !(*out_param)->limit_bytes) {
        return 0u;
    }

    /* Under the stock still lock (0x0229CDC4), snapshot the current record
     * for every shot. 0x042F38FC writes cur_limit back through the pointer.
     * Keep that write private and let stock compute both byte limits. */
    uint32_t slot = __atomic_fetch_add(&g_fmt_jpeg_cow_idx, 1u, __ATOMIC_RELAXED) &
                    (PRO_FMT_JPEG_COW_SLOTS - 1u);
    ProFmtJpegRcParam20 *cow = &g_fmt_jpeg_cow[slot];
    *cow = **out_param;
    cow->q_init      = q_init;

    /* Publish CoW entry before replacing *out_param */
    __atomic_thread_fence(__ATOMIC_RELEASE);
    *out_param = cow;

    __atomic_fetch_add(&g_fmt_telem.jpeg_cow_applied, 1u, __ATOMIC_RELAXED);
    if (q_init == PRO_FMT_JPEG_Q98_INIT) {
        __atomic_fetch_add(&g_fmt_telem.jpeg_cow_q98, 1u, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&g_fmt_telem.jpeg_cow_q99, 1u, __ATOMIC_RELAXED);
    }
    return 1u;
}

PRO_FMT_NO_NEON uint32_t gfx_pro_jpeg_hard_cap_hook(const ProFmtJpegRcParam20 *param,
                                                    uint32_t stock_limit_bytes) {
    /* 0x0233C7DC belongs to the class-0 path. Preserve the displaced LSL. */
    (void)param;
    __atomic_fetch_add(&g_fmt_telem.jpeg_hard_cap_passthrough, 1u, __ATOMIC_RELAXED);
    return stock_limit_bytes << 1;
}

/* ============================================================================
 * 4. Movie bitrate and format hooks
 * ========================================================================== */

/* 2.13 request class, input width and active rectangle from stock 0x023991C8,
 * 0x02398E44 and 0x0239A17C. The ARM regression checks these against the ROM.
 * Keep the proposed output separate from the measured source. In particular,
 * S16's V_SIZE is not the usable height of request 140. */
typedef struct {
    uint16_t width, height;
    uint8_t fps, request, request_class;
    uint16_t input_width, active_width, active_height;
} ProFmtMovieCandidate;

static const ProFmtMovieCandidate k_movie_candidates[] = {
    {3840, 2880,   0, PRO_FMT_IMX461_REQ_SLOT8_OG30,  2, 3968, 3882, 2912},
    {2880, 2160,   0, PRO_FMT_IMX461_REQ_SLOT8_OG30,  2, 3968, 3882, 2912},
    {1920, 1080,  75, PRO_FMT_IMX461_REQ_FHD60_MIN,   3, 3968, 3882, 1092}, /* pro_gate_table.c */
    {1280,  720, 120, PRO_FMT_IMX461_REQ_SLOT18_140P, 5, 3968, 3882,  582}
};

PRO_FMT_NO_NEON static const ProFmtMovieCandidate *fmt_movie_candidate(uint32_t og, uint32_t hf) {
    if (!hf && og >= PRO_FMT_OG_4K_3840x2880 && og <= PRO_FMT_OG_29K_2880x2160)
        return &k_movie_candidates[og - 1u];
    if (!og && hf >= PRO_FMT_HFPS_1080P75 && hf <= PRO_FMT_HFPS_720P120)
        return &k_movie_candidates[2u + hf - 1u];
    return NULL;
}

/* 2.13 allocator 0x022941CC, modes 3..8. The shared type 25 raw slots are
 * rebased by 0x0232C6C8 for both stock UHD requests. These are full-row
 * storage bounds, independent of sensor phase and the encoder dimensions. */
typedef struct {
    uint32_t base, pitch, offset;
    uint16_t type, count;
    uint32_t flags;
    uint32_t stock_capacity, stock_rows;
} ProFmtMoviePool;

static const ProFmtMoviePool k_movie_pools[] = {
    {0x02725320u,  8192u, 0x84080u, 25u, 10u, PRO_FMT_MOV_BUF_RAW,        0x12DE000u, 2240u},
    {0x02727FC0u, 18432u,       0u, 27u,  8u, PRO_FMT_MOV_BUF_PROCESSING, 0x4968000u, 4176u},
    {0x02725500u, 11008u,       0u, 28u, 22u, PRO_FMT_MOV_BUF_OUTPUT,     0x16AD000u, 2160u}
};

PRO_FMT_NO_NEON static uint32_t fmt_pool_gap(const ProFmtMoviePool *pool, uint16_t lines,
                                             uint32_t *flags) {
    /* Only the fixed, verified pitches enter this product. Even 65535 lines
     * at the largest pitch plus the raw offset fit in a 32-bit word. */
    uint32_t need = pool->offset + pool->pitch * lines;
#if defined(__arm__)
    uint32_t capacity = UINT32_MAX, rows = UINT32_MAX;
    for (uint32_t mode = 0u; mode < 6u; ++mode) {
        uint32_t dir = 0x027350B8u + 8u * (33u * mode + pool->type);
        const volatile uint32_t *entry = (const volatile uint32_t *)(uintptr_t)dir;
        uint32_t shared = pool->type == 25u;
        uint32_t base = pool->base + (shared ? 0u : mode * pool->count * 48u);
        /* Check the directory without following any pointer read from RAM. */
        if (entry[0] != pool->count || entry[1] != base) goto invalid;
        if (shared && mode) continue;
        for (uint32_t i = 0u; i < pool->count; ++i) {
            const volatile uint32_t *slot = (const volatile uint32_t *)(uintptr_t)(base + 48u*i);
            uint32_t size = slot[6], height = slot[9];
            /* Editing only the declared size cannot enlarge the reserved
             * physical span or move the following stock slot. */
            if (slot[7] != pool->pitch || size <= pool->offset || size > pool->stock_capacity ||
                !height || height > pool->stock_rows) goto invalid;
            if (size < capacity) capacity = size;
            if (height < rows) rows = height;
        }
    }
#else
    /* Host regression uses the same values verified by trace_open_gate. */
    uint32_t capacity = pool->stock_capacity, rows = pool->stock_rows;
#endif
    if (capacity < need || rows < lines) *flags |= pool->flags;
    return capacity < need ? need - capacity : 0u;
#if defined(__arm__)
invalid:
    *flags |= PRO_FMT_MOV_BUF_INVALID | pool->flags;
    return UINT32_MAX;
#endif
}

PRO_FMT_NO_NEON static void fmt_open_gate_buffers(const ProFmtMovieCandidate *p,
                                                  ProFmtMovieBufferAudit *a) {
    /* Both candidates need the full input before the 3840x2880 crop. Only
     * the last pool benefits from reducing the output to 2880x2160. */
    a->raw_shortfall = fmt_pool_gap(&k_movie_pools[0], p->active_height, &a->flags);
    a->processing_shortfall = fmt_pool_gap(&k_movie_pools[1], p->active_height, &a->flags);
    a->output_shortfall = fmt_pool_gap(&k_movie_pools[2], p->height, &a->flags);
#if defined(__arm__)
    for (uint32_t i = 0u; i < 4u; ++i) {
        const volatile uint32_t *row = (const volatile uint32_t *)(uintptr_t)(0x02736AA8u + i*0x120u);
        if (row[0] != 4u + i) a->flags |= PRO_FMT_MOV_BUF_INVALID;
        if (row[0x28/4] < p->active_width || row[0x2C/4] < p->active_height ||
            row[0x100/4] < 3840u || row[0x104/4] < 2880u)
            a->flags |= PRO_FMT_MOV_BUF_CROP;
    }
#else
    a->flags |= PRO_FMT_MOV_BUF_CROP; /* All four stock rows offer 3868x2176. */
#endif
}

PRO_FMT_NO_NEON static inline uint32_t fmt_candidate_rejections(const ProFmtMovieCandidate *p,
                                                               const ProFmtMovieBufferAudit *audit) {
    /* The caller at 0x024FEE90 has already consumed the stock class before
     * our 0x02509964 hook. Requests 91..121 all use a class-3, 11776-wide
     * movie input. A late sensor ID write cannot reconfigure that producer. */
    uint32_t reason = 0u;
    if (p->request_class != 3u) reason |= PRO_FMT_MOV_REJECT_CLASS;
    if (p->input_width != 11776u || audit->flags) reason |= PRO_FMT_MOV_REJECT_LAYOUT;
    if (p->active_width < p->width || p->active_height < p->height)
        reason |= PRO_FMT_MOV_REJECT_WINDOW;
    /* The extended settings use stock aspect 2 (16:9). No 4:3 movie route
     * is installed. A change to an encoder width/height getter cannot add it. */
    if (p->width * 9u != p->height * 16u) reason |= PRO_FMT_MOV_REJECT_ASPECT;
    /* Matching integer rates shared by the movie rows, normal recorder
     * selector and MVE switch. 23.976, 29.97 and 59.94 are fractional. */
    if (p->fps && p->fps != 24u && p->fps != 25u && p->fps != 50u)
        reason |= PRO_FMT_MOV_REJECT_RATE;
    return reason;
}

#ifdef PRO_FEATURE_TESTS
PRO_FMT_NO_NEON uint32_t pro_format_movie_static_candidate(uint32_t og, uint32_t hf,
                                                           ProFmtMovieStaticCandidate *info) {
    const ProFmtMovieCandidate *p = fmt_movie_candidate(og, hf);
    if (!info) return PRO_FMT_MOV_REJECT_MODE;
    if (!p) {
        /* S03 has a proposed strip but no recorder-row override. */
        if (og == PRO_FMT_OG_4K_CROP_1TO1 && !hf) {
            info->target_wh = 3840u | (2160u << 16);
            info->active_wh = 11776u | (PRO_FMT_IMX461_CROP4K_VSIZE << 16);
            info->request = PRO_FMT_IMX461_REQ_S3_MIN;
        } else {
            info->target_wh = info->active_wh = info->request = 0u;
        }
        return PRO_FMT_MOV_REJECT_MODE;
    }
    info->target_wh = p->width | ((uint32_t)p->height << 16);
    info->active_wh = p->active_width | ((uint32_t)p->active_height << 16);
    info->request = p->request;
    const ProFmtMovieBufferAudit empty = {0};
    return fmt_candidate_rejections(p, &empty);
}
#endif

PRO_FMT_NO_NEON static uint32_t fmt_movie_admit(uint32_t og, uint32_t hf,
                                                ProFmtMovieBufferAudit *audit) {
    *audit = (ProFmtMovieBufferAudit){0};
    if (!og && !hf) return 0u;
    const ProFmtMovieCandidate *p = fmt_movie_candidate(og, hf);
    if (!p) return PRO_FMT_MOV_REJECT_MODE;
#if defined(__arm__)
    /* 75p exists only while its sensor table is loaded. */
    if (hf == PRO_FMT_HFPS_1080P75)
#ifdef PRO_FHD75
        return pro_gate_table_loaded && pro_gate_table_loaded() == PRO_GATE_TABLE_HFR75
               ? 0u : PRO_FMT_MOV_REJECT_MODE;
#else
        return PRO_FMT_MOV_REJECT_MODE;
#endif
#endif
    if (og) fmt_open_gate_buffers(p, audit);
    return fmt_candidate_rejections(p, audit);
}

PRO_FMT_NO_NEON uint32_t pro_format_movie_reject_reason(uint32_t og, uint32_t hf) {
    ProFmtMovieBufferAudit audit;
    return fmt_movie_admit(og, hf, &audit);
}

PRO_FMT_NO_NEON static void fmt_movie_rejected(uint32_t og, uint32_t hf, uint32_t reason,
                                               uint32_t *counter, const ProFmtMovieBufferAudit *audit) {
    uint32_t status = (og & 255u) | ((hf & 255u) << 8) | (reason << 16);
    ProFmtMovieBufferAudit *dst = &FMT_MOV_EXT->diag.buffers;
    __atomic_store_n(&dst->raw_shortfall, audit->raw_shortfall, __ATOMIC_RELAXED);
    __atomic_store_n(&dst->processing_shortfall, audit->processing_shortfall, __ATOMIC_RELAXED);
    __atomic_store_n(&dst->output_shortfall, audit->output_shortfall, __ATOMIC_RELAXED);
    __atomic_store_n(&dst->flags, audit->flags, __ATOMIC_RELAXED);
    __atomic_store_n(&FMT_MOV_EXT->diag.last_rejection, status, __ATOMIC_RELAXED);
    __atomic_fetch_add(counter, 1u, __ATOMIC_RELAXED);
}

PRO_FMT_NO_NEON uint32_t pro_format_movie_check_request(uint32_t og, uint32_t hf) {
    ProFmtMovieBufferAudit audit;
    uint32_t reason = fmt_movie_admit(og, hf, &audit);
    if (reason)
        fmt_movie_rejected(og, hf, reason, &FMT_MOV_EXT->diag.rejected_requests, &audit);
    return reason;
}

/* Every consumer, including the sensor hook, makes the same admission decision.
 * A stale tail byte or manual setting must not bypass the menu check.
 * 2880 x 2160 changes stock tables instead, see pro_gate_table.c. */
PRO_FMT_NO_NEON static const ProFmtMovieCandidate *fmt_live_movie(uint32_t res) {
    if (res != 7u) return NULL;
    uint32_t hf = fmt_get_high_fps_mode();
    if (!hf) return NULL;
    uint32_t og = fmt_get_open_gate_mode();
    ProFmtMovieBufferAudit audit;
    uint32_t reason = fmt_movie_admit(og, hf, &audit);
    if (reason) {
        fmt_movie_rejected(og, hf, reason, &FMT_MOV_EXT->diag.fallback_calls, &audit);
        return NULL;
    }
    return fmt_movie_candidate(og, hf);
}

PRO_FMT_NO_NEON uint32_t gfx_pro_vid_bitrate_bps_hook(uint32_t stock_kibps, uint32_t is_hs) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.vid_bps_calls, 1u, __ATOMIC_RELAXED);

    uint32_t tier = fmt_get_vid_bitrate_tier();
    if (tier == PRO_FMT_VBR_STOCK || tier >= PRO_FMT_VBR_COUNT) {
        return stock_kibps << 10;
    }

    /* High speed keeps the stock rate. Its one-second buffers hold 13 to 33 MB
     * (0x0232D888), 500 Mb/s needs 62.5 MB. */
    if (is_hs != 0u) return stock_kibps << 10;
    uint32_t bps = k_fmt_vid_bps[tier];
    __atomic_fetch_add(&ext->telem.vid_bps_overrides, 1u, __ATOMIC_RELAXED);
    return bps;
}

PRO_FMT_NO_NEON uint32_t gfx_pro_vid_rc_cap_fhd_hook(void) {
    return fmt_vid_rc_cap(1u, fmt_get_vid_bitrate_tier());
}

PRO_FMT_NO_NEON void gfx_pro_mov_mode_post_cfg_hook(void *enc_cfg, const uint8_t *row64) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.mov_post_cfg_calls, 1u, __ATOMIC_RELAXED);
    if (!enc_cfg || !row64) return;

    uint8_t *cfg = (uint8_t *)enc_cfg;
    const ProFmtMovieCandidate *p = fmt_live_movie(row64[1]);
    if (p) {
        fmt_write_le16(cfg + 0xA94u, p->width);
        fmt_write_le16(cfg + 0xA96u, p->height);
        if (p->fps) fmt_write_le16(cfg + 0xA98u, (uint16_t)(p->fps * 100u));
        __atomic_fetch_add(&ext->telem.mov_post_cfg_overrides, 1u, __ATOMIC_RELAXED);
    }

    __atomic_store_n(&ext->diag.encoder_wh, fmt_read_le32(cfg + 0xA94u), __ATOMIC_RELAXED);
    __atomic_store_n(&ext->diag.encoder_fps100, fmt_read_le16(cfg + 0xA98u), __ATOMIC_RELAXED);
}

/* Keep movie (mvhd and timecode mdhd) and video (mdhd) on the same clock.
 * Stock 0x0233E7F4 reads +0x2C independently of the +0x28 reads at 0x0233E5FC
 * and 0x0233F218. Changing just one produced a 75000/24000 split on camera.
 * Preserve the original selector byte. The stock recorder independently
 * consults ctx+0x8E3, so preparing this row alone cannot enable a new rate. */
PRO_FMT_NO_NEON static void fmt_prepare_movie_row(uint8_t *dst, const ProFmtMovieCandidate *p) {
    if (p->fps) {
        uint32_t clock = p->fps * 1000u;
        fmt_write_le16(dst + 0x06u, (uint16_t)(p->fps * 100u));
        fmt_write_le32(dst + 0x28u, clock);
        fmt_write_le32(dst + 0x2Cu, clock);
        fmt_write_le32(dst + 0x30u, 1000u);
        fmt_write_le32(dst + 0x34u, p->fps);
        fmt_write_le32(dst + 0x38u, 48000u);
    }
    uint32_t min_level = p->fps ? 156u : 183u;
    if (fmt_read_le32(dst + 0x3Cu) < min_level) fmt_write_le32(dst + 0x3Cu, min_level);
}

PRO_FMT_NO_NEON uint32_t pro_format_movie_prepare_row(ProFmtMovRow64 *out, const uint8_t *stock,
                                                      uint32_t og, uint32_t hf) {
    const ProFmtMovieCandidate *p = fmt_movie_candidate(og, hf);
    if (!out || !stock || !p || stock[0] != 0u || stock[1] != (og ? 8u : 7u) ||
        stock[2] != 2u || stock[3] < 1u || stock[3] > 6u) return 0u;
    static const uint16_t fps100[] = {2397u, 2400u, 2500u, 2997u, 5000u, 5994u};
    uint32_t base = fps100[stock[3] - 1u];
    uint32_t chunk = (base + 50u) / 100u;
    uint32_t delta = base == chunk * 100u ? 1000u : 1001u;
    if (fmt_read_le16(stock + 6u) != base ||
        fmt_read_le32(stock + 0x28u) != chunk * 1000u ||
        fmt_read_le32(stock + 0x2Cu) != chunk * 1000u ||
        fmt_read_le32(stock + 0x30u) != delta ||
        fmt_read_le32(stock + 0x34u) != chunk ||
        fmt_read_le32(stock + 0x38u) != delta * 48u) return 0u;
    /* Do not downrate a 50/59.94p selector by patching just the movie table. */
    if (og && base > 3000u) return 0u;
    fmt_copy(out->raw, stock, sizeof(out->raw));
    fmt_prepare_movie_row(out->raw, p);
    return 1u;
}

PRO_FMT_NO_NEON static const uint8_t *fmt_mov_row_for_tier(const uint8_t *stock_row64, uint32_t tier) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.mov_row_calls, 1u, __ATOMIC_RELAXED);
    if (!stock_row64) return NULL;

    const uint8_t *row = stock_row64;
    const ProFmtMovieCandidate *p = fmt_live_movie(row[1]);
    uint32_t need_br = tier != PRO_FMT_VBR_STOCK && tier < PRO_FMT_VBR_COUNT;
    if (need_br || p) {
        uint32_t slot = __atomic_fetch_add(&ext->cow_row_idx, 1u, __ATOMIC_RELAXED)
                      & (PRO_FMT_MOV_ROW_COW_SLOTS - 1u);
        uint8_t *dst = ext->cow_rows[slot].raw;
        fmt_copy(dst, row, sizeof(ProFmtMovRow64));
        if (p) fmt_prepare_movie_row(dst, p);
        if (need_br && fmt_read_le32(dst + 0x3Cu) < 183u) fmt_write_le32(dst + 0x3Cu, 183u);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __atomic_fetch_add(&ext->telem.mov_row_overrides, 1u, __ATOMIC_RELAXED);
        row = dst;
    }
    __atomic_store_n(&ext->diag.row_selectors, fmt_read_le32(row), __ATOMIC_RELAXED);
    __atomic_store_n(&ext->diag.movie_clock, fmt_read_le32(row + 0x28u), __ATOMIC_RELAXED);
    __atomic_store_n(&ext->diag.video_clock, fmt_read_le32(row + 0x2Cu), __ATOMIC_RELAXED);
    __atomic_store_n(&ext->diag.sample_delta, fmt_read_le32(row + 0x30u), __ATOMIC_RELAXED);
    __atomic_store_n(&ext->diag.samples_per_chunk, fmt_read_le32(row + 0x34u), __ATOMIC_RELAXED);
    __atomic_store_n(&ext->diag.audio_samples_per_chunk, fmt_read_le32(row + 0x38u), __ATOMIC_RELAXED);
    return row;
}

/* Keep the original one-argument API for callers without an encoder context,
 * including arm_wiring.c. The stock return site also supplies actual bps. */
#if defined(__arm__)
__attribute__((retain))
#endif
PRO_FMT_NO_NEON const uint8_t *gfx_pro_mov_row_lookup_hook(const uint8_t *stock_row64) {
    return fmt_mov_row_for_tier(stock_row64, fmt_get_vid_bitrate_tier());
}

PRO_FMT_NO_NEON void gfx_pro_mov_mve_fps_hook(uint32_t res_code,
                                               volatile uint32_t *mve_fps_q16) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.mov_mve_fps_calls, 1u, __ATOMIC_RELAXED);
    if (!mve_fps_q16) return;

    const ProFmtMovieCandidate *p = fmt_live_movie(res_code);
    if (p && p->fps) {
        *mve_fps_q16 = (uint32_t)p->fps << 16;
        __atomic_fetch_add(&ext->telem.mov_mve_fps_overrides, 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&ext->diag.mve_fps_q16, *mve_fps_q16, __ATOMIC_RELAXED);
}

PRO_FMT_NO_NEON uint32_t gfx_pro_mov_wh_hook(uint32_t is_height,
                                             uint32_t res_code,
                                             uint32_t aspect_code,
                                             uint32_t *out_dim) {
    if (!out_dim || aspect_code != 2u) return 0u;
    const ProFmtMovieCandidate *p = fmt_live_movie(res_code);
    if (!p) return 0u;
    *out_dim = is_height ? p->height : p->width;
    __atomic_fetch_add(&FMT_MOV_EXT->telem.mov_wh_overrides, 1u, __ATOMIC_RELAXED);
    return 1u;
}

PRO_FMT_NO_NEON void gfx_pro_imx461_mode_set_hook(uint8_t *sensor_req) {
    if (!sensor_req) return;
    uint8_t req_id = sensor_req[9];
    /* Preserve every still request. FAST selects only an LSRAW budget. */
    if (req_id < PRO_FMT_IMX461_REQ_4K_MOV_MIN || req_id > PRO_FMT_IMX461_REQ_FHD60_MAX)
        return;
    const ProFmtMovieCandidate *p = fmt_live_movie(req_id <= PRO_FMT_IMX461_REQ_4K_MAX ? 8u : 7u);
    /* S08 must already have been selected upstream of the class lookup.
     * Never change an established UHD input at the late sensor setter. */
    if (p && p->fps) {
        sensor_req[9] = p->request;
        __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&FMT_MOV_EXT->diag.sensor_request, sensor_req[9], __ATOMIC_RELAXED);
}

/* ============================================================================
 * 5. v12.9 Uninstalled sensor experiments
 * ========================================================================== */

/* Word offsets in the RAM shadow at 0x02FEDED0. Stock 0x024FCCD8 preserves
 * 16 words, then 0x024F7018 submits register 0x4D and updates its shadow
 * at +0x144 before the experimental hook at 0x024FCE84. Keep both sets. */
static const uint16_t k_fmt_shadow_dyn_word_offs[] = {
    0x006Cu >> 2, 0x0074u >> 2, 0x007Cu >> 2, 0x0084u >> 2,
    0x008Cu >> 2, 0x0094u >> 2, 0x00BCu >> 2, 0x00C4u >> 2,
    0x00CCu >> 2, 0x00D4u >> 2, 0x00DCu >> 2, 0x00E4u >> 2,
    0x00ECu >> 2, 0x00F4u >> 2, 0x00FCu >> 2, 0x0144u >> 2,
    0x01F4u >> 2
};

PRO_FMT_NO_NEON uint32_t pro_format_imx461_apply_crop4k_shadow(uint32_t req_id,
                                                               uint32_t *shadow_base,
                                                               const uint32_t *s03_src) {
    if (!shadow_base) {
        return 0u;
    }
    if (fmt_get_open_gate_mode() != PRO_FMT_OG_4K_CROP_1TO1) {
        return 0u;
    }
    if (__atomic_load_n(&FMT_MOV_EXT->cfg.crop4k_s4_armed, __ATOMIC_ACQUIRE) == 0u) {
        return 0u; /* Fail-closed by default until explicitly armed! */
    }

    uint32_t is_mov_4k = (req_id >= PRO_FMT_IMX461_REQ_4K_MOV_MIN &&
                          req_id <= PRO_FMT_IMX461_REQ_4K_MAX) ? 1u : 0u;
    if (!is_mov_4k || !s03_src) return 0u;

    /* Copy S03 to the movie shadow without resetting live values. */
    {
        enum { live_words = sizeof k_fmt_shadow_dyn_word_offs / sizeof k_fmt_shadow_dyn_word_offs[0] };
        uint32_t dyn_save[live_words];
        for (uint32_t k = 0u; k < live_words; k++) {
            dyn_save[k] = shadow_base[k_fmt_shadow_dyn_word_offs[k]];
        }
        for (uint32_t w = 0u; w < (PRO_FMT_IMX461_SLOT_BYTES >> 2); w++) {
            shadow_base[w] = s03_src[w];
        }
        for (uint32_t k = 0u; k < live_words; k++) {
            shadow_base[k_fmt_shadow_dyn_word_offs[k]] = dyn_save[k];
        }
    }

    /* Patch ONLY the 5 ROI value words in RW shadow RAM (0x02FEDEF4..0x02FEDF14):
     *   i=4 (word  9): reg[0x0005] = 0x01 (ROI enable)
     *   i=5 (word 11): reg[0x0006] = 0x17 (V_START_LO, 0x0D17=3351 ODD Bayer-safe!)
     *   i=6 (word 13): reg[0x0007] = 0x0D (V_START_HI)
     *   i=7 (word 15): reg[0x0008] = 0xA0 (V_SIZE_LO, 0x08A0=2208)
     *   i=8 (word 17): reg[0x0009] = 0x08 (V_SIZE_HI)
     * NEVER mutates master table 0x028DFC4C! */
    shadow_base[9]  = 0x01u;
    shadow_base[11] = (uint32_t)(PRO_FMT_IMX461_CROP4K_VSTART & 0xFFu);
    shadow_base[13] = (uint32_t)((PRO_FMT_IMX461_CROP4K_VSTART >> 8) & 0xFFu);
    shadow_base[15] = (uint32_t)(PRO_FMT_IMX461_CROP4K_VSIZE & 0xFFu);
    shadow_base[17] = (uint32_t)((PRO_FMT_IMX461_CROP4K_VSIZE >> 8) & 0xFFu);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
    return 1u;
}

PRO_FMT_NO_NEON void gfx_pro_imx461_shadow_patch_hook(uint32_t req_id) {
#if defined(__arm__)
    uint32_t *shadow_base = (uint32_t *)(uintptr_t)PRO_FMT_IMX461_SHADOW_BASE_ADDR;
    const uint32_t *s03_src = (const uint32_t *)(uintptr_t)(PRO_FMT_IMX461_SLOT_TBL_ADDR +
                                                            3u * PRO_FMT_IMX461_SLOT_BYTES);
    (void)pro_format_imx461_apply_crop4k_shadow(req_id, shadow_base, s03_src);
#else
    (void)req_id;
#endif
}

PRO_FMT_NO_NEON uint32_t gfx_pro_still_req_select_hook(uint32_t stock_req_id,
                                                       const void *ctx,
                                                       uint32_t is_movie) {
    /* 0x0239BB00 returns a separate calibration flag to its caller. */
    (void)ctx;
    (void)is_movie;
    return stock_req_id;
}

PRO_FMT_NO_NEON uint32_t gfx_pro_es_fps_timer_hook(uint32_t stock_ms,
                                                   uint32_t shutter_type,
                                                   uint32_t thermal_flags) {
    /* 0x022EE280 receives a computed callback delay including EEPROM
     * compensation. There is no proven constant burst-only pause here. */
    (void)shutter_type;
    (void)thermal_flags;
    return stock_ms;
}

/* ============================================================================
 * ARMv7 Naked Trampolines (8-byte SP aligned, VFPv4-D16 safe, thread-safe)
 * ========================================================================== */

#if defined(__arm__)

__attribute__((naked))
void gfx_pro_tramp_lsraw_cfg(void) {
    __asm__ volatile(
        /* Stock r1=0 for lossless, r2/r3 are input/output descriptors.
         * The fifth argument at [sp] receives the LSRAW configuration. */
        "ldr   r12, [sp, #0]\n"
        "push  {r4, r5, r6, lr}\n"          /* 16 B -> 8 B SP aligned */
        "mov   r4, r12\n"                   /* r4 = out */
        "mov   r5, r0\n"                    /* r5 = ctx */
        "mov   r6, r1\n"                    /* r6 = stock_lossy */
        "sub   sp, sp, #8\n"                /* 8 B SP aligned synthetic 5th arg */
        "str   r12, [sp, #0]\n"
        "adr   lr, 1f\n"                    /* stock pop pc returns to 1f */
        "push  {r4, r5, r6, r7, r8, r9, r11, lr}\n" /* displaced @ 0x02297B64 */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x02297B68\n"
        "1:\n"
        "add   sp, sp, #8\n"
        "mov   r0, r5\n"
        "mov   r1, r6\n"
        "mov   r2, r4\n"
        "bl    gfx_pro_lsraw_post_cfg_hook\n"
        "pop   {r4, r5, r6, pc}\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_vid_rc_cap_4k(void) {
    __asm__ volatile(
        /* Entry @ 0x0233B60C: r3=0x02A44824, r2 dead (overwritten by cap) */
        "push  {r0, r1, r3, r4, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "ldr   r0, [r3, #0x10]\n"
        "mov   r1, #0\n"
        "bl    fmt_vid_rc_cap_for_target\n"
        "mov   r2, r0\n"
        "pop   {r0, r1, r3, r4, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0233B614\n"                /* skip stock movt r2 -> str r2, [r3, #0x18] */
    );
}

/* Entry @ 0x0233B64C, the encoder's tags unless the clip is stock HLG. r4=ctx, r0-r3 and r12 are free, lr is
 * on the stack. With our tags go on at 0x0233B4F8, where every stock case ends. */
__attribute__((naked))
void gfx_pro_tramp_clip_tags_encoder(void) {
    __asm__ volatile(
        "movw  r0, #0x4848\n"               /* 0x02A44824 + 0x24: primaries, transfer, matrix */
        "movt  r0, #0x02a4\n"
        "bl    gfx_pro_clip_tags_encoder\n"
        "cmp   r0, #0\n"
        "ldrne pc, [pc, #4]\n"
        ".word 0xe2844903\n"                /* add r4, r4, #0xc000 (displaced) */
        "ldr   pc, [pc, #0]\n"
        ".word 0x0233b4f8\n"
        ".word 0x0233b650\n"
    );
}

/* Entry @ 0x0233E408, the header's 'colr' box unless the clip is stock HLG. r4=box, r5=recording class. The rest as
 * above. With our tags go on at 0x0233E440, stock's return. Neither caller uses the result. */
__attribute__((naked))
void gfx_pro_tramp_clip_tags_header(void) {
    __asm__ volatile(
        "mov   r0, r4\n"
        "mov   r1, r5\n"
        "bl    gfx_pro_clip_tags_header\n"
        "cmp   r0, #0\n"
        "ldrne pc, [pc, #4]\n"
        ".word 0xe2453005\n"                /* sub r3, r5, #5 (displaced) */
        "ldr   pc, [pc, #0]\n"
        ".word 0x0233e440\n"
        ".word 0x0233e40c\n"
    );
}

/* BL 0x02322148 is a direct veneer for 0x042F4DE8. Use the original
 * nine-argument AAPCS signature, including the three stack out-pointers. */
PRO_FMT_NO_NEON uint32_t gfx_pro_tramp_jpeg_rc_param_get(
        uint32_t selector, uint32_t width, uint32_t height, uint32_t image_class,
        uint32_t quality, uint32_t aux, ProFmtJpegRcParam20 **primary,
        void **secondary, void **flags) {
    typedef uint32_t (*Lookup)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                               uint32_t, ProFmtJpegRcParam20 **, void **, void **);
    Lookup stock = (Lookup)(uintptr_t)PRO_FMT_FN_JPEG_RC_PARAM_GET;
    uint32_t result = stock(selector, width, height, image_class, quality, aux,
                            primary, secondary, flags);
    if (result == 0u && secondary && flags && (uintptr_t)*flags == 0x042F648Cu) {
        (void)gfx_pro_jpeg_rc_cow_hook(selector, width, height, image_class, quality,
                                       primary, *secondary);
    }
    return result;
}

__attribute__((naked))
void gfx_pro_tramp_jpeg_hard_cap(void) {
    __asm__ volatile(
        /* Entry @ 0x0233C7DC: r2=param ([r4,#0x300]), r3=limit_bytes ([r2,#0x10]) */
        "push  {r0, r1, r2, r4, r12, lr}\n" /* 24 B -> 8 B SP aligned; preserves r2 & r4 */
        "mov   r0, r2\n"
        "mov   r1, r3\n"
        "bl    gfx_pro_jpeg_hard_cap_hook\n"
        "mov   r3, r0\n"
        "pop   {r0, r1, r2, r4, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0233C7E0\n"                /* add r3, r3, #7; bic r3, r3, #7; str */
    );
}

__attribute__((naked))
void gfx_pro_tramp_vid_bitrate_bps(void) {
    __asm__ volatile(
        /* Entry @ 0x0233D678 (replaces lsl r3, r3, #10):
         * r2 = enc_cfg ([r7,#0x670]), r3 = stock_kibps, r12 dead */
        "push  {r0, r1, r2, r4, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "mov   r0, r3\n"
        "ldrb  r1, [r2, #0xa8d]\n"
        "bl    gfx_pro_vid_bitrate_bps_hook\n"
        "mov   r3, r0\n"
        "pop   {r0, r1, r2, r4, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0233D67C\n"                /* str r3, [r2, #0xa9c] */
    );
}

__attribute__((naked))
void gfx_pro_tramp_vid_rc_cap_fhd(void) {
    __asm__ volatile(
        /* Entry @ 0x0233B63C: r3=0x02A44824, r2 dead */
        "push  {r0, r1, r3, r4, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "ldr   r0, [r3, #0x10]\n"
        "mov   r1, #1\n"
        "bl    fmt_vid_rc_cap_for_target\n"
        "mov   r2, r0\n"
        "pop   {r0, r1, r3, r4, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0233B644\n"                /* str r2, [r3, #0x18] */
    );
}

__attribute__((naked))
void gfx_pro_tramp_mov_mode_post_cfg(void) {
    __asm__ volatile(
        /* Entry @ 0x0233D6E8 (replaces strb r2, [r3, #0xaa4]):
         * r2=[r5,#0x24], r3=enc_cfg, r5=matched_row64 */
        "strb  r2, [r3, #0xaa4]\n"
        "push  {r0, r1, r2, r3, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "mov   r0, r3\n"
        "mov   r1, r5\n"
        "bl    gfx_pro_mov_mode_post_cfg_hook\n"
        "pop   {r0, r1, r2, r3, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0233D6EC\n"                /* pop {r4, r5, r6, r7, r11, pc} */
    );
}

PRO_FMT_NO_NEON __attribute__((used)) static const uint8_t *
fmt_mov_row_for_target(const uint8_t *row, uint32_t bps) {
    return fmt_mov_row_for_tier(row, fmt_vid_tier_for_target(bps));
}

__attribute__((naked))
void gfx_pro_tramp_mov_row_lookup(void) {
    __asm__ volatile(
        /* Entry @ 0x0233D78C (replaces pop {r4, r5, r11, pc} at exit of 0x0233D6F0):
         * r0=stock_row64*, r3=mov_ctx (0x0233D6F8), SP 8-byte aligned.
         * Keep the stock hvcC level when the selected tier was vetoed. */
        "add   r1, r3, #0x7000\n"
        "ldr   r1, [r1, #0x670]\n"
        "ldr   r1, [r1, #0xa9c]\n"
        "bl    fmt_mov_row_for_target\n"
        "pop   {r4, r5, r11, pc}\n"
    );
}

/* The finalizer reads ctx+0x8E3 separately from the movie row. Capture both
 * selectors on the same MVE setup, without writing the recorder's context. */
PRO_FMT_NO_NEON __attribute__((used)) static void fmt_mov_mve_setup(const uint8_t *ctx,
                                                                   volatile uint32_t *q16) {
    __atomic_store_n(&FMT_MOV_EXT->diag.recorder_selectors, fmt_read_le16(ctx + 0x8E2u),
                     __ATOMIC_RELAXED);
    gfx_pro_mov_mve_fps_hook(ctx[0xC8C0u], q16);
}

__attribute__((naked))
void gfx_pro_tramp_mov_mve_fps(void) {
    __asm__ volatile(
        /* Entry @ 0x0233B438 (replaces add r3, r4, #49152):
         * r4=mov_ctx, r2=[r4+0x7670] (live!), r3 dead */
        "push  {r0, r1, r2, r4, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "mov   r0, r4\n"
        "movw  r1, #0x482c\n"               /* 0x02A44824 + 0x08 */
        "movt  r1, #0x02a4\n"
        "bl    fmt_mov_mve_setup\n"
        "pop   {r0, r1, r2, r4, r12, lr}\n"
        "add   r3, r4, #49152\n"            /* displaced @ 0x0233B438 */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0233B43C\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_mov_wh_width(void) {
    __asm__ volatile(
        /* Entry @ 0x012DAED4: r0=res, r1=aspect. Zero C overhead for stills! */
        "cmp   r0, #7\n"
        "cmpne r0, #8\n"
        "bne   1f\n"
        "push  {r0, r1, r2, r3, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "sub   sp, sp, #8\n"
        "mov   r2, r1\n"
        "mov   r1, r0\n"
        "mov   r0, #0\n"                    /* is_height = 0 */
        "mov   r3, sp\n"
        "bl    gfx_pro_mov_wh_hook\n"
        "cmp   r0, #0\n"
        "beq   2f\n"
        "ldr   r0, [sp, #0]\n"
        "add   sp, sp, #12\n"
        "pop   {r1, r2, r3, r12, pc}\n"
        "2:\n"
        "add   sp, sp, #8\n"
        "pop   {r0, r1, r2, r3, r12, lr}\n"
        "1:\n"
        ".word 0xe52db004\n"                /* str r11, [sp, #-4]! */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x012DAED8\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_mov_wh_height(void) {
    __asm__ volatile(
        /* Entry @ 0x012DB044: r0=res, r1=aspect. Zero C overhead for stills! */
        "cmp   r0, #7\n"
        "cmpne r0, #8\n"
        "bne   1f\n"
        "push  {r0, r1, r2, r3, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "sub   sp, sp, #8\n"
        "mov   r2, r1\n"
        "mov   r1, r0\n"
        "mov   r0, #1\n"                    /* is_height = 1 */
        "mov   r3, sp\n"
        "bl    gfx_pro_mov_wh_hook\n"
        "cmp   r0, #0\n"
        "beq   2f\n"
        "ldr   r0, [sp, #0]\n"
        "add   sp, sp, #12\n"
        "pop   {r1, r2, r3, r12, pc}\n"
        "2:\n"
        "add   sp, sp, #8\n"
        "pop   {r0, r1, r2, r3, r12, lr}\n"
        "1:\n"
        ".word 0xe52db004\n"                /* str r11, [sp, #-4]! */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x012DB048\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_imx461_mode_set(void) {
    __asm__ volatile(
        /* Entry @ 0x02509964: r0=sensor_req*, r1, r2 live */
        "push  {r0, r1, r2, r3, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "bl    gfx_pro_imx461_mode_set_hook\n"
        "pop   {r0, r1, r2, r3, r12, lr}\n"
        ".word 0xe92d4870\n"                /* push {r4, r5, r6, r11, lr} */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x02509968\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_imx461_shadow_patch(void) {
    __asm__ volatile(
        /* Entry @ 0x024FCE84 (is_bl=True replacing bl 0x024FC180):
         * r0=req_id, r1=extra_flag, lr=0x024FCE88 */
        "push  {r0, r1, r2, r3, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "bl    gfx_pro_imx461_shadow_patch_hook\n"
        "pop   {r0, r1, r2, r3, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"             /* tail-call stock 0x024FC180 */
        ".word 0x024FC180\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_still_req_select(void) {
    __asm__ volatile(
        /* Entry @ 0x0239BB00: r0=ctx, r1=is_movie, r2=out_flag_ptr */
        "push  {r4, r5, r6, lr}\n"          /* 16 B -> 8 B SP aligned */
        "mov   r4, r0\n"                    /* save ctx */
        "mov   r5, r1\n"                    /* save is_movie */
        "adr   lr, 1f\n"                    /* stock pop pc returns to 1f */
        "push  {r4, r5, r6, r7, r11, lr}\n" /* displaced @ 0x0239BB00 (0xE92D48F0, 24 B) */
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0239BB04\n"
        "1:\n"
        "mov   r1, r4\n"                    /* r1 = ctx */
        "mov   r2, r5\n"                    /* r2 = is_movie */
        "bl    gfx_pro_still_req_select_hook\n"
        "pop   {r4, r5, r6, pc}\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_es_fps_timer(void) {
    __asm__ volatile(
        /* Entry @ 0x022EE280 (is_bl=True replacing bl 0x01296C04):
         * r0=ms, r1=0, r2=0x022C6750, r3=&id, r4=orig_ctx+0x3000 ([r4,#0x368]=shutter_type) */
        "push  {r0, r1, r2, r3, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "ldrb  r1, [r4, #0x368]\n"          /* shutter_type: 3 == pure ES */
        "movw  r2, #0x6d44\n"               /* 0x038E6D44 thermal bitmask */
        "movt  r2, #0x038e\n"
        "ldr   r2, [r2]\n"
        "bl    gfx_pro_es_fps_timer_hook\n"
        "str   r0, [sp, #0]\n"              /* update saved r0 (ms) */
        "pop   {r0, r1, r2, r3, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"             /* tail-call stock 0x01296C04 */
        ".word 0x01296C04\n"
    );
}

PRO_FMT_NO_NEON uint32_t gfx_pro_format_hooks_get_hooks(ProFmtHookDesc *out_hooks,
                                                        uint32_t max_hooks) {
    static const ProFmtHookDesc k_hooks[PRO_FMT_TOTAL_HOOK_COUNT] = {
        {
            PRO_FMT_HOOK_LSRAW_CFG_ADDR,
            PRO_FMT_HOOK_LSRAW_CFG_RESUME,
            0u,
            PRO_FMT_HOOK_LSRAW_CFG_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_VID_RC_CAP_4K_ADDR,
            PRO_FMT_HOOK_VID_RC_CAP_4K_RESUME,
            0u,
            PRO_FMT_HOOK_VID_RC_CAP_4K_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_JPEG_PARAM_BL_ADDR,
            PRO_FMT_HOOK_JPEG_PARAM_BL_ADDR + 4u,
            0u,
            PRO_FMT_HOOK_JPEG_PARAM_BL_ORIG,
            1u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_JPEG_HARD_CAP_ADDR,
            PRO_FMT_HOOK_JPEG_HARD_CAP_RESUME,
            0u,
            PRO_FMT_HOOK_JPEG_HARD_CAP_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_VID_BITRATE_BPS_ADDR,
            PRO_FMT_HOOK_VID_BITRATE_BPS_RESUME,
            0u,
            PRO_FMT_HOOK_VID_BITRATE_BPS_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_VID_RC_CAP_FHD_ADDR,
            PRO_FMT_HOOK_VID_RC_CAP_FHD_RESUME,
            0u,
            PRO_FMT_HOOK_VID_RC_CAP_FHD_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_MOV_POST_CFG_ADDR,
            PRO_FMT_HOOK_MOV_POST_CFG_RESUME,
            0u,
            PRO_FMT_HOOK_MOV_POST_CFG_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_MOV_ROW_LOOKUP_ADDR,
            0u,
            0u,
            PRO_FMT_HOOK_MOV_ROW_LOOKUP_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_MOV_MVE_FPS_ADDR,
            PRO_FMT_HOOK_MOV_MVE_FPS_RESUME,
            0u,
            PRO_FMT_HOOK_MOV_MVE_FPS_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_MOV_WH_WIDTH_ADDR,
            PRO_FMT_HOOK_MOV_WH_WIDTH_RESUME,
            0u,
            PRO_FMT_HOOK_MOV_WH_WIDTH_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_MOV_WH_HEIGHT_ADDR,
            PRO_FMT_HOOK_MOV_WH_HEIGHT_RESUME,
            0u,
            PRO_FMT_HOOK_MOV_WH_HEIGHT_ORIG,
            0u, { 0u, 0u, 0u }
        },
        {
            PRO_FMT_HOOK_IMX461_MODE_SET_ADDR,
            PRO_FMT_HOOK_IMX461_MODE_SET_RESUME,
            0u,
            PRO_FMT_HOOK_IMX461_MODE_SET_ORIG,
            0u, { 0u, 0u, 0u }
        },
    };
    if (!out_hooks || max_hooks < 4u) {
        return 0u;
    }
    uint32_t n = (max_hooks >= PRO_FMT_TOTAL_HOOK_COUNT) ? PRO_FMT_TOTAL_HOOK_COUNT : 4u;
    for (uint32_t i = 0u; i < n; i++) {
        out_hooks[i] = k_hooks[i];
    }
    out_hooks[0].tramp_addr = (uint32_t)(uintptr_t)&gfx_pro_tramp_lsraw_cfg;
    out_hooks[1].tramp_addr = (uint32_t)(uintptr_t)&gfx_pro_tramp_vid_rc_cap_4k;
    out_hooks[2].tramp_addr = (uint32_t)(uintptr_t)&gfx_pro_tramp_jpeg_rc_param_get;
    out_hooks[3].tramp_addr = (uint32_t)(uintptr_t)&gfx_pro_tramp_jpeg_hard_cap;
    if (n >= PRO_FMT_TOTAL_HOOK_COUNT) {
        out_hooks[4].tramp_addr  = (uint32_t)(uintptr_t)&gfx_pro_tramp_vid_bitrate_bps;
        out_hooks[5].tramp_addr  = (uint32_t)(uintptr_t)&gfx_pro_tramp_vid_rc_cap_fhd;
        out_hooks[6].tramp_addr  = (uint32_t)(uintptr_t)&gfx_pro_tramp_mov_mode_post_cfg;
        out_hooks[7].tramp_addr  = (uint32_t)(uintptr_t)&gfx_pro_tramp_mov_row_lookup;
        out_hooks[8].tramp_addr  = (uint32_t)(uintptr_t)&gfx_pro_tramp_mov_mve_fps;
        out_hooks[9].tramp_addr  = (uint32_t)(uintptr_t)&gfx_pro_tramp_mov_wh_width;
        out_hooks[10].tramp_addr = (uint32_t)(uintptr_t)&gfx_pro_tramp_mov_wh_height;
        out_hooks[11].tramp_addr = (uint32_t)(uintptr_t)&gfx_pro_tramp_imx461_mode_set;
    }
    return n;
}

#endif /* defined(__arm__) */

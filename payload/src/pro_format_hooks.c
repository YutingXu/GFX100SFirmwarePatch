#include "pro_format_hooks.h"

#if defined(__arm__)
#include "pro_ab_slots.h"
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

typedef struct {
    uint8_t br_saved_valid;
    uint8_t vui_saved_valid;
    uint8_t pad[2];
    uint8_t orig_br[PRO_FMT_EE_BR_BYTES];
    uint8_t orig_vui[PRO_FMT_EE_VUI_BYTES];
} ProFmtEeBackup;

PRO_SHARED_STATE static ProFmtManualCfg      g_fmt_manual_cfg;
PRO_SHARED_STATE static ProFmtEeBackup       g_fmt_ee_bak;
PRO_SHARED_STATE static volatile uint32_t    g_fmt_ee_lock;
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
} ProFmtMovieExtState;

_Static_assert(sizeof(ProFmtMovieExtState) <= 256u, "ProFmtMovieExtState must fit in 256 B @ 0x0089E000");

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

/* Exact stock GFX100S 2.13 primary+alt bitrate mirror fallback (warm-boot guard) */
static const uint8_t k_fmt_stock_br_fallback[PRO_FMT_EE_BR_BYTES] = {
    0x00u, 0x10u, 0x06u,  0x00u, 0x08u, 0x03u,  0x00u, 0x84u, 0x01u,  0x00u, 0xC2u, 0x00u,
    0x00u, 0x40u, 0x06u,  0x00u, 0x20u, 0x03u,  0x00u, 0x90u, 0x01u,  0x00u, 0xC8u, 0x00u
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

PRO_FMT_NO_NEON static uint32_t fmt_read_le24(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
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

PRO_FMT_NO_NEON static void fmt_dcache_clean_range(const void *addr, uint32_t len) {
    if (!addr || len == 0u) {
        return;
    }
#if defined(__arm__)
    uintptr_t start = (uintptr_t)addr;
    uintptr_t end = start + (uintptr_t)len;
    if (end < start) {
        end = (uintptr_t)0xFFFFFFFFu;
    }
    uintptr_t cur = start & ~(uintptr_t)63u;
    while (cur < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(cur) : "memory"); /* DCCMVAC */
        if (cur > (uintptr_t)0xFFFFFFBFu) {
            break;
        }
        cur += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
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

PRO_FMT_NO_NEON static uint32_t fmt_get_vid_bitrate_tier(void) {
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

PRO_FMT_NO_NEON static uint32_t fmt_get_vid_vui_preset(void) {
    if (__atomic_load_n(&g_fmt_manual_cfg.override_active, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t v = __atomic_load_n(&g_fmt_manual_cfg.vid_vui_preset, __ATOMIC_ACQUIRE);
        return (v < PRO_FMT_VUI_COUNT) ? v : PRO_FMT_VUI_STOCK;
    }
    if (gfx_pro_native_menus_get_val) {
        uint32_t v = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_FLOG2_GAMUT);
        return (v < PRO_FMT_VUI_COUNT) ? v : PRO_FMT_VUI_STOCK;
    }
    return PRO_FMT_VUI_STOCK;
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
        return (j <= PRO_FMT_JPEG_Q99_HDR_HIF) ? j : PRO_FMT_JPEG_STOCK;
    }
    if (gfx_pro_native_menus_get_jpeg_hdr) {
        uint32_t j = gfx_pro_native_menus_get_jpeg_hdr();
        return (j <= PRO_FMT_JPEG_Q99_HDR_HIF) ? j : PRO_FMT_JPEG_STOCK;
    }
    if (gfx_pro_native_menus_get_val) {
        uint32_t j = gfx_pro_native_menus_get_val(PRO_FMT_MENU_ID_JPEG_HDR);
        return (j <= PRO_FMT_JPEG_Q99_HDR_HIF) ? j : PRO_FMT_JPEG_STOCK;
    }
    return PRO_FMT_JPEG_STOCK;
}

PRO_FMT_NO_NEON static uint32_t fmt_ee_validate_mirror(const uint8_t *ee, uint32_t size) {
    if (!ee || size < (PRO_FMT_EE_VUI_BASE + PRO_FMT_EE_VUI_BYTES)) {
        return 0u;
    }
    uint32_t b400 = fmt_read_le24(ee + PRO_FMT_EE_BR_BASE + 0u);
    uint32_t b200 = fmt_read_le24(ee + PRO_FMT_EE_BR_BASE + 3u);
    uint32_t b100 = fmt_read_le24(ee + PRO_FMT_EE_BR_BASE + 6u);
    uint32_t b50  = fmt_read_le24(ee + PRO_FMT_EE_BR_BASE + 9u);
    if (b50 < 20000u || b400 > 750000u) {
        return 0u;
    }
    if (b400 < b200 || b200 < b100 || b100 < b50) {
        return 0u;
    }
    for (uint32_t i = 0u; i < 9u; i++) {
        if (fmt_read_le16(ee + PRO_FMT_EE_VUI_BASE + i * 2u) > 32u) {
            return 0u;
        }
    }
    return 1u;
}

PRO_FMT_NO_NEON static uint32_t fmt_ee_is_stock_br(const uint8_t *ee) {
    uint32_t b400 = fmt_read_le24(ee + PRO_FMT_EE_BR_BASE + 0u);
    uint32_t b400_alt = fmt_read_le24(ee + PRO_FMT_EE_BR_BASE + 12u);
    return (b400 <= 450000u && b400_alt <= 450000u) ? 1u : 0u;
}

/* ============================================================================
 * Lifecycle & Config API
 * ========================================================================== */

PRO_FMT_NO_NEON void pro_format_hooks_init(void) {
    fmt_zero(&g_fmt_manual_cfg, (uint32_t)sizeof(g_fmt_manual_cfg));
    fmt_zero(&g_fmt_ee_bak, (uint32_t)sizeof(g_fmt_ee_bak));
    __atomic_store_n(&g_fmt_ee_lock, 0u, __ATOMIC_RELEASE);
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
    if (out_req_id) *out_req_id = PRO_FMT_IMX461_REQ_S4_CROP_BASE;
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

/* ============================================================================
 * 1. HW LSRAW Compact (~45 MB) & Fast (~56 MB) Post-Config Hook (0x02297B64)
 * ========================================================================== */

PRO_FMT_NO_NEON void gfx_pro_lsraw_post_cfg_hook(void *ctx,
                                                 uint32_t is_lossless,
                                                 ProFmtLsrawDesc *desc) {
    (void)ctx;
    (void)is_lossless;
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
 * 2. Video 500/600/720 Mbps 4K RC Cap Hook & RW SDRAM EEPROM Mirror Switcher
 * ========================================================================== */

PRO_FMT_NO_NEON uint32_t gfx_pro_vid_rc_cap_4k_hook(void) {
    __atomic_fetch_add(&g_fmt_telem.vid_rc_cap_calls, 1u, __ATOMIC_RELAXED);
    uint32_t tier = fmt_get_vid_bitrate_tier();
    if (tier >= PRO_FMT_VBR_COUNT) {
        return PRO_FMT_VID_RC_CAP_STOCK;
    }
    if (tier != PRO_FMT_VBR_STOCK) {
        __atomic_fetch_add(&g_fmt_telem.vid_rc_cap_overrides, 1u, __ATOMIC_RELAXED);
    }
    return k_fmt_rc_cap_4k[tier];
}

PRO_FMT_NO_NEON uint32_t pro_format_vid_ee_sync_mirror(uint8_t *eeprom_mirror,
                                                       uint32_t mirror_size) {
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_fmt_ee_lock, &expected, 1u,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        __atomic_fetch_add(&g_fmt_telem.vid_ee_apply_fail, 1u, __ATOMIC_RELAXED);
        return 0u;
    }

    if (!fmt_ee_validate_mirror(eeprom_mirror, mirror_size)) {
        __atomic_store_n(&g_fmt_ee_lock, 0u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_fmt_telem.vid_ee_apply_fail, 1u, __ATOMIC_RELAXED);
        return 0u;
    }

    uint32_t tier = fmt_get_vid_bitrate_tier();
    uint32_t vui = fmt_get_vid_vui_preset();

    /* One-time snapshot of exact original bytes before first write */
    if (!g_fmt_ee_bak.br_saved_valid) {
        if (fmt_ee_is_stock_br(eeprom_mirror)) {
            fmt_copy(g_fmt_ee_bak.orig_br, eeprom_mirror + PRO_FMT_EE_BR_BASE, PRO_FMT_EE_BR_BYTES);
        } else {
            fmt_copy(g_fmt_ee_bak.orig_br, k_fmt_stock_br_fallback, PRO_FMT_EE_BR_BYTES);
        }
        g_fmt_ee_bak.br_saved_valid = 1u;
        g_fmt_telem.vid_ee_br_saved = 1u;
    }
    if (!g_fmt_ee_bak.vui_saved_valid) {
        fmt_copy(g_fmt_ee_bak.orig_vui, eeprom_mirror + PRO_FMT_EE_VUI_BASE, PRO_FMT_EE_VUI_BYTES);
        g_fmt_ee_bak.vui_saved_valid = 1u;
        g_fmt_telem.vid_ee_vui_saved = 1u;
    }

    /* v11.2: NEVER overwrite stock 400/200/100/50 Mbps slots in 0x08E86..0x08E9D!
     * 500/600/720 Mbps are strictly separate native rows (0x20..0x22 under 0x40B)
     * injected live at 0x0233D678 (vid_bitrate_bps). If an older build left stale
     * non-stock values in 0x08E86..0x08E9D, restore exact stock bytes once. */
    if (!fmt_ee_is_stock_br(eeprom_mirror)) {
        fmt_copy(eeprom_mirror + PRO_FMT_EE_BR_BASE, g_fmt_ee_bak.orig_br, PRO_FMT_EE_BR_BYTES);
        fmt_dcache_clean_range(eeprom_mirror + PRO_FMT_EE_BR_BASE, PRO_FMT_EE_BR_BYTES);
    }

    /* Update all 3 H.265 VUI colorimetry groups (0x08EB3..0x08EC4) */
    if (vui == PRO_FMT_VUI_STOCK) {
        fmt_copy(eeprom_mirror + PRO_FMT_EE_VUI_BASE, g_fmt_ee_bak.orig_vui, PRO_FMT_EE_VUI_BYTES);
    } else {
        const uint16_t *t = k_fmt_vui_triplets[vui];
        for (uint32_t g = 0u; g < 3u; g++) {
            uint8_t *dst = eeprom_mirror + PRO_FMT_EE_VUI_BASE + g * 6u;
            fmt_write_le16(dst + 0u, t[0]);
            fmt_write_le16(dst + 2u, t[1]);
            fmt_write_le16(dst + 4u, t[2]);
        }
    }
    fmt_dcache_clean_range(eeprom_mirror + PRO_FMT_EE_VUI_BASE, PRO_FMT_EE_VUI_BYTES);

    g_fmt_telem.vid_ee_active_tier = tier;
    g_fmt_telem.vid_ee_active_vui  = vui;
    __atomic_store_n(&g_fmt_ee_lock, 0u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_fmt_telem.vid_ee_apply_ok, 1u, __ATOMIC_RELAXED);
    return 1u;
}

PRO_FMT_NO_NEON uint32_t pro_format_vid_ee_restore_mirror(uint8_t *eeprom_mirror,
                                                          uint32_t mirror_size) {
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_fmt_ee_lock, &expected, 1u,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        __atomic_fetch_add(&g_fmt_telem.vid_ee_apply_fail, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    if (!eeprom_mirror || mirror_size < (PRO_FMT_EE_VUI_BASE + PRO_FMT_EE_VUI_BYTES)) {
        __atomic_store_n(&g_fmt_ee_lock, 0u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_fmt_telem.vid_ee_apply_fail, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    if (g_fmt_ee_bak.br_saved_valid) {
        fmt_copy(eeprom_mirror + PRO_FMT_EE_BR_BASE, g_fmt_ee_bak.orig_br, PRO_FMT_EE_BR_BYTES);
        fmt_dcache_clean_range(eeprom_mirror + PRO_FMT_EE_BR_BASE, PRO_FMT_EE_BR_BYTES);
        g_fmt_telem.vid_ee_active_tier = PRO_FMT_VBR_STOCK;
    }
    if (g_fmt_ee_bak.vui_saved_valid) {
        fmt_copy(eeprom_mirror + PRO_FMT_EE_VUI_BASE, g_fmt_ee_bak.orig_vui, PRO_FMT_EE_VUI_BYTES);
        fmt_dcache_clean_range(eeprom_mirror + PRO_FMT_EE_VUI_BASE, PRO_FMT_EE_VUI_BYTES);
        g_fmt_telem.vid_ee_active_vui = PRO_FMT_VUI_STOCK;
    }
    __atomic_store_n(&g_fmt_ee_lock, 0u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_fmt_telem.vid_ee_restores, 1u, __ATOMIC_RELAXED);
    return 1u;
}

PRO_FMT_NO_NEON static uint8_t *fmt_read_live_ee_ptr(void) {
#if defined(__arm__)
    volatile uint32_t *slot = (volatile uint32_t *)(uintptr_t)PRO_FMT_EEPROM_PTR_ADDR;
    uint32_t raw = *slot;
    /* Guard against early-boot NULL/unaligned/out-of-SDRAM pointer */
    if (raw < 0x00100000u || raw > 0x3FF00000u || (raw & 3u) != 0u) {
        return (uint8_t *)0;
    }
    return (uint8_t *)(uintptr_t)raw;
#else
    return (uint8_t *)0;
#endif
}

PRO_FMT_NO_NEON uint32_t pro_format_vid_ee_sync(void) {
    uint8_t *ee = fmt_read_live_ee_ptr();
    if (!ee) {
        __atomic_fetch_add(&g_fmt_telem.vid_ee_apply_fail, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    return pro_format_vid_ee_sync_mirror(ee, PRO_FMT_EEPROM_MIRROR_SIZE);
}

PRO_FMT_NO_NEON uint32_t pro_format_vid_ee_restore(void) {
    uint8_t *ee = fmt_read_live_ee_ptr();
    if (!ee) {
        __atomic_fetch_add(&g_fmt_telem.vid_ee_apply_fail, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    return pro_format_vid_ee_restore_mirror(ee, PRO_FMT_EEPROM_MIRROR_SIZE);
}

/* ============================================================================
 * 3. Pro JPEG Q98/Q99 Copy-On-Write Hooks (0x0233C4E0 & 0x0233C7DC)
 * ========================================================================== */

PRO_FMT_NO_NEON static uint32_t fmt_is_cow_param_ptr(const ProFmtJpegRcParam20 *p) {
    uintptr_t addr = (uintptr_t)p;
    uintptr_t base = (uintptr_t)&g_fmt_jpeg_cow[0];
    uintptr_t end  = (uintptr_t)&g_fmt_jpeg_cow[PRO_FMT_JPEG_COW_SLOTS];
    return (addr >= base && addr < end) ? 1u : 0u;
}

PRO_FMT_NO_NEON uint32_t gfx_pro_jpeg_rc_cow_hook(uint32_t width,
                                                  uint32_t height,
                                                  ProFmtJpegRcParam20 **out_param) {
    __atomic_fetch_add(&g_fmt_telem.jpeg_param_calls, 1u, __ATOMIC_RELAXED);

    if (!out_param || !*out_param) {
        return 0u;
    }

    uint32_t mode = fmt_get_jpeg_hdr_mode();
    uint32_t q_init = 0u;
    if (mode == PRO_FMT_JPEG_ULTRA_Q98) {
        q_init = PRO_FMT_JPEG_Q98_INIT;
    } else if (mode == PRO_FMT_JPEG_MAX_Q99 || mode == PRO_FMT_JPEG_Q99_HDR_HIF) {
        q_init = PRO_FMT_JPEG_Q99_INIT;
    } else {
        /* STOCK / ULTRA_HDR / HLG_HIF: leave stock global ptr untouched */
        return 0u;
    }

    /* Leave thumbnails and live-view previews completely untouched */
    if (width < PRO_FMT_JPEG_MIN_STILL_W || height < PRO_FMT_JPEG_MIN_STILL_H) {
        return 0u;
    }

    /* NEVER mutate global 0x03ADFD7C in place! Copy into a 4-slot CoW ring. */
    uint32_t slot = __atomic_fetch_add(&g_fmt_jpeg_cow_idx, 1u, __ATOMIC_RELAXED) &
                    (PRO_FMT_JPEG_COW_SLOTS - 1u);
    ProFmtJpegRcParam20 *cow = &g_fmt_jpeg_cow[slot];
    *cow = **out_param;
    cow->q_init      = q_init;
    cow->limit_bytes = PRO_FMT_JPEG_ULTRA_LIMIT_BYTES;
    if (cow->cur_limit > 0u && cow->cur_limit < PRO_FMT_JPEG_ULTRA_LIMIT_BYTES) {
        cow->cur_limit = PRO_FMT_JPEG_ULTRA_LIMIT_BYTES;
    }
    if (cow->cur_limit > PRO_FMT_JPEG_ULTRA_LIMIT_BYTES) {
        cow->cur_limit = PRO_FMT_JPEG_ULTRA_LIMIT_BYTES;
    }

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
    /* Only clamp when *param is one of our CoW entries — prevents stock `lsl #1`
     * from turning 35 MiB into 70 MiB on a 40 MiB SDRAM buffer! */
    if (param && fmt_is_cow_param_ptr(param)) {
        uint32_t cap = stock_limit_bytes;
        if (cap == 0u || cap > PRO_FMT_JPEG_ULTRA_LIMIT_BYTES) {
            cap = PRO_FMT_JPEG_ULTRA_LIMIT_BYTES;
        }
        __atomic_fetch_add(&g_fmt_telem.jpeg_hard_cap_clamps, 1u, __ATOMIC_RELAXED);
        return cap;
    }

    __atomic_fetch_add(&g_fmt_telem.jpeg_hard_cap_passthrough, 1u, __ATOMIC_RELAXED);
    return stock_limit_bytes << 1;
}

/* ============================================================================
 * 4. v11 Movie Bitrate (500/600/720M), Open Gate 4:3, & High-FPS Hooks
 *    (100% Fail-Open in stock mode; ZERO EEPROM bitrate mutation needed!)
 * ========================================================================== */

PRO_FMT_NO_NEON uint32_t gfx_pro_vid_bitrate_bps_hook(uint32_t stock_kibps, uint32_t is_hs) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.vid_bps_calls, 1u, __ATOMIC_RELAXED);

    uint32_t tier = fmt_get_vid_bitrate_tier();
    if (tier == PRO_FMT_VBR_STOCK || tier >= PRO_FMT_VBR_COUNT) {
        return stock_kibps << 10;
    }

    uint32_t bps = k_fmt_vid_bps[tier];
    /* In stock HS mode (is_hs == 1), never reduce below stock scaled bps */
    if (is_hs != 0u) {
        uint32_t stock_bps = stock_kibps << 10;
        if (stock_bps > bps) {
            bps = stock_bps;
        }
    }
    __atomic_fetch_add(&ext->telem.vid_bps_overrides, 1u, __ATOMIC_RELAXED);
    return bps;
}

PRO_FMT_NO_NEON uint32_t gfx_pro_vid_rc_cap_fhd_hook(void) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.vid_rc_cap_fhd_calls, 1u, __ATOMIC_RELAXED);

    uint32_t tier = fmt_get_vid_bitrate_tier();
    if (tier == PRO_FMT_VBR_STOCK || tier >= PRO_FMT_VBR_COUNT) {
        return PRO_FMT_VID_RC_CAP_FHD_STOCK;
    }
    __atomic_fetch_add(&ext->telem.vid_rc_cap_fhd_overrides, 1u, __ATOMIC_RELAXED);
    return k_fmt_rc_cap_fhd[tier];
}

PRO_FMT_NO_NEON void gfx_pro_mov_mode_post_cfg_hook(void *enc_cfg, const uint8_t *row64) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.mov_post_cfg_calls, 1u, __ATOMIC_RELAXED);

    if (!enc_cfg || !row64) {
        return;
    }

    uint8_t *cfg = (uint8_t *)enc_cfg;
    uint8_t res = row64[1];

    if (res == 8u) {
        uint32_t og = fmt_get_open_gate_mode();
        if (og == PRO_FMT_OG_4K_3840x2880) {
            fmt_write_le16(cfg + 0xA94u, 3840u);
            fmt_write_le16(cfg + 0xA96u, 2880u);
            if (fmt_read_le16(cfg + 0xA98u) > 3000u) {
                fmt_write_le16(cfg + 0xA98u, 2997u);
            }
            __atomic_fetch_add(&ext->telem.mov_post_cfg_overrides, 1u, __ATOMIC_RELAXED);
        } else if (og == PRO_FMT_OG_29K_2880x2160) {
            fmt_write_le16(cfg + 0xA94u, 2880u);
            fmt_write_le16(cfg + 0xA96u, 2160u);
            if (fmt_read_le16(cfg + 0xA98u) > 3000u) {
                fmt_write_le16(cfg + 0xA98u, 2997u);
            }
            __atomic_fetch_add(&ext->telem.mov_post_cfg_overrides, 1u, __ATOMIC_RELAXED);
        } else if (og == PRO_FMT_OG_4K_CROP_1TO1) {
            /* Fail-closed on >30p (IMX461 S4 2208-line ceiling is 41.16 fps!) */
            if (fmt_read_le16(cfg + 0xA98u) <= PRO_FMT_IMX461_CROP4K_MAX_FPS_X100) {
                fmt_write_le16(cfg + 0xA94u, 3840u);
                fmt_write_le16(cfg + 0xA96u, 2160u);
                __atomic_fetch_add(&ext->telem.mov_post_cfg_overrides, 1u, __ATOMIC_RELAXED);
            }
        }
    } else if (res == 7u) {
        uint32_t hf = fmt_get_high_fps_mode();
        if (hf == PRO_FMT_HFPS_1080P75) {
            fmt_write_le16(cfg + 0xA94u, 1920u);
            fmt_write_le16(cfg + 0xA96u, 1080u);
            fmt_write_le16(cfg + 0xA98u, 7500u);
            __atomic_fetch_add(&ext->telem.mov_post_cfg_overrides, 1u, __ATOMIC_RELAXED);
        } else if (hf == PRO_FMT_HFPS_720P120) {
            fmt_write_le16(cfg + 0xA94u, 1280u);
            fmt_write_le16(cfg + 0xA96u, 720u);
            fmt_write_le16(cfg + 0xA98u, 12000u);
            __atomic_fetch_add(&ext->telem.mov_post_cfg_overrides, 1u, __ATOMIC_RELAXED);
        }
    }
}

PRO_FMT_NO_NEON const uint8_t *gfx_pro_mov_row_lookup_hook(const uint8_t *stock_row64) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.mov_row_calls, 1u, __ATOMIC_RELAXED);

    if (!stock_row64) {
        return stock_row64;
    }

    uint32_t tier = fmt_get_vid_bitrate_tier();
    uint32_t og   = fmt_get_open_gate_mode();
    uint32_t hf   = fmt_get_high_fps_mode();
    uint8_t  res  = stock_row64[1];

    uint32_t need_br = (tier != PRO_FMT_VBR_STOCK && tier < PRO_FMT_VBR_COUNT) ? 1u : 0u;
    uint32_t need_og = (res == 8u && og != PRO_FMT_OG_OFF) ? 1u : 0u;
    if (need_og && og == PRO_FMT_OG_4K_CROP_1TO1 &&
        fmt_read_le16(stock_row64 + 0x06u) > PRO_FMT_IMX461_CROP4K_MAX_FPS_X100) {
        need_og = 0u; /* Fail-closed on >30p for 1:1 4K crop */
    }
    uint32_t need_hf = (res == 7u && hf != PRO_FMT_HFPS_OFF) ? 1u : 0u;

    if (!need_br && !need_og && !need_hf) {
        return stock_row64;
    }

    uint32_t slot = __atomic_fetch_add(&ext->cow_row_idx, 1u, __ATOMIC_RELAXED)
                  & (PRO_FMT_MOV_ROW_COW_SLOTS - 1u);
    uint8_t *dst = ext->cow_rows[slot].raw;
    fmt_copy(dst, stock_row64, 64u);

    if (need_br || (need_og && og != PRO_FMT_OG_4K_CROP_1TO1)) {
        /* Raise HEVC general_level_idc to Level 6.1 (183) for 500-720M & 4K 4:3 OG */
        uint32_t cur_lvl = fmt_read_le32(dst + 0x3Cu);
        if (cur_lvl < 183u) {
            fmt_write_le32(dst + 0x3Cu, 183u);
        }
    }
    if (need_og && og == PRO_FMT_OG_4K_CROP_1TO1) {
        uint32_t cur_lvl = fmt_read_le32(dst + 0x3Cu);
        if (cur_lvl < 153u) {
            fmt_write_le32(dst + 0x3Cu, 153u); /* HEVC Level 5.1 for 4K <=30p */
        }
    } else if (need_og) {
        /* Clamp >30p timescale/fps to 29.97p (Slot 8 30.22p sensor ceiling) */
        if (fmt_read_le16(dst + 0x06u) > 3000u) {
            fmt_write_le16(dst + 0x06u, 2997u);
            fmt_write_le32(dst + 0x28u, 30000u);
            fmt_write_le32(dst + 0x30u, 1001u);
            fmt_write_le32(dst + 0x34u, 30u);
            fmt_write_le32(dst + 0x38u, 48048u);
        }
    }
    if (need_hf) {
        uint32_t fps_int = (hf == PRO_FMT_HFPS_1080P75) ? 75u : 120u;
        fmt_write_le16(dst + 0x06u, (uint16_t)(fps_int * 100u));
        fmt_write_le32(dst + 0x28u, fps_int * 1000u);
        fmt_write_le32(dst + 0x30u, 1000u);
        fmt_write_le32(dst + 0x34u, fps_int);
        fmt_write_le32(dst + 0x38u, 48000u);
        uint32_t cur_lvl = fmt_read_le32(dst + 0x3Cu);
        if (cur_lvl < 156u) {
            fmt_write_le32(dst + 0x3Cu, 156u); /* HEVC Level 5.2 */
        }
    }

    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_fetch_add(&ext->telem.mov_row_overrides, 1u, __ATOMIC_RELAXED);
    return dst;
}

PRO_FMT_NO_NEON void gfx_pro_mov_mve_fps_hook(uint32_t res_code,
                                              volatile uint32_t *mve_fps_q16) {
    ProFmtMovieExtState *ext = FMT_MOV_EXT;
    __atomic_fetch_add(&ext->telem.mov_mve_fps_calls, 1u, __ATOMIC_RELAXED);

    if (!mve_fps_q16) {
        return;
    }

    if (res_code == 7u) {
        uint32_t hf = fmt_get_high_fps_mode();
        if (hf == PRO_FMT_HFPS_1080P75) {
            *mve_fps_q16 = (75u << 16);
            __atomic_fetch_add(&ext->telem.mov_mve_fps_overrides, 1u, __ATOMIC_RELAXED);
        } else if (hf == PRO_FMT_HFPS_720P120) {
            *mve_fps_q16 = (120u << 16);
            __atomic_fetch_add(&ext->telem.mov_mve_fps_overrides, 1u, __ATOMIC_RELAXED);
        }
    } else if (res_code == 8u) {
        uint32_t og = fmt_get_open_gate_mode();
        if (og != PRO_FMT_OG_OFF && og != PRO_FMT_OG_4K_CROP_1TO1 && *mve_fps_q16 > (30u << 16)) {
            *mve_fps_q16 = 0x001DF851u; /* 29.97p Q16.16 */
            __atomic_fetch_add(&ext->telem.mov_mve_fps_overrides, 1u, __ATOMIC_RELAXED);
        }
    }
}

PRO_FMT_NO_NEON uint32_t gfx_pro_mov_wh_hook(uint32_t is_height,
                                             uint32_t res_code,
                                             uint32_t aspect_code,
                                             uint32_t *out_dim) {
    (void)aspect_code;
    if (!out_dim) {
        return 0u;
    }
    if (res_code == 8u) {
        uint32_t og = fmt_get_open_gate_mode();
        if (og == PRO_FMT_OG_4K_3840x2880) {
            *out_dim = is_height ? 2880u : 3840u;
            __atomic_fetch_add(&FMT_MOV_EXT->telem.mov_wh_overrides, 1u, __ATOMIC_RELAXED);
            return 1u;
        }
        if (og == PRO_FMT_OG_29K_2880x2160) {
            *out_dim = is_height ? 2160u : 2880u;
            __atomic_fetch_add(&FMT_MOV_EXT->telem.mov_wh_overrides, 1u, __ATOMIC_RELAXED);
            return 1u;
        }
        if (og == PRO_FMT_OG_4K_CROP_1TO1) {
            *out_dim = is_height ? 2160u : 3840u;
            __atomic_fetch_add(&FMT_MOV_EXT->telem.mov_wh_overrides, 1u, __ATOMIC_RELAXED);
            return 1u;
        }
    } else if (res_code == 7u) {
        uint32_t hf = fmt_get_high_fps_mode();
        if (hf == PRO_FMT_HFPS_720P120) {
            *out_dim = is_height ? 720u : 1280u;
            __atomic_fetch_add(&FMT_MOV_EXT->telem.mov_wh_overrides, 1u, __ATOMIC_RELAXED);
            return 1u;
        }
    }
    return 0u;
}

PRO_FMT_NO_NEON void gfx_pro_imx461_mode_set_hook(uint8_t *sensor_req) {
    if (!sensor_req) {
        return;
    }
    uint8_t req_id = sensor_req[9];
    /* Native 12-bit still readout (S2, req_id 41..60, 115 ms / 8.70 fps):
     * only remap verified still S0 (1..20) and S1 (21..40); fail-closed otherwise. */
    if (fmt_get_lsraw_mode() == PRO_FMT_LSRAW_MODE_FAST_12B) {
        if (req_id >= PRO_FMT_IMX461_REQ_S0_MIN && req_id <= PRO_FMT_IMX461_REQ_S0_MAX) {
            sensor_req[9] = (uint8_t)(req_id + 40u);
            __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
            return;
        }
        if (req_id >= PRO_FMT_IMX461_REQ_S1_MIN && req_id <= PRO_FMT_IMX461_REQ_S1_MAX) {
            sensor_req[9] = (uint8_t)(req_id + 20u);
            __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
            return;
        }
    }
    if (req_id >= PRO_FMT_IMX461_REQ_4K_MIN && req_id <= PRO_FMT_IMX461_REQ_4K_MAX) {
        uint32_t og = fmt_get_open_gate_mode();
        if (og == PRO_FMT_OG_4K_3840x2880 || og == PRO_FMT_OG_29K_2880x2160) {
            sensor_req[9] = PRO_FMT_IMX461_REQ_SLOT8_OG30;
            __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
        } else if (og == PRO_FMT_OG_4K_CROP_1TO1) {
            /* Fail-closed until SPI4 V_SIZE=2208 patch for S4 is armed! */
            if (__atomic_load_n(&FMT_MOV_EXT->cfg.crop4k_s4_armed, __ATOMIC_ACQUIRE) != 0u) {
                sensor_req[9] = PRO_FMT_IMX461_REQ_S4_CROP_BASE;
                __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
            }
        }
    } else if (req_id >= PRO_FMT_IMX461_REQ_FHD60_MIN && req_id <= PRO_FMT_IMX461_REQ_FHD60_MAX) {
        uint32_t hf = fmt_get_high_fps_mode();
        if (hf == PRO_FMT_HFPS_1080P75) {
            sensor_req[9] = PRO_FMT_IMX461_REQ_SLOT16_85P;
            __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
        } else if (hf == PRO_FMT_HFPS_720P120) {
            sensor_req[9] = PRO_FMT_IMX461_REQ_SLOT18_140P;
            __atomic_fetch_add(&FMT_MOV_EXT->telem.imx461_slot_remaps, 1u, __ATOMIC_RELAXED);
        }
    }
}

/* ============================================================================
 * ARMv7 Naked Trampolines (8-byte SP aligned, VFPv4-D16 safe, thread-safe)
 * ========================================================================== */

#if defined(__arm__)

__attribute__((naked))
void gfx_pro_tramp_lsraw_cfg(void) {
    __asm__ volatile(
        /* Entry: r0=ctx, r1=is_lossless, r2=roi, r3=cfg, [sp+0]=out */
        "ldr   r12, [sp, #0]\n"
        "push  {r4, r5, r6, lr}\n"          /* 16 B -> 8 B SP aligned */
        "mov   r4, r12\n"                   /* r4 = out */
        "mov   r5, r0\n"                    /* r5 = ctx */
        "mov   r6, r1\n"                    /* r6 = is_lossless */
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
        "bl    gfx_pro_vid_rc_cap_4k_hook\n"
        "mov   r2, r0\n"
        "pop   {r0, r1, r3, r4, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x0233B614\n"                /* skip stock movt r2 -> str r2, [r3, #0x18] */
    );
}

__attribute__((naked))
void gfx_pro_tramp_jpeg_rc_param_get(void) {
    __asm__ volatile(
        /* Entry @ 0x0233C4E0 (replaces bl 0x042F4DE8):
         * r0=0, r1=uxth(w), r2=uxth(h), r3=0, [sp+0..+16]=5 stack args,
         * [sp+8]=ProFmtJpegRcParam20 **out_param */
        "push  {r4, r5, r6, r7, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "mov   r4, r1\n"                    /* r4 = width */
        "mov   r5, r2\n"                    /* r5 = height */
        "ldr   r6, [sp, #32]\n"             /* r6 = caller [sp+8] = out_param */
        "sub   sp, sp, #24\n"               /* 24 B -> 8 B SP aligned, copy 5 args */
        "ldr   r12, [sp, #48]\n"
        "str   r12, [sp, #0]\n"
        "ldr   r12, [sp, #52]\n"
        "str   r12, [sp, #4]\n"
        "ldr   r12, [sp, #56]\n"
        "str   r12, [sp, #8]\n"
        "ldr   r12, [sp, #60]\n"
        "str   r12, [sp, #12]\n"
        "ldr   r12, [sp, #64]\n"
        "str   r12, [sp, #16]\n"
        "ldr   r12, 2f\n"                   /* FAR jump (>32 MiB) to 0x042F4DE8 */
        "blx   r12\n"
        "add   sp, sp, #24\n"
        "mov   r0, r4\n"
        "mov   r1, r5\n"
        "mov   r2, r6\n"
        "bl    gfx_pro_jpeg_rc_cow_hook\n"
        "pop   {r4, r5, r6, r7, r12, pc}\n"
        "2:\n"
        ".word 0x042F4DE8\n"
    );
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
        "bl    gfx_pro_vid_rc_cap_fhd_hook\n"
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

__attribute__((naked))
void gfx_pro_tramp_mov_row_lookup(void) {
    __asm__ volatile(
        /* Entry @ 0x0233D78C (replaces pop {r4, r5, r11, pc} at exit of 0x0233D6F0):
         * r0=stock_row64*, SP 8-byte aligned (16 B prologue frame), lr dead */
        "bl    gfx_pro_mov_row_lookup_hook\n"
        "pop   {r4, r5, r11, pc}\n"
    );
}

__attribute__((naked))
void gfx_pro_tramp_mov_mve_fps(void) {
    __asm__ volatile(
        /* Entry @ 0x0233B438 (replaces add r3, r4, #49152):
         * r4=mov_ctx, r2=[r4+0x7670] (live!), r3 dead */
        "push  {r0, r1, r2, r4, r12, lr}\n" /* 24 B -> 8 B SP aligned */
        "add   r0, r4, #49152\n"
        "ldrb  r0, [r0, #0x8c0]\n"
        "movw  r1, #0x482c\n"               /* 0x02A44824 + 0x08 */
        "movt  r1, #0x02a4\n"
        "bl    gfx_pro_mov_mve_fps_hook\n"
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
        }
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

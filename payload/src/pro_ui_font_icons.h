/*
 * GFX100S 2.13 Native UI Typography, Custom 4-Bit AA DRIVE Icons & Orthogonal Theme Hooks
 *
 * Strictly disjoint, freestanding ARMv7 C module (no VFP/NEON, 0 D16..D31 leaks, <256 B stack).
 * Provides:
 *   1. 2-Hook Stock-Proportional Latin Font Engine (`0x03fcbd94` + `0x03fcbdfc`):
 *      - Pro strings inside `0x00860000..0x0089FFFF` render verbatim in stock proportional
 *        `FONT_LATIN.FDL` (`0x0020..0x007E`), while all stock strings retain exact PUA
 *        tabular-monospace mapping (`0xE120..0xE17E`).
 *      - Coordinates across the stock UTF-16 scratch ring (`0x03a2d9a8`, stride 130 B, offset +2)
 *        via `g_pro_ring_prop_mask`.
 *   2. Custom 4-Bit Anti-Aliased Monochrome Icon Engine (`0xFF001000..0xFF001010`):
 *      - 4 drop-in leaf accessors (`0x03fd1990`, `0x03fd19ec`, `0x03fd1a48`, `0x03fd1aa4`) +
 *        direct ABGR8888 rasterizer hook (`0x03fd0924`) reading live FG RGBA from
 *        `OsdDrawReq[0x46..0x49]` and rasterizing into `0x05608000` (clamped <= 128x128).
 *      - Automatically inherits stock Unselected White, Selected Inverted Black-on-White,
 *        and Starlight Crimson Red colorways with zero duplicate color bitmaps.
 *   3. Orthogonal Native Theme Hooks:
 *      - `GLASS EFFECT` (`0x0126946c`): frosted smoked-glass menu alpha with highlight-bar
 *        protection for BOTH stock silver bars AND Starlight crimson bars.
 *      - `STARLIGHT MODE` (`0x03c3199c` + `0x03c318c4`): runtime-toggleable Theme 3
 *        (`0x04020f0c`) darkroom red-night palette across all menus.
 */

#ifndef GFX100S_PRO_UI_FONT_ICONS_H
#define GFX100S_PRO_UI_FONT_ICONS_H

#include "pro_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Stock GFX100S 2.13 Hook Addresses & Constants
 * ============================================================================ */

#define PRO_UI_ARENA_START          0x00860000u
#define PRO_UI_ARENA_END            0x008A0000u /* exclusive */
/* Real-silicon locked A/B live-reload slots (#401/#402/#406): native RWX, 0-byte clean */
#define PRO_UI_SLOT_A_START         0x00E80000u
#define PRO_UI_SLOT_A_END           0x00F20000u /* exclusive (640 KiB, symmetric cap 512 KiB) */
#define PRO_UI_SLOT_B_START         0x00F80000u
#define PRO_UI_SLOT_B_END           0x01000000u /* exclusive (512 KiB) */

/* Stock font conversion hooks & scratch ring */
#define GFX_HOOK_ASCII_TO_U16_ADDR  0x03FCBD94u
#define GFX_HOOK_U16_COPY_ADDR      0x03FCBDFCu
#define GFX_HOOK_MEASURE_TEXT_ADDR  0x03FD1B00u /* u32(msg_or_ptr, u16 out_wh[2]) */
#define GFX_MEASURE_TEXT_RESUME_ADDR 0x03FD1B08u
#define GFX_UI_SCRATCH_RING_BASE    0x03A2D9A8u
#define GFX_UI_SCRATCH_RING_STRIDE  130u        /* 65 x u16 (64 chars + NUL) */
#define GFX_UI_SCRATCH_RING_OFF     2u          /* slot payload starts at +2 */
#define GFX_UI_SCRATCH_RING_SLOTS   16u
#define GFX_UI_ASCII_MAX_LEN        64u
#define GFX_UI_U16_MAX_LEN          512u
#define GFX_UI_PUA_OFFSET           7936u       /* 0x1F00: (u16)(ch - 7936) => 0xE100..0xE1FF */

/* Stock icon lookup range checks & leaf getters */
#define GFX_ICON_RANGE_PATCH_1_ADDR 0x03FCCBDCu /* movw r3, #0x0f84 -> #0x101f */
#define GFX_ICON_RANGE_PATCH_2_ADDR 0x03FCCC64u /* movw r3, #0x0f84 -> #0x101f */
#define GFX_ICON_RANGE_PATCH_INSN   0xE301301Fu /* movw r3, #0x101f */
#define GFX_HOOK_ICON_WIDTH_ADDR    0x03FD1990u
#define GFX_HOOK_ICON_HEIGHT_ADDR   0x03FD19ECu
#define GFX_HOOK_ICON_KIND_ADDR     0x03FD1A48u
#define GFX_HOOK_ICON_DESC_ADDR     0x03FD1AA4u
#define GFX_HOOK_ICON_RASTER_ADDR   0x03FD0924u
#define GFX_ICON_RASTER_RESUME_ADDR 0x03FD092Cu
#define GFX_STOCK_ICON_TABLE_ADDR   0x001E9440u
#define GFX_STOCK_ICON_EXTRA_ADDR   0x0079FCDCu
#define GFX_STOCK_ICON_MAX_STD_IDX  0x0F83u
#define GFX_STOCK_ICON_EXTRA_IDX    0x0F84u
#define GFX_FDL_SCRATCH_ABGR_ADDR   0x05608000u

/* Stock OsdDrawReq field offsets (verified from 0x03fccd60..0x03fd0954) */
#define GFX_OSD_REQ_OFF_RES_ID      0x08u       /* u32 */
#define GFX_OSD_REQ_OFF_DATA_PTR    0x0Cu       /* void * */
#define GFX_OSD_REQ_OFF_WIDTH       0x26u       /* u16 (offset 38) */
#define GFX_OSD_REQ_OFF_HEIGHT      0x28u       /* u16 (offset 40) */
#define GFX_OSD_REQ_OFF_FG_R        0x46u       /* u8 (from 0x03a2f318 + 0x17) */
#define GFX_OSD_REQ_OFF_FG_G        0x47u       /* u8 (from 0x03a2f318 + 0x16) */
#define GFX_OSD_REQ_OFF_FG_B        0x48u       /* u8 (from 0x03a2f318 + 0x15) */
#define GFX_OSD_REQ_OFF_FG_A        0x49u       /* u8 (from 0x03a2f318 + 0x14) */

/* Orthogonal native theme hooks */
#define GFX_HOOK_LCDC1_GLASS_ADDR   0x0126946Cu /* BL site calling 0x0005af90 */
#define GFX_HOOK_THEME_PAL_ADDR     0x03C3199Cu /* u32(u32 color_idx, u32 chan_idx) */
#define GFX_HOOK_THEME_MENU_ADDR    0x03C318C4u /* u32(void) menu theme allow */
#define GFX_STOCK_THEME1_PAL_ADDR   0x04020C94u /* 79 x 4 B [R, G, B, A_pct] */
#define GFX_STOCK_THEME3_PAL_ADDR   0x04020F0Cu /* 79 x 4 B Red Night Theme 3 */
#define GFX_STOCK_THEME_PAL_ENTRIES 79u

/* ============================================================================
 * 2. Custom Monochrome AA Icon IDs (0xFF000CD9..0xFF000CEE — 22 unused stock slots)
 *    - 0xFF000CD9..0xFF000CE9 (17): 36x36 DRIVE / LIVE ND / LIVE GND / PIXEL SHIFT
 *    - 0xFF000CEA..0xFF000CEE ( 5): 150x42 Film Sim Pro & DR800 right-rail badges
 * ============================================================================ */

#define PRO_ICON_ID_BASE            0xFF000CD9u
#define PRO_ICON_DRIVE_COUNT        17u
#define PRO_ICON_BADGE_COUNT        5u
#define PRO_ICON_COUNT              (PRO_ICON_DRIVE_COUNT + PRO_ICON_BADGE_COUNT)
#define PRO_ICON_ID_MAX             (PRO_ICON_ID_BASE + PRO_ICON_COUNT - 1u)
#define PRO_ICON_ID_RANGE_MAX       0xFF000CEFu
#define PRO_ICON_DEFAULT_DIM        36u
#define PRO_ICON_BADGE_W            150u
#define PRO_ICON_BADGE_H            42u
#define PRO_ICON_MAX_DIM            128u
#define PRO_ICON_MAX_W              160u
#define PRO_ICON_DESC_MAGIC         0x4F434950u /* 'PICO' */

enum {
    /* DRIVE main column icons (36x36) */
    PRO_ICON_DRIVE_ND    = PRO_ICON_ID_BASE + 0u,  /* Optical filter frame + diagonal shade + bold ND */
    PRO_ICON_DRIVE_GND   = PRO_ICON_ID_BASE + 1u,  /* Optical filter frame + top-to-bottom fade + bold GND */

    /* LIVE ND child column icons (7, 36x36) */
    PRO_ICON_ND_OFF      = PRO_ICON_ID_BASE + 2u,  /* ND filter frame + OFF */
    PRO_ICON_ND_2        = PRO_ICON_ID_BASE + 3u,  /* ND2 (1 EV) */
    PRO_ICON_ND_4        = PRO_ICON_ID_BASE + 4u,  /* ND4 (2 EV) */
    PRO_ICON_ND_8        = PRO_ICON_ID_BASE + 5u,  /* ND8 (3 EV) */
    PRO_ICON_ND_16       = PRO_ICON_ID_BASE + 6u,  /* ND16 (4 EV) */
    PRO_ICON_ND_64       = PRO_ICON_ID_BASE + 7u,  /* ND32 (5 EV; enum kept ABI-stable) */
    PRO_ICON_ND_128      = PRO_ICON_ID_BASE + 8u,  /* ND64 (6 EV; enum kept ABI-stable) */

    /* LIVE GND child column icons (6, 36x36) */
    PRO_ICON_GND_OFF     = PRO_ICON_ID_BASE + 9u,  /* GND filter frame + OFF */
    PRO_ICON_GND_2S      = PRO_ICON_ID_BASE + 10u, /* GND2 Soft (smooth fade + 2 + S badge) */
    PRO_ICON_GND_4S      = PRO_ICON_ID_BASE + 11u, /* GND4 Soft (smooth fade + 4 + S badge) */
    PRO_ICON_GND_8S      = PRO_ICON_ID_BASE + 12u, /* GND8 Soft (smooth fade + 8 + S badge) */
    PRO_ICON_GND_4H      = PRO_ICON_ID_BASE + 13u, /* GND4 Hard (crisp horizon bar + 4 + H badge) */
    PRO_ICON_GND_8H      = PRO_ICON_ID_BASE + 14u, /* GND8 Hard (crisp horizon bar + 8 + H badge) */

    /* Pro PIXEL SHIFT child column icons (2, 36x36) */
    PRO_ICON_PS4         = PRO_ICON_ID_BASE + 15u, /* 2x2 shifted pixel grid + PS4 */
    PRO_ICON_PS_BKT      = PRO_ICON_ID_BASE + 16u, /* 2x2 shifted pixel grid + PS+B */

    /* Film Sim Pro & DR800 right-rail badges (5, 150x42 — match stock 0xFF000A5E..0xA6B) */
    PRO_ICON_FS_REALA    = PRO_ICON_ID_BASE + 17u, /* 0xFF000CEA: OPEN REAL */
    PRO_ICON_FS_FORTE    = PRO_ICON_ID_BASE + 18u, /* 0xFF000CEB: CHROMA PRO */
    PRO_ICON_FS_NOSTP    = PRO_ICON_ID_BASE + 19u, /* 0xFF000CEC: WARM NEG+ */
    PRO_ICON_FS_CUBE     = PRO_ICON_ID_BASE + 20u, /* 0xFF000CED: USER .CUBE LUT */
    PRO_ICON_DR800       = PRO_ICON_ID_BASE + 21u  /* 0xFF000CEE: DR800 */
};

/* Descriptor returned by gfx_pro_hook_icon_desc() for custom icon IDs */
typedef struct {
    u32 magic;
    u32 icon_id;
} ProIconDesc;

/* Orthogonal runtime theme state (zero BKUP/NAND writes — RAM/session state) */
typedef struct {
    u8 glass_enabled;     /* 0=Opaque Stock, 1=Frosted Glass Menu Overlay */
    u8 starlight_enabled; /* 0=Stock Theme,  1=Theme 3 Red Night (0x04020F0C) */
    u8 glass_panel_alpha; /* Default 164 (~64% opacity smoked glass) */
    u8 glass_edge_alpha;  /* Default 194 (~76% opacity hairlines/borders) */
} ProUiThemeState;

/* ============================================================================
 * 3. Shared State & Public API
 * ============================================================================ */

extern volatile u32 g_pro_ring_prop_mask;
extern ProUiThemeState g_pro_ui_theme;

/* --- 2-Hook Stock-Proportional Font Engine --- */
u32 gfx_pro_hook_ascii_to_u16(const char *src, u16 *dst);
u32 gfx_pro_hook_u16_copy(const u16 *src, u16 *dst);

/* --- Custom 4-Bit AA Monochrome Icon Engine --- */
u32         gfx_pro_hook_measure_text(const char *msg_or_ptr, u16 out_wh[2]);
void        gfx_pro_tramp_measure_text(void);
u32         gfx_pro_hook_icon_width(u32 icon_id);
u32         gfx_pro_hook_icon_height(u32 icon_id);
u32         gfx_pro_hook_icon_kind(u32 icon_id);
const void *gfx_pro_hook_icon_desc(u32 icon_id);

/*
 * Pure rasterizer: renders custom icon_id into XP4 ABGR8888 straight-alpha buffer `dst`
 * (`byte0=A, byte1=B, byte2=G, byte3=R`) with live foreground color `(fg_r, fg_g, fg_b, fg_a)`.
 * Dimensions are clamped to `1..PRO_ICON_MAX_DIM` (128). Returns 1 if rendered, 0 if invalid.
 */
u32 gfx_pro_raster_icon_abgr(u32 icon_id, u32 *dst, u32 w, u32 h,
                             u8 fg_r, u8 fg_g, u8 fg_b, u8 fg_a);

/*
 * Direct C handler for `0x03fd0924`: inspects `OsdDrawReq *req`; if it targets a custom
 * `0xFF001000..0xFF001010` icon, rasterizes it into `scratch_abgr_buf` (`0x05608000` on HW)
 * using live FG RGBA from `[req+0x46..0x49]` and returns `scratch_abgr_buf`.
 * Otherwise returns `*(void**)(req + 0x0C)` untouched.
 */
void *gfx_pro_custom_icon_raster(const void *osd_draw_req, void *scratch_abgr_buf);

/* --- Orthogonal Native Theme Hooks (GLASS EFFECT & STARLIGHT MODE) --- */
void gfx_pro_ui_theme_init(void);
void gfx_pro_ui_set_glass(u8 enabled);
void gfx_pro_ui_set_starlight(u8 enabled);
u8   gfx_pro_ui_get_glass(void);
u8   gfx_pro_ui_get_starlight(void);

/* Pure testable Glass Effect pixel pass (protects stock silver AND Starlight crimson bars) */
u32 gfx_pro_lcdc1_glass_apply(u32 *fb, u32 w, u32 h, u32 stride_px,
                              u32 menu_open, u32 glass_enabled, u32 starlight_enabled);
/* Returns 1 and writes inclusive [y0..y1] row span modified by last glass_apply call (0 if none) */
u32 gfx_pro_lcdc1_glass_last_span(u32 *out_y0, u32 *out_y1);

/* Starlight Mode hooks (`0x03c3199c` palette lookup & `0x03c318c4` menu allow) */
u32 gfx_pro_hook_theme_palette(u32 color_idx, u32 chan_idx);
u32 gfx_pro_hook_theme_menu_allow(void);

#ifdef PRO_UI_HOST_TEST
/* Host-test environment injection (zero impact on ARMv7 firmware builds) */
void gfx_pro_ui_host_set_env(u64 arena_start, u64 arena_end,
                             u64 ring_base,
                             const u8 *theme1_pal, const u8 *theme3_pal);
#endif

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_UI_FONT_ICONS_H */

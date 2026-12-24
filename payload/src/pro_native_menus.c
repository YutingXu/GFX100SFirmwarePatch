/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 RAM menu tables and native dispatch hooks.
 * The build-time installer in packer/menu_builder.py consumes these same
 * descriptors. Keep option values stable across the two payload slots.
 * DRIVE commits on scroll. The cursor can stay on a disabled child while
 * its capture engine is off. Pixel Shift uses its stock DRIVE table.
 * The four dispatch hooks intercept extension values before stock storage.
 *        - menu_pred   @ 0x02170F44  (0 = enabled, 1 = grayed, 3 = hidden)
 *        - menu_get    @ 0x021697E4  (returns RAM value for 0x7D5..0x80C, 0x451/0x454, 0x608, 0x60F)
 *        - menu_gate   @ 0x0215B650  (container rows -> 0 on modes 1/2/3; leaf options &
 *                                     live-commit DRIVE/FSIM rows -> mode1=1, mode2=0, mode3=0)
 *        - menu_commit @ 0x0215DEBC  (stores RAM-only state & syncs orthogonal Glass/Starlight
 *                                     themes immediately — NEVER touches stock BKUP!)
 */

#include <stddef.h>
#include <stdint.h>
#include "pro_picture.h"
#include "pro_lens.h"
#include "pro_native_menus.h"
#include "pro_card_load.h"
#include "pro_real_log.h"
#include "pro_ab_slots.h"
#include "pro_mem_guard.h"
#include "pro_ui_font_icons.h"
#include "pro_live_nd_dgo_hook.h"
#include "pro_multiframe.h"
#include "pro_stack_series.h"
#ifdef PRO_USB_DIAGNOSTICS
#include "pro_usb_diag.h"
#endif
#ifdef PRO_FEATURE_TESTS
#include "pro_trial.h"
#endif
#include "pro_af_options.h"
#include "pro_bank_look.h"

extern void gfx_pro_soft_sleep_set_enabled(uint8_t enabled) __attribute__((weak));
extern void gfx_pro_audio_filter_chosen(void) __attribute__((weak));
extern uint32_t pro_format_movie_reject_reason(uint32_t og, uint32_t hf) __attribute__((weak));
extern uint32_t pro_format_movie_check_request(uint32_t og, uint32_t hf) __attribute__((weak));
#include "pro_gate_table.h"
#include "pro_movie_limit.h"
/* Set when the movie table hooks are installed. Other builds hide those rows
 * and must link without the symbol. */
#ifdef PRO_MOVIE_TABLE
extern uint32_t pro_gate_selected(const uint8_t *block) __attribute__((weak));
#else
#define pro_gate_selected ((uint32_t (*)(const uint8_t *))0)
#endif
/* Each size can be left out of a build on its own. */
#ifdef PRO_OPEN_GATE
#define HAS_43 1u
#else
#define HAS_43 0u
#endif
#ifdef PRO_OPEN_GATE_FULL
#define HAS_FULL 1u
#else
#define HAS_FULL 0u
#endif
#ifdef PRO_FHD75
#define HAS_75P 1u
#else
#define HAS_75P 0u
#endif
#ifdef PRO_DR800
#define HAS_DR800 1u
#else
#define HAS_DR800 0u
#endif
#ifdef PRO_MJPEG
#define HAS_MJPEG 1u
#else
#define HAS_MJPEG 0u
#endif
#ifdef PRO_MOVIE_RAW
#define HAS_RAW 1u
#else
#define HAS_RAW 0u
#define MJPEG_ONLY_ROW { PARENT_MOVIE, 11, 0, 0x00, 104, 0x7ED, 0u, 0u, "MJPEG MOVIE", "MJPEG MOVIE" }
#endif
#define ES_SHORT_ROW { PARENT_SHOOTING, 2, 0, 0x00, 100, 0x7EC, 0u, 0u, "ES SHORT LAG", "SINGLE, 1/60 TO 1/3200" }
#define HAS_GATE_ROW(v) ((v) == 0x20u ? HAS_FULL : HAS_43)
extern uint32_t gfx_pro_hwlut_cube_supported(void) __attribute__((weak));
extern uint32_t gfx_pro_hwlut_has_user_cube(void) __attribute__((weak));
extern const ProSdLogProfile *gfx_pro_hwlut_user_log(void) __attribute__((weak));
extern uint32_t gfx_pro_hwlut_has_user_flog(void) __attribute__((weak));
extern void gfx_pro_hwlut_stage_sd_log(const ProSdLogProfile *sd) __attribute__((weak));
extern const uint16_t *gfx_pro_hwlut_card_lut(void) __attribute__((weak));
extern void gfx_pro_hwlut_set_card_lut(const uint16_t *lut) __attribute__((weak));
extern void gfx_pro_tc_set_menu_mode(uint32_t mode) __attribute__((weak));
extern void pro_bank_store(uint32_t chosen) __attribute__((weak));
extern void pro_bank_rest(void) __attribute__((weak));
extern uint32_t pro_bank_based(void) __attribute__((weak));
extern void pro_bank_pipeline(uint32_t film) __attribute__((weak));
extern void pro_bank_copy(uint8_t *v, uint32_t set) __attribute__((weak));

/* =========================================================================
 * Internal Constants & Compile-Time Layout Checks
 * ========================================================================= */

/* Stock tab header MSG IDs (props48.w[0]) */
#define FUJI_MSG_HDR_IQ             0x0000035Eu
#define FUJI_MSG_HDR_AFMF           0x0000035Du
#define FUJI_MSG_HDR_SHOOTING       0x0000035Cu
#define FUJI_MSG_HDR_FLASH          0x0000035Fu
#define FUJI_MSG_HDR_MOVIE          0x00000360u
#define FUJI_MSG_HDR_AUDIO          0x00000D4Cu
#define FUJI_MSG_HDR_PLAYBACK       0x00000363u
#define FUJI_MSG_HDR_SCREEN_SETUP   0x00000366u
#define FUJI_MSG_HDR_BUTTON_DIAL    0x00000367u
#define FUJI_MSG_HDR_CONNECTION     0x0000036Au
#define FUJI_MSG_HDR_POWER_MGMT     0x00000368u
#define FUJI_MSG_HDR_TIME_CODE      0x00000D4Du
#define FUJI_MSG_HDR_USER_SETUP     0x00000364u
#define FUJI_MSG_HDR_FILM_SIM       0x000002BEu
#define FUJI_MSG_HDR_MOV_FILM_SIM   0x00000B07u

/* Stock hook addresses & resume points (+0x10 after 4-insn prologue) */
#define FUJI_HOOK_MENU_PRED_ADDR    0x02170F44u
#define FUJI_HOOK_MENU_GET_ADDR     0x021697E4u
#define FUJI_HOOK_MENU_GATE_ADDR    0x0215B650u
#define FUJI_HOOK_MENU_COMMIT_ADDR  0x0215DEBCu

/* Stock BKUP NVRAM RAM mirror (MUST NEVER BE WRITTEN by custom menus) */
#define FUJI_BKUP_RAM_ADDR          0x01C7339Cu
#define FUJI_BKUP_RAM_SIZE          0x00004628u

/* Custom child MenuTable tbl_id base (strictly > stock max 1237 in 0x017d93cc) */
#define PRO_CHILD_TID_BASE          1300u

_Static_assert(PRO_DGRP_COUNT == PRO_MENU_COUNT, "PRO_DGRP_COUNT must match PRO_MENU_COUNT");
_Static_assert(PRO_DGRP_COUNT <= 64u, "dirty_mask[2] is 64-bit: PRO_DGRP_COUNT must be <= 64");
_Static_assert(PRO_DGRP_LAST < FUJI_DISP_GRP_LIMIT, "PRO_DGRP_LAST must be < 2192");
_Static_assert(sizeof(FujiMenuEntry) == 8u, "FujiMenuEntry must be 8 bytes");
_Static_assert(sizeof(FujiMenuItemProps) == 48u, "FujiMenuItemProps must be 48 bytes");
_Static_assert(sizeof(FujiMenuTable) == 32u, "FujiMenuTable must be 32 bytes");
_Static_assert((sizeof(ProNativeMenuState) & 3u) == 0u, "ProNativeMenuState must be 4-byte aligned");

typedef struct {
    uint32_t table_addr;
    const FujiMenuEntry *orig_entries;
    const FujiMenuItemProps *orig_props48;
    uint8_t orig_count;
    uint8_t new_count;
    uint8_t orig_ipp;
    uint8_t pad;
} ProParentBackup;

/* =========================================================================
 * Compact Read-Only Menu & Option Catalog (.rodata)
 * ========================================================================= */

typedef enum {
    PARENT_DRIVE        = 0,
    PARENT_PIXEL_SHIFT  = 1,
    PARENT_IQ           = 2,
    PARENT_AFMF         = 3,
    PARENT_SHOOTING     = 4,
    PARENT_FLASH        = 5,
    PARENT_MOVIE        = 6,
    PARENT_AUDIO        = 7,
    PARENT_PLAYBACK     = 8,
    PARENT_SCREEN_SETUP = 9,
    PARENT_BUTTON_DIAL  = 10,
    PARENT_CONNECTION   = 11,
    PARENT_POWER_MGMT   = 12,
    PARENT_FS_SETTINGS      = 13,  /* 0x0153A8C8: Settings -> I.Q. -> FILM SIMULATION */
    PARENT_FS_MYMENU        = 14,  /* 0x0153A8E8: MyMenu/Custom -> FILM SIMULATION (shares pool w/ 13!) */
    PARENT_FS_FN_QUICK      = 15,  /* 0x0150F970: Fn / Quick FILM SIMULATION */
    PARENT_FS_QMENU         = 16,  /* 0x0152A138: Q-Menu FILM SIMULATION */
    PARENT_FACE_EYE         = 17,  /* 0x01533060: AF/MF -> SUBJECT DETECTION SETTING (ex FACE/EYE) */
    PARENT_FACE_EYE_MYMENU  = 18,  /* 0x01533080: MyMenu -> SUBJECT DETECTION (shares pool w/ 17!) */
    PARENT_FACE_EYE_FN      = 19,  /* 0x0150DE68: Fn/Quick -> SUBJECT DETECTION (dgrp=0x3FA, tid=32) */
    PARENT_DRIVE_ALT        = 20,  /* 0x014FB668: MENU -> DRIVE SETTING -> DRIVE (dgrp=0x608, tid=451) */
    PARENT_PS_ALT           = 21,  /* 0x014FB648: MENU -> DRIVE SETTING -> PS (shares pool w/ 1!) */
    PARENT_DRANGE_SET       = 22,  /* 0x01537120: I.Q. -> DYNAMIC RANGE (dgrp=0x469) */
    PARENT_DRANGE_MYMENU    = 23,  /* 0x01537140: shares pool w/ 22 */
    PARENT_DRANGE_FN        = 24,  /* 0x0150D5E8: Fn/Quick DR */
    PARENT_DRANGE_Q         = 25,  /* 0x01528488: Q-Menu DR */
    PARENT_DRP_SET          = 26,  /* 0x01558C20: I.Q. -> D RANGE PRIORITY (dgrp=0x473) */
    PARENT_DRP_MYMENU       = 27,  /* 0x01558C40: shares pool w/ 26 */
    PARENT_DRP_FN           = 28,  /* 0x015130C0: Fn/Quick DRP */
    PARENT_DRP_Q            = 29,  /* 0x0152F978: Q-Menu DRP */
    PARENT_SKIN_SET         = 30,  /* 0x01554960: I.Q. -> SMOOTH SKIN (dgrp=0x0FF) */
    PARENT_SKIN_MYMENU      = 31,  /* 0x01554980: shares pool w/ 30 */
    PARENT_SKIN_FN          = 32,  /* 0x01511FE0: Fn/Quick Skin */
    PARENT_SKIN_Q           = 33,  /* 0x0152E9B8: Q-Menu Skin */
    PARENT_RAW_REC          = 34,  /* 0x015533D8: I.Q. -> RAW RECORDING (dgrp=0x5E5) */
    PARENT_RAW_BIT          = 35,  /* 0x01553230: I.Q. -> RAW BIT DEPTH (dgrp=0x5E6) */
    PARENT_TOUCH_SET        = 36,  /* 0x01582A28: BUTTON/DIAL -> TOUCH SCREEN SETTING (dgrp=0x571) */
    PARENT_MOV_BITRATE      = 37,  /* 0x0154F150: MOVIE -> MOVIE MODE -> BITRATE (dgrp=0x40B) */
    PARENT_MOV_BITRATE_Q    = 38,  /* 0x0152C348: Q-Menu -> MOVIE BITRATE (dgrp=0x40B) */
    PARENT_MOV_AFMF         = 39,  /* 0x01517E20: MOVIE AF/MF tab (relabel row 4 -> SUBJECT DETECTION) */
    PARENT_MOV_FACE_EYE     = 40,  /* 0x01533020: MOVIE -> SUBJECT DETECTION (dgrp=0x3FB) */
    PARENT_MOV_FACE_EYE_MYMENU = 41, /* 0x01533040: MyMenu -> MOVIE SUBJECT DETECTION (shares pool w/ 40!) */
    PARENT_MOV_FACE_EYE_FN  = 42,  /* 0x0150DE48: Fn/Quick -> MOVIE SUBJECT DETECTION (dgrp=0x3FB) */
    PARENT_MF_ASSIST        = 43,  /* 0x0154ED08: STILL AF/MF -> MF ASSIST (dgrp=0x55A) */
    PARENT_MF_ASSIST_MYMENU = 44,  /* 0x0154ED28: MyMenu -> STILL MF ASSIST (shares pool w/ 43!) */
    PARENT_MOV_MF_ASSIST    = 45,  /* 0x0154E790: MOVIE AF/MF -> MF ASSIST (dgrp=0x55B) */
    PARENT_MOV_MF_ASSIST_MYMENU = 46, /* 0x0154E7B0: MyMenu -> MOVIE MF ASSIST (shares pool w/ 45!) */
    PARENT_MOV_PIXEL        = 47,  /* 0x0154F510: MOVIE MODE Col 1 PIXEL (dgrp=0x406) */
    PARENT_MOV_PIXEL_Q      = 48,  /* 0x0152C628: Q-Menu MOVIE PIXEL (dgrp=0x406) */
    PARENT_MOV_FPS          = 49,  /* 0x0154F2F8: MOVIE MODE Col 2 FPS (dgrp=0x408) */
    PARENT_MOV_FPS_Q        = 50,  /* 0x0152C4F0: Q-Menu MOVIE FPS (dgrp=0x408) */
    PARENT_MOV_FMT          = 51,  /* 0x0154EFF8: MOVIE FILE FORMAT (dgrp=0x40D) */
    PARENT_MOV_FMT_MYMENU   = 52,  /* 0x0154F018: MyMenu FILE FORMAT (shares pool w/ 51!) */
    PARENT_MOV_FS_SETTINGS  = 53,
    PARENT_MOV_FS_MYMENU    = 54,
    PARENT_MOV_FS_FN_QUICK  = 55,
    PARENT_MOV_FS_OPTIMIZED = 56,
    PARENT_MOV_FS_QMENU     = 57,
    PARENT_CONV_FILM        = 58,  /* 0x01522C10: RAW CONVERSION -> FILM SIMULATION */
    PARENT_TIME_CODE        = 59,  /* 0x0151A420: MOVIE -> TIME CODE SETTING tab */
    PARENT_USER_SETUP       = 60,  /* 0x017DC984: SET UP -> USER SETTING, which holds SENSOR CLEANING */
    PARENT_COUNT            = 61
} ProParentIdx;

typedef struct {
    const char *short_label;
    const char *long_label;
} ProOptDesc;

typedef struct {
    uint8_t  parent_idx;     /* PARENT_* */
    uint8_t  opt_count;      /* number of options in child table */
    uint8_t  default_val;    /* default option index (0 = OFF / stock) */
    uint8_t  parent_val;     /* 0x20..0x22 DRIVE, 0x20..0x21 CONN, 0x20..0x23 POWER, else 0 */
    uint16_t opt_offset;     /* start index into k_pro_opts[] */
    uint16_t disp_grp;       /* 0x7D5..0x80C */
    uint32_t icon_id;        /* Custom 0xFF000CD9..CE9 icon for DRIVE left-column */
    uint32_t child_icon_base;/* Custom 0xFF000CD9..CE9 icon base for DRIVE child bar */
    const char *row_label;   /* label in parent menu */
    const char *title_label; /* title / header inside child menu */
} ProMenuDesc;

/* The two Film Simulation groups use the same looks and stock item values. */
static inline uint32_t is_film_sim_group(uint16_t group) {
    return group == FUJI_DGRP_FILM_SIM || group == FUJI_DGRP_MOV_FILM_SIM;
}

static inline uint32_t is_still_only_film(uint32_t value) {
    return value == PRO_FSIM_VAL_NATURAL || value == PRO_FSIM_VAL_NATURAL_REPRO;
}

/* Stock 0x02366480 tests the same byte. 1 = movie mode. */
static inline uint32_t movie_active(void) {
#if defined(__arm__)
    return *(const volatile uint8_t *)0x0343EF85u == 1u;
#else
    return 0u;
#endif
}

static inline uint32_t cube_supported(void) {
    return gfx_pro_hwlut_cube_supported && gfx_pro_hwlut_cube_supported();
}

static uint32_t unsupported_row(uint16_t group, uint32_t value);

typedef struct {
    const char *row_label;
    const char *long_label;
    uint32_t rail_icon, small36_icon, qmenu80_icon;
} ProFilmSimDesc;

static const ProFilmSimDesc k_pro_fsim_opts[PRO_FSIM_VAL_COUNT] = {
    { UI_REALA, "True-to-life color", PRO_ICON_FS_REALA, PRO_FS_SMALL,     PRO_Q_FILM },
    { UI_FORTE, "Deep, vivid color",  PRO_ICON_FS_FORTE, PRO_FS_SMALL + 1, PRO_Q_FILM + 1 },
    { UI_WARM,  "Warm amber tones",   PRO_ICON_FS_NOSTP, PRO_FS_SMALL + 2, PRO_Q_FILM + 2 },
    { UI_CUBE,  "User color profile", PRO_ICON_FS_CUBE,  PRO_FS_SMALL + 3, PRO_Q_FILM + 3 },
    { UI_NATURAL, "Soft, natural color", PRO_FILM_RAIL,  PRO_FILM_SMALL,   PRO_FILM_TILE },
    { UI_REPRO, "Accurate copy color", PRO_FILM_RAIL + 1, PRO_FILM_SMALL + 1, PRO_FILM_TILE + 1 }
};

static const char *const k_pro_subject_titles[2] __attribute__((used)) = {
    "SUBJECT DETECTION", "MOVIE SUBJECT AF"
};

/* Ordered for the picker. Live view indexes these by item_val - 0x20. */
typedef struct {
    uint32_t item_val;       /* PRO_SUBJ_VAL_* (item_val - 0x20 == ai_subject_af 1..5) */
    uint32_t icon_id;        /* 150x42 monochrome right-column icon (w[1]) */
    const char *short_label; /* Fn/Quick short value (w[1] on *_FN tables) */
    const char *row_label;   /* SUBJECT DETECTION SETTING list row label (w[2]) */
} ProSubjectAfDesc;

static const ProSubjectAfDesc k_pro_subj_opts[PRO_SUBJ_ROWS] = {
    { PRO_SUBJ_VAL_HUMAN_EYE, 0xFF000CEFu, "HUMAN",   UI_HUMAN },
    { PRO_SUBJ_VAL_ANIMAL,    0xFF000CF0u, UI_ANIMAL, UI_ANIMAL " EXPERIMENTAL" },
    { PRO_SUBJ_VAL_BIRD,      0xFF000CF1u, UI_BIRD,   UI_BIRD " EXPERIMENTAL" },
    { PRO_SUBJ_VAL_VEHICLE,   0xFF000CF2u, "VEH.",    UI_VEHICLE " EXPERIMENTAL" }
};

static const ProOptDesc k_pro_mfa_opts[PRO_MFA_VAL_COUNT] = {
    { "ALL", "MF FOCUS CONFIRM" },
    { "EYE", "MF EYE CONFIRM" },
    { "AF",  "AF STATUS" }
};

/* Compact and popup resources are distinct, even for identical English text.
 * The offline packer reads these same 12-byte records from the linked ELF. */
typedef struct {
    const char *short_label, *long_label;
    uint16_t compact, popup;
} ProChoice;

#define STOCK_PAIR(c, p) { NULL, NULL, c, p }
#define SCREEN_OFF STOCK_PAIR(0xAB0, 0xAAE)
#define SCREEN_ON  STOCK_PAIR(0xAAF, 0xAAD)
#define STANDARD_PAIR STOCK_PAIR(0xB29, 0xB2D)
#ifdef PRO_CAPTURE_MERGE        /* one press takes the series */
#define SERIES_PHOTOS "PHOTOS, NEEDS ES"
#define HDR_PHOTOS    "3 AE BKT PHOTOS"
#else
#define SERIES_PHOTOS "SAVED PHOTOS"
#define HDR_PHOTOS    "2 AE BKT PHOTOS"
#endif
static const ProChoice k_pro_opts[] = {
#ifdef PRO_SAVED_SERIES
    /* 0: LIVE ND, STAR TRAILS and FOCUS STACK, from saved photos (5 opts: 0..4) */
    { "OFF",        "OFF" },
    { "2 PH",       "2 " SERIES_PHOTOS },
    { "4 PH",       "4 " SERIES_PHOTOS },
    { "8 PH",       "8 " SERIES_PHOTOS },
    { "16 PH",      "16 " SERIES_PHOTOS },
#else
    /* 0: PRO_MENU_LIVE_ND (7 opts: 0..6) */
    { "OFF",        "OFF" },
    { "ND2",        "ND2 (2 FRAMES)" },
    { "ND4",        "ND4 (4 FRAMES)" },
    { "ND8",        "ND8 (8 FRAMES)" },
    { "ND16",       "ND16 (16 FRAMES)" },
#endif
    { "ND32",       "ND32 (32 FRAMES)" },
    { "ND64",       "ND64 (64 FRAMES)" },

    /* 7: PRO_MENU_LIVE_GND (6 opts: 7..12) */
    { "OFF",    "OFF" },
    { "GND2S",  "GND2 SOFT (1 EV)" },
    { "GND4S",  "GND4 SOFT (2 EV)" },
    { "GND8S",  "GND8 SOFT (3 EV)" },
    { "GND4H",  "GND4 HARD (2 EV)" },
    { "GND8H",  "GND8 HARD (3 EV)" },

    /* 13: JPEG quality uses entries 13..16. ULTRA HDR is pro_uhdr_live.inc. Entries 17..18 stay reserved. */
    STANDARD_PAIR,
    { "Q98",    "ULTRA (Q98)" },
    { "Q99",    "MAX (Q99)" },
    { "HDR",  "ULTRA HDR JPEG" },
    { "HLG HIF 10B","10-BIT HLG HEIF OUTPUT" },
    { "PQ HIF 10B","10-BIT PQ HEIF OUTPUT" },

    /* 19: PRO_MENU_FAST_COMPACT_RAW (3 opts: 19..21) */
    { "STOCK 14B",  "STOCK 14-BIT LOSSLESS RAW" },
    { "FAST 56MB",  "FAST LSRAW (STOCK BIT DEPTH)" },
    { "COMPACT 45", "14-BIT COMPACT LSRAW (~45MB)" },

    /* 22: PRO_MENU_CUSTOM_3D_LUT (4 opts: 22..25) */
    STOCK_PAIR(0x427, 0x429),
    { "DISP.",  "DISPLAY ONLY" },
    { "BOTH",   "STILLS + DISPLAY" },
    { "NAT.",   "NATURAL COLOR" },

    /* 26: PRO_MENU_CUSTOM_RECIPES (4 opts: 26..29) */
    STOCK_PAIR(0x427, 0x429),
    { "WARM",  "WARM SOFT" },
    { "COOL",  "COOL CRISP" },
    { "CARD",  "RECIPE.TXT (CARD)" },

    /* 30: PRO_MENU_DR800_EXTENDED (3 opts: 30..32) */
    { "OFF",        "STOCK DR100-DR400" },
    { "DR800 +3EV", "EXTENDED DR800 AT ISO 800+" },
    { "DR800 AUTO", "AUTO DR800 HIGHLIGHT PROTECT" },

    /* 33: PRO_MENU_AREA_OPTIMAL_DR (4 opts: 33..36) */
    { "OFF",        "AREA OPTIMAL D-RANGE OFF" },
    { "AUTO",       "AI LOCAL D-RANGE AUTO" },
    { "STRONG",     "AI LOCAL D-RANGE STRONG" },
    { "NIGHT MODE", "AI AREA D-RANGE NIGHT SHADOW" },

    /* 37: PRO_MENU_ASYNC_CLARITY (2 opts: 37..38) */
    STOCK_PAIR(0x427, 0x429),
    { "AHEAD", "NEXT SHOT SOONER" },
    { "",           "" },                                   /* unused; keeps the later indexes */

    /* DRIVE / SW DGO. Preserve the following option offsets. */
    { "OFF",        "SW DGO OFF" },
    { "MERGE",      HDR_PHOTOS },
    { "",           "" },

    /* 43: PRO_MENU_SMOOTH_SKIN_PRO (4 opts: 43..46) */
    { "OFF",        "SMOOTH SKIN OFF" },
    { "NATURAL",    "PORTRAIT SKIN FREQ-SEP NATURAL" },
    { "STUDIO",     "STUDIO SKIN + CATCHLIGHT BOOST" },
    { "BEAUTY+",    "BEAUTY+ EYE & SKIN DETAIL" },

    /* 47: PRO_MENU_MF_GREEN_PDAF (4 opts: 47..50; AI SUBJECT AF folded into 0x01533060!) */
    { "OFF",        "MF GREEN BOX + PDAF OFF" },
    { "ALL LENS",   "GREEN FOCUS CONFIRM ALL MF" },
    { "EYE ONLY",   "MF EYE-LOCK GREEN CONFIRM" },
    { "AF STATUS", "FOCUS BOX AND AF STATUS" },

    /* 51: PRO_MENU_CANON_MF_GUIDE (3 opts: 51..53) */
    SCREEN_OFF,
    { "ARROWS",     "3-ARROW GUIDE" },
    { "+DIST",      "ARROWS + DISTANCE" },

    /* 54: PRO_MENU_SNAP_FOCUS (8 opts: 54..61) */
    { "OFF",        "OFF" },
    { "1.0M",       "1.0M (IN MF)" },
    { "1.5M",       "1.5M (IN MF)" },
    { "2.0M",       "2.0M (IN MF)" },
    { "2.5M",       "2.5M (IN MF)" },
    { "3.0M",       "3.0M (IN MF)" },
    { "5.0M",       "5.0M (IN MF)" },
    { "HYPER",      "HYPERFOCAL (MF)" },

    /* Manual conversion gain, independent of DRIVE. */
    STOCK_PAIR(0x41C, 0x41D),
    { "LOW",    "LOW GAIN" },
    { "HIGH",   "HIGH GAIN" },
    { "",           "" },

    /* 66: PRO_MENU_EXT_SHUTTER (4 opts: 66..69) */
    { "OFF",        "OFF" },
    { "20 MIN",     "HOLD BULB 20 MIN" },
    { "40 MIN",     "HOLD BULB 40 MIN" },
    { "60 MIN",     "HOLD BULB 60 MIN" },

    /* 70: PRO_MENU_BULB_TIMER (7 opts: 70..76) */
    { "OFF",        "OFF" },
    { "30 SEC",     "30 SEC (IN BULB)" },
    { "60 SEC",     "60 SEC (IN BULB)" },
    { "2 MIN",      "2 MIN (IN BULB)" },
    { "5 MIN",      "5 MIN (IN BULB)" },
    { "15 MIN",     "15 MIN (IN BULB)" },
    { "30 MIN",     "30 MIN (IN BULB)" },

    /* 77: PRO_MENU_ES_FAST_PRESHOT (4 opts: 77..80) */
    { "OFF",        "OFF" },
    { "12 BIT",     "12-BIT ES BURST" },
    { "PRE",        "PRE-SHOT CH + ES" },
    { "PRE 12",     "PRE 12-BIT CH+ES" },

    /* 81: additional settle time for the stock Pixel Shift sequence */
    STANDARD_PAIR,
    { "+150ms", "+150ms" },
    { "+300ms", "+300ms" },
    { "+500ms", "+500ms" },
    { "GYRO",   "+150ms TO 1.5s" },

    /* 86: PRO_MENU_FOCUS_STACK (3 opts: 86..88) */
    { "OFF", "OFF" },
    { "ON",  "ON (FOCUS BKT)" },
    { "", "" },

    /* 89: PRO_MENU_STAR_TRAILS (3 opts: 89..91) */
    { "OFF",   "OFF" },
    { "TRAIL", "FULL TRAILS" },
    { "COMET", "COMET TAILS" },

    /* 92: PRO_MENU_IBIS_HORIZON (4 opts: 92..95) */
    { "OFF",        "OFF" },
    { "1.0DEG",     "WITHIN 1.0 DEG" },
    { "1.5DEG",     "WITHIN 1.5 DEG" },
    { "2.0DEG",     "WITHIN 2.0 DEG" },

    /* 96: PRO_MENU_ADAPTED_LENSES (4 opts: 96..99) */
    STOCK_PAIR(0x427, 0x429),
    { "LENS 1",     "LENSES/LENS1.TXT" },
    { "LENS 2",     "LENSES/LENS2.TXT" },
    { "LENS 3",     "LENSES/LENS3.TXT" },

    /* 100: PRO_MENU_PRO_FLASH_ES (4 opts: 100..103) */
#ifdef PRO_ES_SHORT
    { "OFF",        "OFF" },
    { "ES SHORT LAG", "ES SHORT LAG" },
#else
    { "STOCK",      "STOCK TTL / FLASH TIMING" },
    { "FAST TTL",   "SUPPRESS DELAY + FAST TTL" },
#endif
    { "ES 1/15S",   "ELECTRONIC SHUTTER SLOW-SYNC" },
    { "PC-SYNC",    "MANUAL PC-SYNC ZERO-WAIT FIRE" },

    /* 104: PRO_MENU_PRO_RECORD_MODE (11 opts: 104..114) */
    STOCK_PAIR(0x91B, 0x91D),
    { "4K30 10B",   "4K 30P H.265 10-BIT 4:2:0" },
    { "4K30 ALL-I", "4K 30P H.265 10-BIT ALL-I" },
    { "4K 4:3 OG",  "3840x2880 4:3 OPEN GATE 30P" },
    { "2.9K 4:3",   "2880x2160 4:3 OPEN GATE" },
    { "4K30 35MM",  "4K 30P 35MM CROP LOW ROLLING" },
    { "1080P 75",   "1080P 75FPS HIGH SPEED SLOT" },
#ifdef PRO_MOVIE_RAW
    { "MJPEG",  "MJPEG, MAX 29.97P" },
#else
    { "MJPEG",  "FHD, MAX 29.97P" },
#endif
#ifdef PRO_MOVIE_RAW
    { "RAW 4K",     "RAW 4K 3840x2166 V90" },
#else
    { "4K RAW DNG", "INTERNAL 12-BIT 4K RAW DNG" },
#endif
#ifdef PRO_MOVIE_RAW
    { "RAW 2.3K",   "RAW 2.3K 2304x1296 V60" },
#else
    { "3.9K RAW",   "SLOT 8 3920x2912 12-BIT RAW" },
#endif
#ifdef PRO_MOVIE_RAW
    { "RAW 3K",     "RAW 3K 3072x1728 V60" },
#else
    { "720P 120",   "720P 120FPS HIGH SPEED SLOT" },
#endif

    /* 115: PRO_MENU_PRO_VID_BITRATE (4 opts: 115..118) */
    { "STOCK",      "STOCK 100/200/400 MBPS" },
    { "500 MBPS",   "UNLOCKED 500 MBPS H.265/ALL-I" },
    { "600 MBPS",   "UNLOCKED 600 MBPS ALL-I (V90)" },
    { "720 MBPS",   "MAX 720 MBPS ALL-I (V90 ONLY)" },

    /* 119: PRO_MENU_OPEN_GATE_43 (4 opts: 119..122) */
    { "OFF (16:9)", "STOCK 16:9 VIDEO CROP" },
    { "4K 4:3 OG",  "3840x2880 FULL 4:3 OPEN GATE" },
    { "2.9K 4:3",   "2880x2160 4:3 OPEN GATE" },
    { "4K 1:1 CROP","3840x2160 1:1 CROP <=30P" },

    /* 123..126 reserved. Active log choices start at 238. */
    { "OFF",        "OPENLOG / ACESCCT OFF" },
    { "ACESCCT",    "10-BIT ACESCCT LOG" },
    { "OPENLOG-14", "10-BIT OPENLOG-14 WIDE GAMUT" },
    { "OPENLOG-15", "10-BIT OPENLOG-15 / HLG BT.2020" },

    /* 127: PRO_MENU_SHUTTER_ANGLE (8 opts: 127..134) */
    { "OFF",        "OFF" },
    { "45",         "45 DEG" },
    { "90",         "90 DEG" },
    { "144",        "144 (24P 60HZ)" },
    { "172.8",      "172.8 (24P 50HZ)" },
    { "180",        "180 DEG (NORMAL)" },
    { "270",        "270 DEG" },
    { "360",        "360 DEG" },

    /* 135: PRO_MENU_SYNCHRO_SCAN (6 opts: 135..140) */
    { "OFF",        "OFF" },
    { "50Hz",       "50Hz LAMPS" },
    { "60Hz",       "60Hz LAMPS" },
    { "100Hz",      "100Hz LED" },
    { "120Hz",      "120Hz LED" },
    { "59.94",      "59.94Hz SCREEN" },

    /* 141: PRO_MENU_ANAMORPHIC_DESQ (5 opts: 141..145) */
    SCREEN_OFF,
    { "1.33X",      "1.33X DESQUEEZE" },
    { "1.50X",      "1.50X DESQUEEZE" },
    { "1.80X",      "1.80X DESQUEEZE" },
    { "2.00X",      "2.00X DESQUEEZE" },

    /* 146: PRO_MENU_AUDIO_PRO_DSP (4 opts: 146..149) */
    STANDARD_PAIR,
    { "HPF",    "LOW CUT (80Hz)" },
    { "LIMIT",  "LIMITER (-1dB)" },
    { "VOICE",  "VOICE FILTER" },

    /* 150: PRO_MENU_PB_FOCUS_POINT (3 opts: 150..152) */
    STOCK_PAIR(0x81F, 0x821),
    { "POINT",  "FOCUS POINT" },
    { "+ EYE",  "FOCUS POINT + EYE" },

    /* 153: PRO_MENU_TIMECODE */
    STOCK_PAIR(0x9B2, 0x9E5),
    { "DISP.",  "DISPLAY ONLY" },
    { "LTC R",  "LTC REPLACES R CH" },

    /* 156: PRO_MENU_FAST_RAW_PREV (2 opts: 156..157) */
    { "OFF",        "WITH CLARITY" },
    { "FAST",       "CLARITY ON SAVE" },
    { "",           "" },                                   /* unused; keeps the later indexes */

    /* 159: PRO_MENU_GLASS_EFFECT (2 opts: 159..160) */
    SCREEN_OFF,
    SCREEN_ON,

    /* 161: PRO_MENU_STARLIGHT_MODE (2 opts: 161..162) */
    SCREEN_OFF,
    SCREEN_ON,

    /* 163: PRO_MENU_REAR_LCD_REFRESH (3 opts: 163..165 — matches ProLcdHzMode 1:1) */
    { "50",     "50Hz (DEFAULT)" },
    { "60",     "60Hz" },
    { "59.94",  "59.94Hz" },

    /* 166: PRO_MENU_DISPLAY_PROFILE (6 opts: 166..171 — matches ProDisplayColorProfile 1:1) */
    STANDARD_PAIR,
    { "D65",    "NEUTRAL (D65)" },
    { "VIVID",  "VIVID (OUTDOOR)" },
    { "WARM",   "WARM (5500K)" },
    { "COOL",   "COOL (7500K)" },
    { "SOFT",   "SOFT HIGHLIGHTS" },

    /* 172: PRO_MENU_TOP_LCD_PRO_HUD (4 opts: 172..175) */
    SCREEN_OFF,
    { "STATUS", "BATTERY + TEMP." },
    { "LEVEL",  "2-AXIS LEVEL" },
    { "ALL",    "FULL DISPLAY" },

    /* 176: PRO_MENU_LEVEL_TELEM_HUD (4 opts: 176..179) */
    SCREEN_OFF,
    { "STATUS", "BATTERY + TEMP." },
    { "LEVEL",  "2-AXIS LEVEL" },
    { "ALL",    "FULL DISPLAY" },

    /* 180: PRO_MENU_SURROUND_VIEW (9 opts: 180..188) */
    SCREEN_OFF,
    { "65:24",  "65:24 PANORAMA" },
    { "17:6",   "17:6 PANORAMA" },
    { "3:4",    "3:4 VERTICAL" },
    { "7:6",    "7:6" },
    { "5:4",    "5:4" },
    { "1:1",    "1:1 SQUARE" },
    { "2.39:1", "2.39:1 SCOPE" },
    { "FRAME",  "BRIGHT FRAME" },

    /* 189: PRO_MENU_CINEMA_SCOPES (8 opts: 189..196) */
    SCREEN_OFF,
    { "WAVE",       "LUMA WAVEFORM" },
    { "VECTOR",     "VECTORSCOPE" },
    { "HISTO",      "LUMA HISTOGRAM" },
    { "CLIP",       "CLIPPED AREAS" },
    { "ALL",        "WAVE + VECTOR + HISTO" },
    { "FALSE",      "FALSE COLOR" },
    { "EV ZONES",   "EV ZONES" },

    /* 197: PRO_MENU_DIRECTORS_PIP (4 opts: 197..200) */
    SCREEN_OFF,
    { "1.4X",       "1.4X TELE WINDOW" },
    { "2.0X",       "2.0X TELE WINDOW" },
    { "FRAMES",     "35/50/80mm FRAMES" },

    /* 201: PRO_MENU_LEICA_KEYSTONE (3 opts: 201..203) */
    SCREEN_OFF,
    { "GUIDE",      "CONVERGENCE GUIDE" },
    { "CROP",       "CORRECTED CROP" },

    /* 204: PRO_MENU_STABILITY_TARGET (3 opts: 204..206) */
    SCREEN_OFF,
    { "TARGET",     "STABILITY TARGET" },
    { "READY",      "TARGET + STEADY" },

    /* 207: PRO_MENU_TOUCH_IN_MENUS (3 opts: 207..209) */
    STOCK_PAIR(0xB79, 0xB7B),
    { "BOTH",   "TAP + SCROLL" },
    { "TAP",    "TAP ONLY" },

    /* 210..212 reserved. Active Fn1 choices start at 246. */
    { "OFF",        "STOCK FN BUTTONS" },
    { "SCREENSHOT", "FN1 SAVES A:\\SCR_XXXX.BMP" },
    { "ALL CUSTOM FN", "FN1 SCREENSHOT + BULB/SNAP" },

#ifdef PRO_USB_DIAGNOSTICS
    { "OFF",      "HIDE USB STATUS AND STOP LOG" },
    { "ARM TEST", "START NEW LOG IN LIVE VIEW" },
    { "HOLD LOG", "FREEZE USB LOG FOR REVIEW" },
#else
    /* 213: PRO_MENU_WIFI_3X_TURBO (3 opts: 213..215) */
    { "STOCK",      "STOCK BCM43438 SDIO WIFI" },
    { "3X ZERO-CP", "3X SDIO ZERO-COPY + BURST" },
    { "3X + FAST",  "3X WIFI + FAST KASAGO TX" },
#endif

    /* 216: read when a cable is connected, and at each file for FAST. */
    STOCK_PAIR(0xC4D, 0xC4F),
    { "FAST",   "FASTER FILE COPY" },
    { "CHECK",  "CHECK FOR SSD SUPPORT" },
    { "SSD",    "USB-C SSD AS SLOT 2" },

    /* 220: PRO_MENU_SYSTEM_TURBO (3 opts: 220..222) */
    { "ON (ALL)",   "UI + MATH + AF-C + CAPTURE TURBO" },
    { "UI+MATH",    "UI/FDL + MATH ACCEL ONLY" },
    { "STOCK",      "DISABLE TURBO ACCELERATORS" },

    /* 223: PRO_MENU_FAST_WAKE_CACHE (2 opts: 223..224) */
    { "OFF",        "FULL SPI0 LENS RELOAD ON WAKE" },
    { "ON (CRC32)", "CACHE LENS CATALOG ON WAKE" },

    /* 225: PRO_MENU_SAFE_PWR_CLEAN (2 opts: 225..226, 227 unused) */
    { "OFF",        "CLEAN ONCE" },
    { "TWICE",      "CLEAN TWICE" },
    { "",           "" },

    /* 228: PRO_MENU_RUNTIME_GUARD (2 opts: 228..229) */
    { "ACTIVE",     "FB + BKUP + STACK GUARD ACTIVE" },
    { "STRICT",     "STRICT GUARD + TELEMETRY LOG" },

    /* 230: PRO_MENU_SOFT_SLEEP (2 opts: 230..231, default ON!) */
    STOCK_PAIR(0xD5A, 0xD5C),
    STOCK_PAIR(0xD59, 0xD5B),

    /* 232: PRO_MENU_PRO_VID_BITRATE (6 opts: 232..237) */
    { "STOCK",      "STOCK 100/200/400 MBPS" },
    { "500 MBPS",   "UNLOCKED 500 MBPS H.265/ALL-I" },
    { "600 MBPS",   "UNLOCKED 600 MBPS ALL-I (V90)" },
    { "720 MBPS",   "MAX 720 MBPS ALL-I (V90 ONLY)" },
    { "50 MBPS",    "LOW 50 MBPS 4K H.265" },
    { "75 MBPS",    "LOW 75 MBPS 4K H.265" },

    /* 238: PRO_MENU_FLOG2_GAMUT */
    STOCK_PAIR(0x91B, 0x91D),
    { "ACES",   "ACEScct" },
    { "LOG14",  "OPENLOG14 BT.2020" },
    { "LOG15",  "OPENLOG15 WIDE" },
    { "HLG",    "HLG BT.2020" },
    { "LOG12",  "OPENLOG12 BT.709" },
    { "PARAM",  "PARAMETRIC LOG" },
    { "USER",   "USER .FLOG" },

    /* 246: PRO_MENU_PRO_FN_SHORTCUTS */
    STOCK_PAIR(0x602, 0x604),
    { "SAVE",   "SAVE SCREENSHOT" },
    { "DARK",   "DARK MENU" },
    { "NIGHT",  "STARLIGHT MODE" },
    { "FRAME",  "SURROUND VIEW" },

    /* 251: PRO_MENU_HDR_HEIF (5 opts: 251..255) */
    STOCK_PAIR(0x81F, 0x821),
    { "HLG",    "HLG (TIFF 16BIT)" },
    { "PQ",     "PQ (TIFF 16BIT)" },
    { "HLG+J",  "HLG+JPG (TIFF16)" },
    { "PQ+J",   "PQ+JPG (TIFF16)" },

    /* 256: PRO_MENU_COLOUR_PIPELINE */
    { "STOCK",  "STOCK" },
    { UI_NATURAL, UI_NATURAL },
    { "REPRO",  UI_REPRO }
};

#define PRO_TOTAL_CHILD_OPTS (sizeof(k_pro_opts) / sizeof(k_pro_opts[0]))
_Static_assert(PRO_TOTAL_CHILD_OPTS == 259u, "k_pro_opts count mismatch");

/* Pro Native Menu descriptors (exact 1:1 with disp_grp 0x7D5..0x80C) */
/* Choices and help of the rows that differ with "series". One row each in the table below. */
#ifdef PRO_SAVED_SERIES
#define ROW_ND     5
#define ROW_FOCUS  5, 0, 0x00, 0
#define ROW_TRAILS 5, 0, 0x00, 0
#define ROW_FOCUS_HELP  "IN RAW CONVERSION"
#else
#define ROW_ND     7
#define ROW_FOCUS  2, 0, 0x00, 86
#define ROW_TRAILS 3, 0, 0x00, 89
#define ROW_FOCUS_HELP  "IN-CAMERA FOCUS STACK"
#endif
static const ProMenuDesc k_pro_menus[PRO_DGRP_COUNT] = {
    /* Index = saved setting number and display group. Never reorder. k_pro_order sets the order on screen. */
    /* A Drive mode: value in the Drive list, icon, icon of value 0 on the bar. See pro_menu_drive.inc. */
    { PARENT_DRIVE, ROW_ND, 0, 0x20, 0, 0x7D5, PRO_ICON_DRIVE_ND, PRO_ICON_ND_2 - 1u,
      "LIVE ND",             "LIVE ND" },
    /* LIVE GND is no Drive mode: it works together with CH, CL and the brackets. */
    { PARENT_SHOOTING, 6, 0, 0x00, 7, 0x7D6, 0u, 0u,
      "LIVE GND",            "LIVE GND" },

    /* 2. I.Q. (tbl=93) — 9 streamlined Pro submenus */
    { PARENT_IQ,    4, 0, 0x00,  13, 0x7D7, 0u, 0u, "JPEG QUALITY",       "JPEG QUALITY OVERRIDE" },
    { PARENT_IQ,    3, 0, 0x00,  19, 0x7D8, 0u, 0u, "RAW BUDGET",         "FAST / COMPACT LSRAW" },
    { PARENT_IQ,    3, 0, 0x00,  22, 0x7D9, 0u, 0u, "CUSTOM 3D LUT",      "XP4 CUSTOM COLOR" },
    { PARENT_IQ,    4, 0, 0x00,  26, 0x7DA, 0u, 0u, "CUSTOM RECIPES",     "TONE AND WARMTH" },
    { PARENT_IQ,    3, 0, 0x00,  30, 0x7DB, 0u, 0u, "DR800 EXTENDED",     "EXTENDED DR800 (+3 EV)" },
    { PARENT_IQ,    4, 0, 0x00,  33, 0x7DC, 0u, 0u, "AREA OPTIMAL DR",    "AI AREA OPTIMAL D-RANGE" },
    { PARENT_IQ,    2, 0, 0x00,  37, 0x7DD, 0u, 0u, "CLARITY SPEED",      "SHORTER SHOT WAIT" },
    { PARENT_IQ,    2, 0, 0x00,  40, 0x7DE, 0u, 0u, "HDR MERGE",          "HDR MERGE" },
    { PARENT_IQ,    4, 0, 0x00,  43, 0x7DF, 0u, 0u, "SMOOTH SKIN",        "SMOOTH SKIN EFFECT" },

    /* 3. AF/MF (tbl=94) — 3 Pro submenus (AI SUBJECT AF folded into SUBJECT DETECTION SETTING!) */
    { PARENT_AFMF,  4, 0, 0x00,  47, 0x7E0, 0u, 0u, "MF GREEN+PDAF",      "MF GREEN BOX & AF STATUS" },
    { PARENT_AFMF,  3, 0, 0x00,  51, 0x7E1, 0u, 0u, "MF 3-ARROW GUIDE",   "MF 3-ARROW GUIDE" },
    { PARENT_AFMF,  8, 0, 0x00,  54, 0x7E2, 0u, 0u, "SNAP FOCUS",         "SNAP FOCUS" },

    /* 4. SHOOTING (tbl=95) — 9 Pro submenus */
    { PARENT_SHOOTING, 3, 0, 0x00,  62, 0x7E3, 0u, 0u, "DUAL GAIN",       "IMX461 DUAL GAIN" },
    { PARENT_SHOOTING, 4, 0, 0x00,  66, 0x7E4, 0u, 0u, "EXTENDED SHUTTER",  "LONG BULB 20-60 MIN" },
    { PARENT_SHOOTING, 7, 0, 0x00,  70, 0x7E5, 0u, 0u, "BULB TIMER",        "BULB TIMER" },
    { PARENT_SHOOTING, 4, 0, 0x00,  77, 0x7E6, 0u, 0u, "ES FAST / PRESHOT", "ES FAST / PRESHOT" },
    { PARENT_SHOOTING, 5, 0, 0x00,  81, 0x7E7, 0u, 0u, "PIXEL SHIFT WAIT", "PIXEL SHIFT SETTLE TIME" },
    { PARENT_SHOOTING, ROW_FOCUS, 0x7E8, 0u, 0u, "FOCUS STACK",             ROW_FOCUS_HELP },
    { PARENT_SHOOTING, ROW_TRAILS, 0x7E9, 0u, 0u, "STAR TRAILS",             "STAR TRAILS" },
    { PARENT_SHOOTING, 4, 0, 0x00,  92, 0x7EA, 0u, 0u, "RELEASE WHEN LEVEL", "RELEASE WHEN LEVEL" },
    { PARENT_IQ,       4, 0, 0x00,  96, 0x7EB, 0u, 0u, "ADAPTED LENSES",    "CORRECTION PROFILES" },

    /* 5. FLASH SETTING (tbl=96) — 1 Pro submenu */
#ifdef PRO_ES_SHORT
    ES_SHORT_ROW,
#else
    { PARENT_FLASH,    4, 0, 0x00, 100, 0x7EC, 0u, 0u, "FLASH / ES",        "FAST TTL & ES SLOW-SYNC" },
#endif

    /* 6. MOVIE (tbl=100) — 7 Pro submenus */
#ifdef PRO_MOVIE_RAW
    { PARENT_MOVIE,   11, 0, 0x00, 104, 0x7ED, 0u, 0u, "MJPEG / RAW MOVIE", "MJPEG / RAW MOVIE" },
#else
    MJPEG_ONLY_ROW,
#endif
    { PARENT_MOVIE,    6, 0, 0x00, 232, 0x7EE, 0u, 0u, "VIDEO BITRATE",     "50-75 / 500-720 MBPS VENC" },
    { PARENT_MOVIE,    4, 0, 0x00, 119, 0x7EF, 0u, 0u, "OPEN GATE 4:3",     "FULL SENSOR 4:3 OPEN GATE" },
    { PARENT_MOVIE,    8, 0, 0x00, 238, 0x7F0, 0u, 0u, "OPENLOG / HLG",    "ACESCCT / OPENLOG / HLG BT.2020" },
    { PARENT_MOVIE,    8, 0, 0x00, 127, 0x7F1, 0u, 0u, "SHUTTER ANGLE",     "CINEMA SHUTTER ANGLE (DEG)" },
    { PARENT_MOVIE,    6, 0, 0x00, 135, 0x7F2, 0u, 0u, "SYNCHRO SCAN",      "ANTI-FLICKER SYNCHRO SCAN" },
    { PARENT_MOVIE,    5, 0, 0x00, 141, 0x7F3, 0u, 0u, "ANAMORPHIC VIEW",   "ANAMORPHIC VIEW" },

    /* 7. AUDIO SETTING (tbl=103) — 1 Pro submenu */
    { PARENT_AUDIO,    4, 0, 0x00, 146, 0x7F4, 0u, 0u, "AUDIO FILTER",         "WM8962 24B/48K HPF+LIMITER" },

    /* 8. PLAY BACK MENU (tbl=108) — 3 Pro submenus */
    { PARENT_SCREEN_SETUP, 3, 0, 0x00, 150, 0x7F5, 0u, 0u, "FOCUS POINT DISP.",  "SHOW ACTIVE AF BOX IN PLAY" },
    { PARENT_TIME_CODE, 3, 0, 0x00, 153, 0x7F6, 0u, 0u, "LTC RECORDING",     "RECORD TIMECODE / LTC" },
    { PARENT_PLAYBACK, 5, 0, 0x00, 251, 0x7F7, 0u, 0u, "RAW CONV. HDR HIF", "16BIT TIFF AS HIF, NO CLARITY" },

    /* 9. SCREEN SET-UP (tbl=425) — 11 Pro submenus */
    { PARENT_SCREEN_SETUP, 2, 0, 0x00, 159, 0x7F8, 0u, 0u, "DARK MENU",           "DARK MENU" },
    { PARENT_SCREEN_SETUP, 2, 0, 0x00, 161, 0x7F9, 0u, 0u, "STARLIGHT MODE",      "DARKROOM RED NIGHT THEME" },
    { PARENT_SCREEN_SETUP, 3, 0, 0x00, 163, 0x7FA, 0u, 0u, "LCD REFRESH (Hz)",    "REAR LCD 60HZ / ECO REFRESH" },
    { PARENT_SCREEN_SETUP, 6, 0, 0x00, 166, 0x7FB, 0u, 0u, "DISPLAY PROFILE",     "LCD COLOR & NIGHT PROFILE" },
    { PARENT_SCREEN_SETUP, 4, 0, 0x00, 172, 0x7FC, 0u, 0u, "SUB MONITOR DISP.",         "304x230 TOP SUB-LCD HUD" },
    { PARENT_SCREEN_SETUP, 4, 0, 0x00, 176, 0x7FD, 0u, 0u, "LEVEL / STATUS","2-AXIS LEVEL + BATT% + TEMP" },
    { PARENT_SCREEN_SETUP, 9, 0, 0x00, 180, 0x7FE, 0u, 0u, "SURROUND VIEW",       "SURROUND VIEW" },
    { PARENT_SCREEN_SETUP, 8, 0, 0x00, 189, 0x7FF, 0u, 0u, "CINEMA SCOPES",       "CINEMA SCOPES" },
    { PARENT_SCREEN_SETUP, 4, 0, 0x00, 197, 0x800, 0u, 0u, "DIRECTORS PIP",       "DIRECTORS PIP" },
    { PARENT_SCREEN_SETUP, 3, 0, 0x00, 201, 0x801, 0u, 0u, "KEYSTONE GUIDE",      "KEYSTONE GUIDE" },
    { PARENT_SCREEN_SETUP, 3, 0, 0x00, 204, 0x802, 0u, 0u, "SHAKE METER",         "SHAKE METER" },

    /* 10. BUTTON/DIAL (tbl=426) — TOUCH IN MENUS folded into TOUCH SCREEN SETTING (0x01582A28), default OFF */
    { PARENT_BUTTON_DIAL, 3, 0, 0x00, 207, 0x803, 0u, 0u, "TOUCH IN MENUS",   "TOUCH TAP & SCROLL IN MENUS" },
    { PARENT_BUTTON_DIAL, 5, 0, 0x00, 246, 0x804, 0u, 0u, "Fn1 SHORTCUT",      "FN1 ACTION" },

    /* 11. CONNECTION SETTING (tbl=429, dgrp=0x1DF, parent_val=0x20..0x21) */
#ifdef PRO_USB_DIAGNOSTICS
    { PARENT_CONNECTION,  3, 0, 0x20, 213, 0x805, 0u, 0u, "USB-C DIAGNOSTICS", "USB-C STATUS AND EVENT LOG" },
#else
    { PARENT_CONNECTION,  3, 0, 0x20, 213, 0x805, 0u, 0u, "WIFI 3X TURBO",     "BCM43438 3X SDIO ZERO-COPY" },
#endif
    { PARENT_CONNECTION,  4, 0, 0x21, 216, 0x806, 0u, 0u, "USB-C MODE", "FASTER FILE COPY" },

    /* 12. POWER MANAGEMENT (tbl=427, dgrp=0x12D, parent_val=0x20..0x23) */
    { PARENT_POWER_MGMT,  3, 0, 0x20, 220, 0x807, 0u, 0u, "SYSTEM TURBO",      "STOCK UI/MATH/AF/CAPTURE TURBO" },
    /* Listed under PLAYBACK. The old FAST WAKE CACHE had nothing to do: stock already skips that read. */
    { PARENT_PLAYBACK, 2, 0, 0x00, 156, 0x808, 0u, 0u, "RAW CONV. PREVIEW", "FAST WITH CLARITY" },
    { PARENT_USER_SETUP,  2, 0, 0x22, 225, 0x809, 0u, 0u, "SENSOR CLEAN 2X",  "CLEAN NOW RUNS TWICE" },
    { PARENT_POWER_MGMT,  2, 0, 0x23, 228, 0x80A, 0u, 0u, "RUNTIME MEM GUARD", "REAL-TIME MEMORY & BKUP GUARD" },
    { PARENT_POWER_MGMT,  2, 0, 0x24, 230, 0x80B, 0u, 0u, "SOFT SLEEP",        "DRAM-PRESERVING SOFT SLEEP" },
    { PARENT_IQ,    3, 0, 0x00, 256, 0x80C, 0u, 0u, "COLOUR PIPELINE",   "COLOUR PIPELINE" }
};

static const ProOptDesc k_pro_dr_opts[PRO_DR_VAL_COUNT] = {
    { "DR800",      "DR800 AT ISO 800+" },
    { "DR800 AUTO", "AUTO DR800 HIGHLIGHT PROTECT" }
};
static const ProOptDesc k_pro_drp_opts[PRO_DRP_VAL_COUNT] = {
    { "AREA",       "AREA OPTIMAL" },
    { "AREA+",      "AREA OPTIMAL STRONG" }
};
extern const ProOptDesc k_pro_skin_opts[PRO_SKIN_VAL_COUNT]; /* read by the packer */
const ProOptDesc k_pro_skin_opts[PRO_SKIN_VAL_COUNT] = {
    { "PRO",        "SMOOTHER THAN STRONG" }
};
static const ProOptDesc k_pro_raw_rec_opts[PRO_RAW_REC_VAL_COUNT] = {
    { "SMALL", "SMALL" },
    { "FAST", "FAST" }
};

/* Stock movie selector uses a rail, a small badge, and a plain detail.
 * Bit rate has text in both w2 and w3. The third pixel mode stays hidden. */
typedef struct {
    const char *detail;
    uint32_t rail, badge, tile;
} ProMovieChoice;
static const ProMovieChoice k_pro_mov_pix_opts[PRO_MOV_PIX_VAL_COUNT] = {
    { "3840 x 2880", PRO_RAIL_PIXEL,     0xFF000CF4u, PRO_Q_PIXEL },
    { "2880 x 2160", PRO_RAIL_PIXEL + 1, 0xFF000CF5u, PRO_Q_PIXEL + 1 },
    { "3840 x 2160", 0, 0xFF000CF6u, 0 }
};
static const ProMovieChoice k_pro_mov_fps_opts[PRO_MOV_FPS_VAL_COUNT] = {
    { UI_RATE_75,  PRO_RAIL_FPS,     PRO_FPS_SMALL,     PRO_Q_FPS },
    { UI_RATE_120, PRO_RAIL_FPS + 1, PRO_FPS_SMALL + 1, PRO_Q_FPS + 1 }
};
static const ProMovieChoice k_pro_mov_br_opts[PRO_MOV_BR_VAL_COUNT] = {
    { UI_BR_500 "Mbps", 0, 0, PRO_Q_BR },
    { UI_BR_600 "Mbps", 0, 0, PRO_Q_BR + 1 },
    { UI_BR_720 "Mbps", 0, 0, PRO_Q_BR + 2 },
    { UI_BR_50 "Mbps*", 0, 0, PRO_Q_BR + 3 },
    { UI_BR_75 "Mbps",  0, 0, PRO_Q_BR + 4 }
};

/* Order of the added rows on screen, read by the packer too. Each menu lists its own rows
 * from this list, each after the stock row that pro_menu_places.h names. The settings in pro_menu_fold.h have
 * no row. Nor have EXT_SHUTTER, a choice of BULB_TIMER, and STARLIGHT_MODE, a choice of DARK MENU. */
static const uint8_t k_pro_order[] __attribute__((used)) = {
    PRO_MENU_LIVE_ND,
    PRO_MENU_COLOUR_PIPELINE,
    PRO_MENU_PRO_JPEG_HDR, PRO_MENU_CUSTOM_3D_LUT, PRO_MENU_CUSTOM_RECIPES, PRO_MENU_ASYNC_CLARITY,
    PRO_MENU_ADAPTED_LENSES,
    PRO_MENU_CANON_MF_GUIDE, PRO_MENU_SNAP_FOCUS,
    PRO_MENU_BULB_TIMER, PRO_MENU_DUAL_GAIN_ISO, PRO_MENU_LIVE_GND,
    PRO_MENU_FOCUS_STACK, PRO_MENU_IBIS_HORIZON, PRO_MENU_ES_FAST_PRESHOT,
    PRO_MENU_PIXEL_SHIFT_SETTLE,
    PRO_MENU_FLOG2_GAMUT, PRO_MENU_SHUTTER_ANGLE, PRO_MENU_SYNCHRO_SCAN,
    PRO_MENU_ANAMORPHIC_DESQ, PRO_MENU_AUDIO_PRO_DSP, PRO_MENU_TIMECODE,
    PRO_MENU_FAST_RAW_PREV, PRO_MENU_HDR_HEIF, PRO_MENU_PB_FOCUS_POINT,
    PRO_MENU_DISPLAY_PROFILE, PRO_MENU_REAR_LCD_REFRESH, PRO_MENU_CINEMA_SCOPES, PRO_MENU_LEVEL_TELEM_HUD,
    PRO_MENU_STABILITY_TARGET, PRO_MENU_SURROUND_VIEW, PRO_MENU_LEICA_KEYSTONE, PRO_MENU_DIRECTORS_PIP,
    PRO_MENU_GLASS_EFFECT, PRO_MENU_TOP_LCD_PRO_HUD,
    PRO_MENU_PRO_FN_SHORTCUTS,
#ifdef PRO_USB_DIAGNOSTICS
    PRO_MENU_USB_DIAG,
#endif
    PRO_MENU_USBC_TETHER_UVC, PRO_MENU_SAFE_PWR_CLEAN, PRO_MENU_SOFT_SLEEP
};

/* Entries that are not saved values of their row, read by the packer too.
 * PRO_JOINED + v: choice v of the setting folded into this row (joined_menu).
 * PRO_BLOCKED + menu: never listed. The greyed row shows it as its value, to say what is on. */
#define PRO_JOINED  0x10u
#define PRO_BLOCKED 0x40u
/* PRO_REFUSED + reason: never listed. A row with files from the card shows it while a file is read (LOADING), and
 * after one was refused, until the next choice in the row. The reasons are in pro_card_load.h. */
#define PRO_REFUSED 0x80u
#define PRO_NO_MENU 0xFFu
typedef struct {
    uint8_t menu, value;
    uint8_t before;          /* listed before this value, 0xFF = last */
    uint8_t pad;
    const char *short_label, *long_label;
} ProExtraChoice;
#define BY_DRIVE 0x3Bu /* a drive mode that LIVE GND does not take */
#define BY_PRE   0x3Cu /* the pre-shoot drive of ES FAST / PRE-SHOT */
#define BY_F_LOG 0x3Eu /* stock F-Log and HLG recording, after the last setting number */
#define BY_HLG   0x3Fu
#define BY_NO_F_LOG 0x3Du /* a log profile, and F-LOG is off */
_Static_assert(PRO_DGRP_COUNT <= BY_DRIVE, "no setting has these numbers");
#define BLOCKED(row, by, text) { PRO_MENU_##row, PRO_BLOCKED + PRO_MENU_##by, 0xFFu, 0u, text, text }
#define REFUSED(row, reason, text) { PRO_MENU_##row, PRO_REFUSED + PRO_CARD_##reason, 0xFFu, 0u, text, text }
#define CARD_ROW(row) REFUSED(row, NO_CARD, "NO CARD"), REFUSED(row, NO_FILE, "NO FILE"), REFUSED(row, BAD_SIZE, "BAD SIZE"), \
    REFUSED(row, BAD_FILE, "BAD FILE"), REFUSED(row, CUT_OFF, "CUT OFF"), REFUSED(row, IO_ERROR, "IO ERROR"), \
    REFUSED(row, BUSY, "BUSY"), REFUSED(row, LOADING, "LOADING")
static const ProExtraChoice k_pro_extra[] __attribute__((used)) = {
    { PRO_MENU_BULB_TIMER, PRO_JOINED + 1u, 6u, 0u, "20 MIN", "20 MIN (IN BULB)" },
    { PRO_MENU_BULB_TIMER, PRO_JOINED + 2u, 0xFFu, 0u, "40 MIN", "40 MIN (IN BULB)" },
    { PRO_MENU_BULB_TIMER, PRO_JOINED + 3u, 0xFFu, 0u, "60 MIN", "60 MIN (IN BULB)" },
    { PRO_MENU_GLASS_EFFECT, PRO_JOINED + 1u, 0xFFu, 0u, "STAR", "STARLIGHT MODE" },
    /* On the bar of a Drive mode that another setting keeps from working, in place of its values. */
#ifndef PRO_SAVED_SERIES
    { PRO_MENU_LIVE_ND, PRO_BLOCKED + PRO_MENU_ES_FAST_PRESHOT, 0xFFu, 0u, "PRE", "TURN PRESHOT OFF" },
    { PRO_MENU_LIVE_ND, PRO_BLOCKED + PRO_MENU_BULB_TIMER, 0xFFu, 0u, "BULB", "TURN BULB TIMER OFF" },
#endif
    BLOCKED(LIVE_GND, LIVE_ND, "ND ON"), BLOCKED(LIVE_GND, DRIVE_SW_DGO, "MERGE"),
    BLOCKED(LIVE_GND, FOCUS_STACK, "STACK"), BLOCKED(LIVE_GND, STAR_TRAILS, "TRAILS"),
    BLOCKED(LIVE_GND, ES_FAST_PRESHOT, "ES FAST"), BLOCKED(ES_FAST_PRESHOT, LIVE_GND, "GND ON"),
    { PRO_MENU_LIVE_GND, PRO_BLOCKED + BY_PRE,   0xFFu, 0u, "PRE", "PRE" },
    { PRO_MENU_LIVE_GND, PRO_BLOCKED + BY_DRIVE, 0xFFu, 0u, "DRIVE", "DRIVE" },
    BLOCKED(FOCUS_STACK, LIVE_ND, "ND ON"), BLOCKED(FOCUS_STACK, LIVE_GND, "GND ON"),
    BLOCKED(FOCUS_STACK, DRIVE_SW_DGO, "MERGE"), BLOCKED(FOCUS_STACK, STAR_TRAILS, "TRAILS"),
    BLOCKED(BULB_TIMER, LIVE_ND, "ND ON"),
    { PRO_MENU_FLOG2_GAMUT, PRO_BLOCKED + BY_NO_F_LOG, 0xFFu, 0u, "NO F-LOG", "NEEDS F-LOG" },
    { PRO_MENU_FLOG2_GAMUT, PRO_BLOCKED + BY_F_LOG, 0xFFu, 0u, "F-LOG", "F-LOG" },
    { PRO_MENU_FLOG2_GAMUT, PRO_BLOCKED + BY_HLG,   0xFFu, 0u, "HLG ON", "HLG ON" },
    BLOCKED(CUSTOM_3D_LUT, FLOG2_GAMUT, "LOG ON"), BLOCKED(FLOG2_GAMUT, CUSTOM_3D_LUT, "LOOK"),
    BLOCKED(SHUTTER_ANGLE, SYNCHRO_SCAN, "SCAN"), BLOCKED(SYNCHRO_SCAN, SHUTTER_ANGLE, "ANGLE"),
    CARD_ROW(CUSTOM_3D_LUT), CARD_ROW(CUSTOM_RECIPES), CARD_ROW(ADAPTED_LENSES), CARD_ROW(FLOG2_GAMUT),
};
#define PRO_EXTRA_COUNT (sizeof(k_pro_extra) / sizeof(k_pro_extra[0]))

static inline uint32_t joined_menu(uint32_t row) {
    return row == PRO_MENU_BULB_TIMER ? PRO_MENU_EXT_SHUTTER : row == PRO_MENU_GLASS_EFFECT ? PRO_MENU_STARLIGHT_MODE : PRO_NO_MENU;
}

/* 2 Pro modes appended directly to PIXEL SHIFT (tbl=117, 5 stock + 2 Pro = 7 <= 7 icon cap!) */
/* =========================================================================
 * Static RAM Pools (.pro_menu_tables at 0x00860000..0x0087FFFF)
 * ========================================================================= */

#define CAP_DRIVE        13u /*  8 stock +  4 Pro + 1 sentinel */
#define CAP_PIXEL_SHIFT   8u /*  5 stock +  2 Pro + 1 sentinel (7 <= 7 icon cap!) */
#define CAP_IQ           34u /* 24 stock +  9 Pro + 1 sentinel */
#define CAP_AFMF         (22u + AFOPT_COUNT) /* 18 stock +  3 Pro + AF options + 1 sentinel */
#define CAP_SHOOTING     28u /* 15 stock + 11 Pro + 1 sentinel, 1 free */
#define CAP_FLASH         8u /*  6 stock +  1 Pro + 1 sentinel */
#define CAP_MOVIE        29u /* 21 stock +  7 Pro + 1 sentinel */
#define CAP_AUDIO        10u /*  7 stock +  2 Pro + 1 sentinel */
#ifdef PRO_FEATURE_TESTS
#define CAP_PLAYBACK     (22u + TRIAL_GROUPS)
#else
#define CAP_PLAYBACK     22u /* 18 stock +  3 Pro + 1 sentinel */
#endif
#define CAP_SCREEN_SETUP 39u /* 26 stock + 12 Pro + 1 sentinel */
#define CAP_BUTTON_DIAL  21u /* 18 stock +  2 Pro + 1 sentinel */
#define CAP_CONNECTION   10u /*  7 stock +  2 Pro + 1 sentinel */
#define CAP_POWER_MGMT   11u /*  5 stock +  5 Pro + 1 sentinel */
#define CAP_FS_SETTINGS  20u /* 13 stock +  6 Pro + 1 sentinel (shared by 0x0153A8C8 & 0x0153A8E8!) */
#define CAP_FS_FN_QUICK  20u /* 13 stock +  6 Pro + 1 sentinel (0x0150F970) */
#define CAP_FS_QMENU     26u /* 19 stock +  6 Pro + 1 sentinel (0x0152A138) */
#define CAP_FACE_EYE      8u /*  2 stock +  5 Pro + 1 sentinel (shared by 0x01533060 & 0x01533080!) */
#define CAP_FACE_EYE_FN   8u /*  2 stock +  5 Pro + 1 sentinel (0x0150DE68, Fn/Quick) */
#define CAP_DRIVE_ALT    13u /*  8 stock +  4 Pro + 1 sentinel (0x014FB668, MENU -> DRIVE SETTING) */
#define CAP_DRANGE_SET    7u /*  4 stock +  2 Pro + 1 sentinel (shared 0x01537120 & 0x01537140) */
#define CAP_DRANGE_FN     7u /*  4 stock +  2 Pro + 1 sentinel (0x0150D5E8) */
#define CAP_DRANGE_Q      7u /*  4 stock +  2 Pro + 1 sentinel (0x01528488) */
#define CAP_DRP_SET       7u /*  4 stock +  2 Pro + 1 sentinel (shared 0x01558C20 & 0x01558C40) */
#define CAP_DRP_FN        7u /*  4 stock +  2 Pro + 1 sentinel (0x015130C0) */
#define CAP_DRP_Q         7u /*  4 stock +  2 Pro + 1 sentinel (0x0152F978) */
#define CAP_SKIN_SET      5u /*  3 stock +  1 Pro + 1 sentinel (shared 0x01554960 & 0x01554980) */
#define CAP_SKIN_FN       5u /*  3 stock +  1 Pro + 1 sentinel (0x01511FE0) */
#define CAP_SKIN_Q        5u /*  3 stock +  1 Pro + 1 sentinel (0x0152E9B8) */
#define CAP_RAW_REC       6u /*  3 stock +  2 Pro + 1 sentinel (0x015533D8) */
#define CAP_RAW_BIT       6u /*  2 stock +  3 Pro + 1 sentinel (0x01553230) */
#define CAP_TOUCH_SET     7u /*  5 stock +  1 Pro + 1 sentinel (0x01582A28) */
#define CAP_MOV_BITRATE  10u /*  4 stock +  5 Pro + 1 sentinel (0x0154F150) */
#define CAP_MOV_BITRATE_Q 10u /* 4 stock +  5 Pro + 1 sentinel (0x0152C348) */
#define CAP_MOV_AFMF     13u /* 12 stock +  0 Pro + 1 sentinel (0x01517E20, relabel row 4) */
#define CAP_MOV_FE        8u /*  2 stock +  5 Pro + 1 sentinel (shared 0x01533020 & 0x01533040) */
#define CAP_MOV_FE_FN     8u /*  2 stock +  5 Pro + 1 sentinel (0x0150DE48, Movie Fn/Quick) */
#define CAP_MF_ASSIST     8u /*  4 stock +  3 Pro + 1 sentinel (shared 0x0154ED08 & 0x0154ED28) */
#define CAP_MOV_MF_ASSIST 6u /*  2 stock +  3 Pro + 1 sentinel (shared 0x0154E790 & 0x0154E7B0) */
#define CAP_MOV_PIXEL     8u /*  4 stock +  3 Pro + 1 sentinel (0x0154F510) */
#define CAP_MOV_PIXEL_Q   8u /*  4 stock +  3 Pro + 1 sentinel (0x0152C628) */
#define CAP_MOV_FPS       9u /*  6 stock +  2 Pro + 1 sentinel (0x0154F2F8) */
#define CAP_MOV_FPS_Q     9u /*  6 stock +  2 Pro + 1 sentinel (0x0152C4F0) */
#define CAP_MOV_FMT       6u /*  3 stock +  2 Pro + 1 sentinel (shared 0x0154EFF8 & 0x0154F018) */

#define CAP_CONV_FILM    22u /* 19 stock +  2 Pro + 1 sentinel (0x01522C10) */

#define CAP_TIME_CODE     7u /*  5 stock +  1 Pro + 1 sentinel (0x0151A420) */
#define CAP_USER_SETUP   13u /* 11 stock +  1 Pro + 1 sentinel (0x017DC984) */

#define PARENT_POOL_CAP  (CAP_TIME_CODE + CAP_USER_SETUP + CAP_CONV_FILM + CAP_DRIVE + CAP_PIXEL_SHIFT + CAP_IQ + CAP_AFMF + \
                          CAP_SHOOTING + CAP_FLASH + CAP_MOVIE + CAP_AUDIO + \
                          CAP_PLAYBACK + CAP_SCREEN_SETUP + CAP_BUTTON_DIAL + \
                          CAP_CONNECTION + CAP_POWER_MGMT + \
                          CAP_FS_SETTINGS + CAP_FS_FN_QUICK + CAP_FS_QMENU + \
                          CAP_FACE_EYE + CAP_FACE_EYE_FN + CAP_DRIVE_ALT + \
                          CAP_DRANGE_SET + CAP_DRANGE_FN + CAP_DRANGE_Q + \
                          CAP_DRP_SET + CAP_DRP_FN + CAP_DRP_Q + \
                          CAP_SKIN_SET + CAP_SKIN_FN + CAP_SKIN_Q + \
                          CAP_RAW_REC + CAP_RAW_BIT + CAP_TOUCH_SET + \
                          CAP_MOV_BITRATE + CAP_MOV_BITRATE_Q + \
                          CAP_MOV_AFMF + CAP_MOV_FE + CAP_MOV_FE_FN + \
                          CAP_MF_ASSIST + CAP_MOV_MF_ASSIST + \
                          CAP_MOV_PIXEL + CAP_MOV_PIXEL_Q + \
                          CAP_MOV_FPS + CAP_MOV_FPS_Q + CAP_MOV_FMT + \
                          CAP_FS_SETTINGS + CAP_FS_FN_QUICK + CAP_FS_QMENU)

#define CHILD_POOL_CAP   (PRO_TOTAL_CHILD_OPTS + PRO_DGRP_COUNT + PRO_EXTRA_COUNT)

/*
 * Permanent .pro_menu_tables (0x00860000..0x0087FFFF, 128 KiB cap — shared across A/B swaps!):
 *   - g_parent_entries, g_parent_props (pointed to by redirected stock MenuTables)
 *   - g_child_tables, g_child_entries, g_child_props (pointed to by parent sub_tbl!)
 *   - g_parent_backups (uninstall / already-installed metadata)
 *   - g_menu_str_pool + g_menu_str_used (interned ASCII labels -> ZERO Slot A/B ptrs in menu_arena!)
 *
 * Persistent .pro_shared_state (NOLOAD @ 0x0089A000..0x0089EFFF, 20 KiB):
 *   - g_pro_menu_state + g_pro_menu_state_lock (survives EVERY A->B->A live swap!)
 */
#define PRO_MENU_STR_POOL_CAP  12288u
#define PRO_MENU_ARENA_CAP     0x00020000u /* 128 KiB (0x00860000..0x0087FFFF; 0x00880000..0x0088FFFF = 2x32 KiB LUT) */

#if defined(__arm__)
#define PRO_MENU_TABLES_SEC __attribute__((section(".pro_menu_tables"), aligned(8)))
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE    __attribute__((section(".pro_shared_state"), aligned(8)))
#endif
#else
#define PRO_MENU_TABLES_SEC
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE
#endif
#endif

#define PRO_SUBJ_ICON_DGRP_BASE  0x0828u /* 0x828..0x82B, after the autofocus options: read-only Subject icon child tables */
#define PRO_SUBJ_ICON_TID_BASE   0x0280u

static inline uint32_t is_subj_icon_dgrp(uint16_t disp_grp) {
    return (disp_grp >= PRO_SUBJ_ICON_DGRP_BASE &&
            disp_grp < (PRO_SUBJ_ICON_DGRP_BASE + PRO_SUBJ_ROWS)) ? 1u : 0u;
}

static FujiMenuEntry     g_parent_entries[PARENT_POOL_CAP]            PRO_MENU_TABLES_SEC;
static FujiMenuItemProps g_parent_props[PARENT_POOL_CAP]              PRO_MENU_TABLES_SEC;
static FujiMenuTable     g_child_tables[PRO_DGRP_COUNT]               PRO_MENU_TABLES_SEC;
static uint32_t          g_fold_space[72u * 14u]              PRO_MENU_TABLES_SEC; /* lists of pro_menu_fold.h, filled by the packer */
static FujiMenuTable     g_drive_menu_tables[PRO_DRV_VAL_COUNT]       PRO_MENU_TABLES_SEC; /* the bars once more, under MENU */
static FujiMenuTable     g_subj_icon_tables[PRO_SUBJ_ROWS]            PRO_MENU_TABLES_SEC;
static FujiMenuEntry     g_subj_icon_entries[PRO_SUBJ_ROWS * 2u]      PRO_MENU_TABLES_SEC;
static FujiMenuItemProps g_subj_icon_props[PRO_SUBJ_ROWS * 2u]        PRO_MENU_TABLES_SEC;
static FujiMenuEntry     g_child_entries[CHILD_POOL_CAP]      PRO_MENU_TABLES_SEC;
static FujiMenuItemProps g_child_props[CHILD_POOL_CAP]        PRO_MENU_TABLES_SEC;
static ProParentBackup   g_parent_backups[PARENT_COUNT]       PRO_MENU_TABLES_SEC;
static char              g_menu_str_pool[PRO_MENU_STR_POOL_CAP] PRO_MENU_TABLES_SEC;
static uint32_t          g_menu_str_used                      PRO_MENU_TABLES_SEC;

_Static_assert(sizeof(g_parent_entries) + sizeof(g_parent_props) +
               sizeof(g_subj_icon_tables) + sizeof(g_subj_icon_entries) + sizeof(g_subj_icon_props) +
               sizeof(g_child_tables) + sizeof(g_fold_space) + sizeof(g_drive_menu_tables) + sizeof(g_child_entries) +
               sizeof(g_child_props) + sizeof(g_parent_backups) +
               sizeof(g_menu_str_pool) + sizeof(g_menu_str_used) <= PRO_MENU_ARENA_CAP,
               ".pro_menu_tables must fit strictly inside 128 KiB (0x00860000..0x0087FFFF)");

/* Global RAM-only Pro menu state in NOLOAD .pro_shared_state (survives A/B swaps!) */
ProNativeMenuState g_pro_menu_state PRO_SHARED_STATE;
static uint32_t    g_pro_menu_state_lock PRO_SHARED_STATE;

/* Slot-local 1-shot latch (lives in regular .bss -> +0 B .pro_shared_state!) */

/* Fixed tail bytes inside .pro_shared_state (past 0x0089A768 legacy end)
 * so zero existing shared-state symbols shift during live USB-C ab-reload. */
#if defined(__arm__)
#define PRO_FSIM_LAST_BASE_PTR ((volatile uint8_t *)0x0089A780u)
#define PRO_VID_BR_MODE_PTR    ((volatile uint8_t *)0x0089E100u)
#define PRO_MOV_PIX_MODE_PTR   ((volatile uint8_t *)0x0089E101u)
#define PRO_MOV_FPS_MODE_PTR   ((volatile uint8_t *)0x0089E102u)
#define PRO_MOV_FMT_MODE_PTR   ((volatile uint8_t *)0x0089E103u)
#else
static uint8_t g_fsim_last_stock_base_host;
static uint8_t g_vid_br_mode_host;
static uint8_t g_mov_pix_mode_host;
static uint8_t g_mov_fps_mode_host;
static uint8_t g_mov_fmt_mode_host;
#define PRO_FSIM_LAST_BASE_PTR (&g_fsim_last_stock_base_host)
#define PRO_VID_BR_MODE_PTR    (&g_vid_br_mode_host)
#define PRO_MOV_PIX_MODE_PTR   (&g_mov_pix_mode_host)
#define PRO_MOV_FPS_MODE_PTR   (&g_mov_fps_mode_host)
#define PRO_MOV_FMT_MODE_PTR   (&g_mov_fmt_mode_host)
#endif

static inline void pro_menu_dmb_sy(void) {
#if defined(__arm__)
    __asm__ volatile("dmb sy" ::: "memory");
#endif
}

/* =========================================================================
 * Freestanding Memory Helpers (Zero libc, Zero VFP/NEON)
 * ========================================================================= */

static void pro_zero_u32(uint32_t *dst, uint32_t words) {
    for (uint32_t i = 0; i < words; i++) {
        dst[i] = 0u;
    }
}

static void pro_fill_props_sentinel(FujiMenuItemProps *p) {
    for (uint32_t i = 0; i < 12u; i++) {
        p->w[i] = FUJI_PROPS_SENTINEL_WORD;
    }
}

static void pro_copy_props(FujiMenuItemProps *dst, const FujiMenuItemProps *src) {
    for (uint32_t i = 0; i < 12u; i++) {
        dst->w[i] = src->w[i];
    }
}

static uint32_t pro_cstr_len(const char *s) {
    uint32_t n = 0u;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static uint32_t pro_cstr_eq(const char *a, const char *b, uint32_t len) {
    for (uint32_t i = 0u; i < len; i++) {
        if (a[i] != b[i]) return 0u;
    }
    return a[len] == '\0' ? 1u : 0u;
}

/* Copy ASCII label into permanent .pro_menu_tables pool (deduped) so menu_arena.bin
 * holds ZERO pointers into Slot A / Slot B .rodata! */
static const char *menu_intern_str(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    uint32_t len = pro_cstr_len(s);
    uint32_t used = g_menu_str_used;
    uint32_t off = 0u;
    while (off < used) {
        const char *cand = &g_menu_str_pool[off];
        uint32_t clen = pro_cstr_len(cand);
        if (clen == len && pro_cstr_eq(cand, s, len)) {
            return cand;
        }
        off += clen + 1u;
    }
    if (len + 1u > (PRO_MENU_STR_POOL_CAP - used)) {
        return s;
    }
    char *dst = &g_menu_str_pool[used];
    for (uint32_t i = 0u; i <= len; i++) {
        dst[i] = s[i];
    }
    g_menu_str_used = used + len + 1u;
    return dst;
}

static inline uint32_t menu_intern_u32(const char *s) {
    return (uint32_t)(uintptr_t)menu_intern_str(s);
}

static void pro_menu_ensure_state_init(void) {
    if (__builtin_expect(
            __atomic_load_n(&g_pro_menu_state.magic, __ATOMIC_ACQUIRE) == PRO_MENU_STATE_MAGIC,
            1)) {
        return;
    }
    uint32_t exp = 0u;
    uint32_t got = 0u;
    for (uint32_t spin = 0u; spin < 64u; spin++) {
        if (__atomic_compare_exchange_n(&g_pro_menu_state_lock, &exp, 1u, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            got = 1u;
            break;
        }
        exp = 0u;
        if (__atomic_load_n(&g_pro_menu_state.magic, __ATOMIC_ACQUIRE) == PRO_MENU_STATE_MAGIC) {
            return;
        }
    }
    if (!got) {
        return;
    }
    if (g_pro_menu_state.magic != PRO_MENU_STATE_MAGIC) {
        pro_zero_u32((uint32_t *)(void *)&g_pro_menu_state,
                     (uint32_t)(sizeof(g_pro_menu_state) / 4u));
        for (uint32_t m = 0u; m < PRO_VALUE_COUNT; m++) {
            g_pro_menu_state.values[m] = k_pro_menus[m].default_val;
        }
        if (g_parent_backups[0].table_addr != 0u) {
            g_pro_menu_state.installed = 1u;
        }
        if (gfx_pro_tc_set_menu_mode) gfx_pro_tc_set_menu_mode(0u);
        gfx_pro_ui_theme_init();
        pro_menu_dmb_sy();
        __atomic_store_n(&g_pro_menu_state.magic, PRO_MENU_STATE_MAGIC, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_pro_menu_state_lock, 0u, __ATOMIC_RELEASE);
}

static void pro_clean_dcache_range(uintptr_t start, uint32_t len) {
    if (len == 0u) return;
#if defined(__arm__)
    uintptr_t addr = start & ~(uintptr_t)63u;
    uintptr_t end  = start + len;
    __asm__ volatile("dmb sy" ::: "memory");
    while (addr < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(addr) : "memory");
        addr += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)start;
#endif
}

/* =========================================================================
 * Parent Table Descriptor Metadata
 * ========================================================================= */

typedef struct {
    uint32_t table_addr;
    uint16_t pool_offset;
    uint16_t pool_cap;
    uint32_t header_msg_id;
    uint8_t  expected_root;
    uint8_t  expected_kind;
    uint16_t expected_dgrp;
} ProParentSpec;

#define OFF_DRIVE        0u
#define OFF_PIXEL_SHIFT  (OFF_DRIVE + CAP_DRIVE)
#define OFF_IQ           (OFF_PIXEL_SHIFT + CAP_PIXEL_SHIFT)
#define OFF_AFMF         (OFF_IQ + CAP_IQ)
#define OFF_SHOOTING     (OFF_AFMF + CAP_AFMF)
#define OFF_FLASH        (OFF_SHOOTING + CAP_SHOOTING)
#define OFF_MOVIE        (OFF_FLASH + CAP_FLASH)
#define OFF_AUDIO        (OFF_MOVIE + CAP_MOVIE)
#define OFF_PLAYBACK     (OFF_AUDIO + CAP_AUDIO)
#define OFF_SCREEN_SETUP (OFF_PLAYBACK + CAP_PLAYBACK)
#define OFF_BUTTON_DIAL  (OFF_SCREEN_SETUP + CAP_SCREEN_SETUP)
#define OFF_CONNECTION   (OFF_BUTTON_DIAL + CAP_BUTTON_DIAL)
#define OFF_POWER_MGMT   (OFF_CONNECTION + CAP_CONNECTION)
#define OFF_FS_SETTINGS  (OFF_POWER_MGMT + CAP_POWER_MGMT)
#define OFF_FS_FN_QUICK  (OFF_FS_SETTINGS + CAP_FS_SETTINGS)
#define OFF_FS_QMENU     (OFF_FS_FN_QUICK + CAP_FS_FN_QUICK)
#define OFF_FACE_EYE     (OFF_FS_QMENU + CAP_FS_QMENU)
#define OFF_FACE_EYE_FN  (OFF_FACE_EYE + CAP_FACE_EYE)
#define OFF_DRIVE_ALT    (OFF_FACE_EYE_FN + CAP_FACE_EYE_FN)
#define OFF_DRANGE_SET   (OFF_DRIVE_ALT + CAP_DRIVE_ALT)
#define OFF_DRANGE_FN    (OFF_DRANGE_SET + CAP_DRANGE_SET)
#define OFF_DRANGE_Q     (OFF_DRANGE_FN + CAP_DRANGE_FN)
#define OFF_DRP_SET      (OFF_DRANGE_Q + CAP_DRANGE_Q)
#define OFF_DRP_FN       (OFF_DRP_SET + CAP_DRP_SET)
#define OFF_DRP_Q        (OFF_DRP_FN + CAP_DRP_FN)
#define OFF_SKIN_SET     (OFF_DRP_Q + CAP_DRP_Q)
#define OFF_SKIN_FN      (OFF_SKIN_SET + CAP_SKIN_SET)
#define OFF_SKIN_Q       (OFF_SKIN_FN + CAP_SKIN_FN)
#define OFF_RAW_REC      (OFF_SKIN_Q + CAP_SKIN_Q)
#define OFF_RAW_BIT      (OFF_RAW_REC + CAP_RAW_REC)
#define OFF_TOUCH_SET    (OFF_RAW_BIT + CAP_RAW_BIT)
#define OFF_MOV_BITRATE  (OFF_TOUCH_SET + CAP_TOUCH_SET)
#define OFF_MOV_BITRATE_Q (OFF_MOV_BITRATE + CAP_MOV_BITRATE)
#define OFF_MOV_AFMF     (OFF_MOV_BITRATE_Q + CAP_MOV_BITRATE_Q)
#define OFF_MOV_FE       (OFF_MOV_AFMF + CAP_MOV_AFMF)
#define OFF_MOV_FE_FN    (OFF_MOV_FE + CAP_MOV_FE)
#define OFF_MF_ASSIST    (OFF_MOV_FE_FN + CAP_MOV_FE_FN)
#define OFF_MOV_MF_ASSIST (OFF_MF_ASSIST + CAP_MF_ASSIST)
#define OFF_MOV_PIXEL    (OFF_MOV_MF_ASSIST + CAP_MOV_MF_ASSIST)
#define OFF_MOV_PIXEL_Q  (OFF_MOV_PIXEL + CAP_MOV_PIXEL)
#define OFF_MOV_FPS      (OFF_MOV_PIXEL_Q + CAP_MOV_PIXEL_Q)
#define OFF_MOV_FPS_Q    (OFF_MOV_FPS + CAP_MOV_FPS)
#define OFF_MOV_FMT      (OFF_MOV_FPS_Q + CAP_MOV_FPS_Q)
/* The movie pickers have the same capacities as stills, but distinct stock
 * row pointers, titles and monochrome children. Only exact twins may alias. */
#define OFF_MOV_FS_SETTINGS (OFF_MOV_FMT + CAP_MOV_FMT)
#define OFF_MOV_FS_FN_QUICK (OFF_MOV_FS_SETTINGS + CAP_FS_SETTINGS)
#define OFF_MOV_FS_QMENU    (OFF_MOV_FS_FN_QUICK + CAP_FS_FN_QUICK)

#define OFF_CONV_FILM       (OFF_MOV_FS_QMENU + CAP_FS_QMENU)

#define OFF_TIME_CODE       (OFF_CONV_FILM + CAP_CONV_FILM)
#define OFF_USER_SETUP      (OFF_TIME_CODE + CAP_TIME_CODE)

_Static_assert(OFF_USER_SETUP + CAP_USER_SETUP == PARENT_POOL_CAP, "parent pool size mismatch");

static const ProParentSpec k_parent_specs[PARENT_COUNT] = {
    { FUJI_TBL_DRIVE_ADDR,        OFF_DRIVE,        CAP_DRIVE,        0u,
      3u,   13u, FUJI_DGRP_DRV_MENU },
    { FUJI_TBL_PIXEL_SHIFT_ADDR,  OFF_PIXEL_SHIFT,  CAP_PIXEL_SHIFT,  0u,
      3u,   13u, FUJI_DGRP_DRV_PIXEL_SHIFT },
    { FUJI_TBL_IQ_ADDR,           OFF_IQ,           CAP_IQ,           FUJI_MSG_HDR_IQ,
      93u,   0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_AFMF_ADDR,         OFF_AFMF,         CAP_AFMF,         FUJI_MSG_HDR_AFMF,
      94u,   0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_SHOOTING_ADDR,     OFF_SHOOTING,     CAP_SHOOTING,     FUJI_MSG_HDR_SHOOTING,
      95u,   0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_FLASH_ADDR,        OFF_FLASH,        CAP_FLASH,        FUJI_MSG_HDR_FLASH,
      96u,   0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_MOVIE_ADDR,        OFF_MOVIE,        CAP_MOVIE,        FUJI_MSG_HDR_MOVIE,
      100u,  0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_AUDIO_ADDR,        OFF_AUDIO,        CAP_AUDIO,        FUJI_MSG_HDR_AUDIO,
      103u,  0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_PLAYBACK_ADDR,     OFF_PLAYBACK,     CAP_PLAYBACK,     FUJI_MSG_HDR_PLAYBACK,
      107u,  0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_SCREEN_SETUP_ADDR, OFF_SCREEN_SETUP, CAP_SCREEN_SETUP, FUJI_MSG_HDR_SCREEN_SETUP,
      144u,  8u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_BUTTON_DIAL_ADDR,  OFF_BUTTON_DIAL,  CAP_BUTTON_DIAL,  FUJI_MSG_HDR_BUTTON_DIAL,
      145u,  8u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_CONNECTION_ADDR,   OFF_CONNECTION,   CAP_CONNECTION,   FUJI_MSG_HDR_CONNECTION,
      148u,  8u, FUJI_DGRP_CONN },
    { FUJI_TBL_POWER_MGMT_ADDR,   OFF_POWER_MGMT,   CAP_POWER_MGMT,   FUJI_MSG_HDR_POWER_MGMT,
      146u,  8u, FUJI_DGRP_POWER },
    /* 4 Native Film Simulation MenuTables (0x0153A8E8 shares 0x0153A8C8's pool!) */
    { FUJI_TBL_FS_SETTINGS_ADDR,  OFF_FS_SETTINGS,  CAP_FS_SETTINGS,  FUJI_MSG_HDR_FILM_SIM,
      93u,   3u, FUJI_DGRP_FILM_SIM },
    { FUJI_TBL_FS_MYMENU_ADDR,    OFF_FS_SETTINGS,  CAP_FS_SETTINGS,  FUJI_MSG_HDR_FILM_SIM,
      93u,   3u, FUJI_DGRP_FILM_SIM },
    { FUJI_TBL_FS_FN_QUICK_ADDR,  OFF_FS_FN_QUICK,  CAP_FS_FN_QUICK,  FUJI_MSG_HDR_FILM_SIM,
      20u,   3u, FUJI_DGRP_FILM_SIM },
    { FUJI_TBL_FS_QMENU_ADDR,     OFF_FS_QMENU,     CAP_FS_QMENU,     0u,
      4u,    2u, FUJI_DGRP_FILM_SIM },
    /* 3 Native Face/Eye -> Subject Detection MenuTables (0x01533080 shares 0x01533060's pool!) */
    { FUJI_TBL_FACE_EYE_ADDR,     OFF_FACE_EYE,     CAP_FACE_EYE,     0u,
      130u,  8u, FUJI_DGRP_FACE_EYE },
    { FUJI_TBL_FACE_EYE_MYMENU_ADDR, OFF_FACE_EYE,  CAP_FACE_EYE,     0u,
      130u,  8u, FUJI_DGRP_FACE_EYE },
    { FUJI_TBL_FACE_EYE_FN_ADDR,  OFF_FACE_EYE_FN,  CAP_FACE_EYE_FN,  0u,
      32u,   3u, FUJI_DGRP_FACE_EYE },
    /* 2 Main-Menu DRIVE SETTING twins (0x014FB648 shares 0x015012A8's byte-identical pool!) */
    { FUJI_TBL_DRIVE_ALT_ADDR,    OFF_DRIVE_ALT,    CAP_DRIVE_ALT,    0u,
      3u,   13u, FUJI_DGRP_DRV_MENU },
    { FUJI_TBL_PS_ALT_ADDR,       OFF_PIXEL_SHIFT,  CAP_PIXEL_SHIFT,  0u,
      3u,   13u, FUJI_DGRP_DRV_PIXEL_SHIFT },
    /* 12 Native folded IQ tables (DYNAMIC RANGE, D RANGE PRIORITY, SMOOTH SKIN) */
    { FUJI_TBL_DRANGE_ADDR,       OFF_DRANGE_SET,   CAP_DRANGE_SET,   0u,
      93u,   0u, FUJI_DGRP_DRANGE },
    { FUJI_TBL_DRANGE_MYMENU_ADDR,OFF_DRANGE_SET,   CAP_DRANGE_SET,   0u,
      93u,   0u, FUJI_DGRP_DRANGE },
    { FUJI_TBL_DRANGE_FN_ADDR,    OFF_DRANGE_FN,    CAP_DRANGE_FN,    0u,
      17u,   3u, FUJI_DGRP_DRANGE },
    { FUJI_TBL_DRANGE_QMENU_ADDR, OFF_DRANGE_Q,     CAP_DRANGE_Q,     0u,
      4u,    2u, FUJI_DGRP_DRANGE },
    { FUJI_TBL_DRP_ADDR,          OFF_DRP_SET,      CAP_DRP_SET,      0u,
      93u,   0u, FUJI_DGRP_DRP },
    { FUJI_TBL_DRP_MYMENU_ADDR,   OFF_DRP_SET,      CAP_DRP_SET,      0u,
      93u,   0u, FUJI_DGRP_DRP },
    { FUJI_TBL_DRP_FN_ADDR,       OFF_DRP_FN,       CAP_DRP_FN,       0u,
      19u,   3u, FUJI_DGRP_DRP },
    { FUJI_TBL_DRP_QMENU_ADDR,    OFF_DRP_Q,        CAP_DRP_Q,        0u,
      4u,    2u, FUJI_DGRP_DRP },
    { FUJI_TBL_SKIN_ADDR,         OFF_SKIN_SET,     CAP_SKIN_SET,     0u,
      93u,   0u, FUJI_DGRP_SMOOTH_SKIN },
    { FUJI_TBL_SKIN_MYMENU_ADDR,  OFF_SKIN_SET,     CAP_SKIN_SET,     0u,
      93u,   0u, FUJI_DGRP_SMOOTH_SKIN },
    { FUJI_TBL_SKIN_FN_ADDR,      OFF_SKIN_FN,      CAP_SKIN_FN,      0u,
      25u,   3u, FUJI_DGRP_SMOOTH_SKIN },
    { FUJI_TBL_SKIN_QMENU_ADDR,   OFF_SKIN_Q,       CAP_SKIN_Q,       0u,
      4u,    2u, FUJI_DGRP_SMOOTH_SKIN },
    /* RAW RECORDING, RAW BIT DEPTH & TOUCH SCREEN SETTING */
    { FUJI_TBL_RAW_REC_ADDR,      OFF_RAW_REC,      CAP_RAW_REC,      0xB95u,
      122u,  4u, FUJI_DGRP_RAW_REC },
    { FUJI_TBL_RAW_BIT_ADDR,      OFF_RAW_BIT,      CAP_RAW_BIT,      0xB95u,
      122u,  4u, FUJI_DGRP_RAW_BIT },
    { FUJI_TBL_TOUCH_SET_ADDR,    OFF_TOUCH_SET,    CAP_TOUCH_SET,    0x933u,
      210u,  8u, FUJI_DGRP_TOUCH_SET },
    /* Native MOVIE BITRATE & Q-Menu BITRATE (50/100/200/400 + 500/600/720 Mbps) */
    { FUJI_TBL_MOV_BITRATE_ADDR,  OFF_MOV_BITRATE,  CAP_MOV_BITRATE,  0x981u,
      151u,  4u, FUJI_DGRP_MOVIE_BITRATE },
    { FUJI_TBL_MOV_BITRATE_Q_ADDR, OFF_MOV_BITRATE_Q, CAP_MOV_BITRATE_Q, 0xD3Fu,
      4u,    2u, FUJI_DGRP_MOVIE_BITRATE },
    /* Movie AF/MF tab + 3 Movie Subject Detection (dgrp=0x3FB) + 4 Still/Movie MF ASSIST (dgrp=0x55A/0x55B) */
    { FUJI_TBL_MOV_AFMF_ADDR,     OFF_MOV_AFMF,     CAP_MOV_AFMF,     FUJI_MSG_HDR_AFMF,
      102u,  0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_MOV_FACE_EYE_ADDR, OFF_MOV_FE,       CAP_MOV_FE,       0u,
      163u,  8u, FUJI_DGRP_MOV_FACE_EYE },
    { FUJI_TBL_MOV_FACE_EYE_MYMENU_ADDR, OFF_MOV_FE, CAP_MOV_FE,      0u,
      163u,  8u, FUJI_DGRP_MOV_FACE_EYE },
    { FUJI_TBL_MOV_FACE_EYE_FN_ADDR, OFF_MOV_FE_FN, CAP_MOV_FE_FN,    0u,
      33u,   3u, FUJI_DGRP_MOV_FACE_EYE },
    { FUJI_TBL_MF_ASSIST_ADDR,    OFF_MF_ASSIST,    CAP_MF_ASSIST,    0u,
      131u,  8u, FUJI_DGRP_MF_ASSIST },
    { FUJI_TBL_MF_ASSIST_MYMENU_ADDR, OFF_MF_ASSIST, CAP_MF_ASSIST,   0u,
      131u,  8u, FUJI_DGRP_MF_ASSIST },
    { FUJI_TBL_MOV_MF_ASSIST_ADDR, OFF_MOV_MF_ASSIST, CAP_MOV_MF_ASSIST, 0u,
      164u,  8u, FUJI_DGRP_MOV_MF_ASSIST },
    { FUJI_TBL_MOV_MF_ASSIST_MYMENU_ADDR, OFF_MOV_MF_ASSIST, CAP_MOV_MF_ASSIST, 0u,
      164u,  8u, FUJI_DGRP_MOV_MF_ASSIST },
    /* Native MOVIE MODE Col 1 (0x406), Col 2 (0x408), and FILE FORMAT (0x40D) */
    { FUJI_TBL_MOV_PIXEL_ADDR,    OFF_MOV_PIXEL,    CAP_MOV_PIXEL,    0x981u,
      151u,  4u, FUJI_DGRP_MOVIE_PIXEL },
    { FUJI_TBL_MOV_PIXEL_Q_ADDR,  OFF_MOV_PIXEL_Q,  CAP_MOV_PIXEL_Q,  0xD3Fu,
      4u,    2u, FUJI_DGRP_MOVIE_PIXEL },
    { FUJI_TBL_MOV_FPS_ADDR,      OFF_MOV_FPS,      CAP_MOV_FPS,      0x981u,
      151u,  4u, FUJI_DGRP_MOVIE_FPS },
    { FUJI_TBL_MOV_FPS_Q_ADDR,    OFF_MOV_FPS_Q,    CAP_MOV_FPS_Q,    0xD3Fu,
      4u,    2u, FUJI_DGRP_MOVIE_FPS },
    { FUJI_TBL_MOV_FMT_ADDR,      OFF_MOV_FMT,      CAP_MOV_FMT,      0xCA0u,
      152u, 11u, FUJI_DGRP_MOVIE_FMT },
    { FUJI_TBL_MOV_FMT_MYMENU_ADDR, OFF_MOV_FMT,    CAP_MOV_FMT,      0xCA0u,
      152u, 11u, FUJI_DGRP_MOVIE_FMT },
    { FUJI_TBL_MOV_FS_SETTINGS_ADDR, OFF_MOV_FS_SETTINGS, CAP_FS_SETTINGS, FUJI_MSG_HDR_MOV_FILM_SIM,
      101u, 3u, FUJI_DGRP_MOV_FILM_SIM },
    { FUJI_TBL_MOV_FS_MYMENU_ADDR, OFF_MOV_FS_SETTINGS, CAP_FS_SETTINGS, FUJI_MSG_HDR_MOV_FILM_SIM,
      101u, 3u, FUJI_DGRP_MOV_FILM_SIM },
    { FUJI_TBL_MOV_FS_FN_QUICK_ADDR, OFF_MOV_FS_FN_QUICK, CAP_FS_FN_QUICK, FUJI_MSG_HDR_MOV_FILM_SIM,
      21u,  3u, FUJI_DGRP_MOV_FILM_SIM },
    { FUJI_TBL_MOV_FS_OPTIMIZED_ADDR, OFF_MOV_FS_FN_QUICK, CAP_FS_FN_QUICK, FUJI_MSG_HDR_MOV_FILM_SIM,
      21u,  3u, FUJI_DGRP_MOV_FILM_SIM },
    { FUJI_TBL_MOV_FS_QMENU_ADDR, OFF_MOV_FS_QMENU, CAP_FS_QMENU, 0u,
      4u,   2u, FUJI_DGRP_MOV_FILM_SIM },
    { FUJI_TBL_CONV_FILM_ADDR,    OFF_CONV_FILM,    CAP_CONV_FILM, 0u,
      170u, 0u, FUJI_DGRP_CONV_FILM },
    { FUJI_TBL_TIME_CODE_ADDR,    OFF_TIME_CODE,    CAP_TIME_CODE, FUJI_MSG_HDR_TIME_CODE,
      104u, 0u, FUJI_DGRP_MENUCOM_ITEM },
    { FUJI_TBL_USER_SETUP_ADDR,   OFF_USER_SETUP,   CAP_USER_SETUP, FUJI_MSG_HDR_USER_SETUP,
      142u, 8u, FUJI_DGRP_MENUCOM_ITEM }
};

/* =========================================================================
 * Build Child MenuTables & Extend Stock Parent Tables in RAM
 * ========================================================================= */

#include "pro_menu_places.h"
#include "pro_menu_fold.h"

static void put_choice(uint32_t at, uint32_t value, uint32_t drive_icon, const char *title,
                       const ProChoice *od) {      /* title: only on the bar of a Drive mode */
    FujiMenuItemProps *prp = &g_child_props[at];
    g_child_entries[at].item_val = value;
    g_child_entries[at].sub_tbl  = NULL;
    pro_zero_u32(prp->w, 12u);
    if (title) {
        /* DRIVE submenu convention: custom 4-bit AA icon + ASCII title/sub */
        prp->w[1] = drive_icon;
        prp->w[3] = menu_intern_u32(title);
        prp->w[4] = menu_intern_u32(od->long_label);
    } else if (od->compact) {
        prp->w[1] = od->compact;
        prp->w[2] = od->popup;
    } else {
        /* Standard leaf convention: w[1] = short label, w[2] = long label */
        prp->w[1] = menu_intern_u32(od->short_label);
        prp->w[2] = menu_intern_u32(od->long_label);
    }
}

static uint32_t put_extra(uint32_t at, uint32_t menu, uint32_t before, const char *title) {
    for (uint32_t i = 0; i < PRO_EXTRA_COUNT; i++) {
        const ProExtraChoice *x = &k_pro_extra[i];
        ProChoice od = { x->short_label, x->long_label, 0u, 0u };
        if (x->menu == menu && x->before == before) put_choice(at++, x->value, 0u, title, &od);
    }
    return at;
}

static void build_child_tables(void) {
    uint32_t cursor = 0u;

    for (uint32_t m = 0; m < PRO_DGRP_COUNT; m++) {
        const ProMenuDesc *md = &k_pro_menus[m];
        const ProParentSpec *ps = &k_parent_specs[md->parent_idx];
        FujiMenuTable *ct = &g_child_tables[m];
        const char *title = ps->expected_kind == 13u ? md->title_label : NULL;

        ct->root_tbl_id    = ps->expected_root; /* Always < 432! */
        ct->menu_type      = ps->expected_kind; /* Matches parent (0, 8, or 13) */
        ct->disp_grp       = md->disp_grp;      /* 0x7D5..0x80C (< 2192, > 0x7D1) */
        ct->pad06          = 0u;
        ct->items_per_page = (ps->expected_kind == 13u) ? 7u : 8u;
        ct->flags          = 0u;
        ct->parent         = (const FujiMenuTable *)(uintptr_t)ps->table_addr;
        ct->entries        = &g_child_entries[cursor];
        ct->props48        = &g_child_props[cursor];
        ct->tbl_id         = PRO_CHILD_TID_BASE + m;
        if (title) {
            FujiMenuTable *twin = &g_drive_menu_tables[md->parent_val - PRO_DRV_VAL_BASE];
            *twin = *ct;
            twin->parent = (const FujiMenuTable *)(uintptr_t)FUJI_TBL_DRIVE_ALT_ADDR;
        }

        for (uint32_t k = 0; k < md->opt_count; k++) {
            cursor = put_extra(cursor, m, k, title);
            if (title && !k) continue;                          /* a Drive mode has no OFF */
            put_choice(cursor++, k, md->child_icon_base ? md->child_icon_base + k : 0u, title, &k_pro_opts[md->opt_offset + k]);
        }
        cursor = put_extra(cursor, m, 0xFFu, title);
        g_child_entries[cursor].item_val = FUJI_MENU_SENTINEL_VAL;
        g_child_entries[cursor].sub_tbl  = NULL;
        pro_fill_props_sentinel(&g_child_props[cursor]);
        cursor++;
    }

    /* 1-entry child tables matching stock 0x015335C8 layout so kind=8
     * SUBJECT DETECTION rows (0x01533060 / 0x01533020) render drawn
     * 150x42 monochrome icons from sub_tbl->props48[0].w[1]. */
    for (uint32_t k = 0; k < PRO_SUBJ_ROWS; k++) {
        const ProSubjectAfDesc *sd = &k_pro_subj_opts[k];
        FujiMenuTable *st = &g_subj_icon_tables[k];
        FujiMenuEntry *se = &g_subj_icon_entries[k * 2u];
        FujiMenuItemProps *sp = &g_subj_icon_props[k * 2u];

        st->root_tbl_id    = 130u;
        st->menu_type      = 8u;
        st->disp_grp       = (uint16_t)(PRO_SUBJ_ICON_DGRP_BASE + k);
        st->pad06          = 0u;
        st->items_per_page = 8u;
        st->flags          = 0u;
        st->parent         = (const FujiMenuTable *)(uintptr_t)FUJI_TBL_FACE_EYE_ADDR;
        st->entries        = se;
        st->props48        = sp;
        st->tbl_id         = PRO_SUBJ_ICON_TID_BASE + k;

        se[0].item_val = 0u;
        se[0].sub_tbl  = NULL;
        pro_zero_u32(sp[0].w, 12u);
        sp[0].w[0] = 0u;
        sp[0].w[1] = sd->icon_id;
        sp[0].w[2] = menu_intern_u32(sd->row_label);

        se[1].item_val = FUJI_MENU_SENTINEL_VAL;
        se[1].sub_tbl  = NULL;
        pro_fill_props_sentinel(&sp[1]);
    }
}

static uint32_t capture_mode(uint32_t menu) {
#ifdef PRO_SAVED_SERIES
    if (menu != PRO_MENU_LIVE_GND) return PRO_MF_OFF;    /* the others act on saved photos, see series_mode */
#endif
    switch (menu) {
        case PRO_MENU_LIVE_ND:      return PRO_MF_ND;
        case PRO_MENU_LIVE_GND:     return PRO_MF_GND;
        case PRO_MENU_DRIVE_SW_DGO: return PRO_MF_DGO;
        case PRO_MENU_FOCUS_STACK:  return PRO_MF_FOCUS;
        case PRO_MENU_STAR_TRAILS:  return PRO_MF_STAR;
        default: return PRO_MF_OFF;
    }
}

#ifdef PRO_SAVED_SERIES
_Static_assert(PRO_SER_ND == PRO_MF_ND && PRO_SER_PAIR == PRO_MF_DGO && PRO_SER_TRAILS == PRO_MF_STAR &&
               PRO_SER_FOCUS == PRO_MF_FOCUS, "one numbering");
/* One of these at a time. LIVE GND, the bulb timer and pre-shot frames may be on as well:
 * they act while shooting, a series is merged later. */
static uint32_t series_mode(uint32_t menu) {
    return menu == PRO_MENU_LIVE_ND ? PRO_SER_ND : menu == PRO_MENU_DRIVE_SW_DGO ? PRO_SER_PAIR :
           menu == PRO_MENU_STAR_TRAILS ? PRO_SER_TRAILS : menu == PRO_MENU_FOCUS_STACK ? PRO_SER_FOCUS : PRO_SER_OFF;
}
/* 0 when the mode of this row is not in the build. Its row and its choices are hidden then. */
#define mode_offered(menu) (series_mode(menu) ? PRO_SER_OFFERED(series_mode(menu)) : PRO_MF_OFFERED(capture_mode(menu)))
#else
#define mode_offered(menu) PRO_MF_OFFERED(capture_mode(menu))
#endif

static uint32_t drive_offered(void) {
    return mode_offered(PRO_MENU_LIVE_ND) || mode_offered(PRO_MENU_DRIVE_SW_DGO) ||
           mode_offered(PRO_MENU_STAR_TRAILS);
}

static uint32_t extend_single_parent(uint32_t p_idx) {
    const ProParentSpec *ps = &k_parent_specs[p_idx];
    FujiMenuTable *tbl = (FujiMenuTable *)(uintptr_t)ps->table_addr;
    ProParentBackup *bk = &g_parent_backups[p_idx];

    if (tbl->root_tbl_id != ps->expected_root ||
        tbl->menu_type != ps->expected_kind ||
        tbl->disp_grp != ps->expected_dgrp ||
        tbl->entries == NULL || tbl->props48 == NULL) {
        return 0u;
    }

    const FujiMenuEntry *src_ent = tbl->entries;
    const FujiMenuItemProps *src_prp = tbl->props48;

    /* Match the build-time stock-only tables on a runtime reinstall. */
    if (p_idx == PARENT_MOV_FMT || p_idx == PARENT_MOV_FMT_MYMENU ||
        p_idx == PARENT_RAW_BIT || p_idx == PARENT_PIXEL_SHIFT || p_idx == PARENT_PS_ALT ||
        ((p_idx == PARENT_DRIVE || p_idx == PARENT_DRIVE_ALT) && !drive_offered()) ||
        (p_idx >= PARENT_DRANGE_SET && p_idx <= PARENT_SKIN_Q)) {
        uint32_t count = 0u;
        while (count < ps->pool_cap && src_ent[count].item_val != FUJI_MENU_SENTINEL_VAL) count++;
        if (count == ps->pool_cap) return 0u;
        bk->table_addr   = ps->table_addr;
        bk->orig_entries = src_ent;
        bk->orig_props48 = src_prp;
        bk->orig_count   = (uint8_t)count;
        bk->new_count    = (uint8_t)count;
        bk->orig_ipp     = (uint8_t)tbl->items_per_page;
        bk->pad          = 0u;
        return 1u;
    }

    /* Shared twin tables:
     *   - 0x0153A8E8 -> 0x0153A8C8 (same ROM pointers)
     *   - 0x01533080 -> 0x01533060 (same ROM pointers)
     *   - 0x014FB648 -> 0x015012A8 (byte-identical entries & props48)
     * Re-use the already-built extended pool with zero duplicate RAM! */
    if (p_idx == PARENT_FS_MYMENU || p_idx == PARENT_MOV_FS_MYMENU || p_idx == PARENT_MOV_FS_OPTIMIZED ||
        p_idx == PARENT_FACE_EYE_MYMENU || p_idx == PARENT_PS_ALT ||
        p_idx == PARENT_DRANGE_MYMENU || p_idx == PARENT_DRP_MYMENU || p_idx == PARENT_SKIN_MYMENU ||
        p_idx == PARENT_MOV_FACE_EYE_MYMENU || p_idx == PARENT_MF_ASSIST_MYMENU ||
        p_idx == PARENT_MOV_MF_ASSIST_MYMENU || p_idx == PARENT_MOV_FMT_MYMENU) {
        const ProParentBackup *base_bk = &g_parent_backups[
            (p_idx == PARENT_FS_MYMENU) ? PARENT_FS_SETTINGS :
            (p_idx == PARENT_MOV_FS_MYMENU) ? PARENT_MOV_FS_SETTINGS :
            (p_idx == PARENT_MOV_FS_OPTIMIZED) ? PARENT_MOV_FS_FN_QUICK :
            (p_idx == PARENT_FACE_EYE_MYMENU) ? PARENT_FACE_EYE :
            (p_idx == PARENT_MOV_FACE_EYE_MYMENU) ? PARENT_MOV_FACE_EYE :
            (p_idx == PARENT_MF_ASSIST_MYMENU) ? PARENT_MF_ASSIST :
            (p_idx == PARENT_MOV_MF_ASSIST_MYMENU) ? PARENT_MOV_MF_ASSIST :
            (p_idx == PARENT_MOV_FMT_MYMENU) ? PARENT_MOV_FMT :
            (p_idx == PARENT_DRANGE_MYMENU) ? PARENT_DRANGE_SET :
            (p_idx == PARENT_DRP_MYMENU) ? PARENT_DRP_SET :
            (p_idx == PARENT_SKIN_MYMENU) ? PARENT_SKIN_SET :
            PARENT_PIXEL_SHIFT];
        if (p_idx == PARENT_PS_ALT) {
            uint32_t bn = base_bk->orig_count;
            if (bn == 0u || bn + 1u >= ps->pool_cap ||
                src_ent[bn].item_val != FUJI_MENU_SENTINEL_VAL) {
                return 0u;
            }
            for (uint32_t i = 0; i < bn; i++) {
                if (src_ent[i].item_val != base_bk->orig_entries[i].item_val ||
                    src_ent[i].sub_tbl != base_bk->orig_entries[i].sub_tbl) {
                    return 0u;
                }
                for (uint32_t j = 0; j < 12u; j++) {
                    if (src_prp[i].w[j] != base_bk->orig_props48[i].w[j]) {
                        return 0u;
                    }
                }
            }
        } else if (src_ent != base_bk->orig_entries || src_prp != base_bk->orig_props48) {
            return 0u;
        }
        bk->table_addr   = ps->table_addr;
        bk->orig_entries = src_ent;
        bk->orig_props48 = src_prp;
        bk->orig_count   = base_bk->orig_count;
        bk->new_count    = base_bk->new_count;
        bk->orig_ipp     = (uint8_t)tbl->items_per_page;
        bk->pad          = 0u;
        tbl->entries     = &g_parent_entries[ps->pool_offset];
        tbl->props48     = &g_parent_props[ps->pool_offset];
        pro_clean_dcache_range((uintptr_t)tbl, (uint32_t)sizeof(FujiMenuTable));
        return 1u;
    }

    uint32_t stock_n = 0u;
    while (stock_n + 1u < ps->pool_cap &&
           src_ent[stock_n].item_val != FUJI_MENU_SENTINEL_VAL) {
        stock_n++;
    }
    if (src_ent[stock_n].item_val != FUJI_MENU_SENTINEL_VAL) {
        return 0u;
    }

    FujiMenuEntry *dst_ent = &g_parent_entries[ps->pool_offset];
    FujiMenuItemProps *dst_prp = &g_parent_props[ps->pool_offset];

    bk->table_addr   = ps->table_addr;
    bk->orig_entries = src_ent;
    bk->orig_props48 = src_prp;
    bk->orig_count   = (uint8_t)stock_n;
    bk->orig_ipp     = (uint8_t)tbl->items_per_page;
    bk->pad          = 0u;

    for (uint32_t i = 0; i < stock_n; i++) {
        dst_ent[i] = src_ent[i];
        pro_copy_props(&dst_prp[i], &src_prp[i]);
    }

    /* XP5/6-style upgrade: relabel stock AF/MF row 8 (Still, item_val=0x001C) and
     * Movie AF/MF row 4 (Movie, item_val=0x001D) to "SUBJECT DETECTION SETTING"! */
    if (p_idx == PARENT_AFMF && stock_n > 8u && dst_ent[8].item_val == 0x001Cu) {
        dst_prp[8].w[1] = menu_intern_u32(k_pro_subject_titles[0]);
    } else if (p_idx == PARENT_MOV_AFMF && stock_n > 4u && dst_ent[4].item_val == 0x001Du) {
        dst_prp[4].w[1] = menu_intern_u32(k_pro_subject_titles[1]);
    }

    uint32_t n = stock_n;

    if (p_idx == PARENT_CONV_FILM) {
        for (uint32_t v = PRO_FSIM_VAL_NATURAL; v <= PRO_FSIM_VAL_NATURAL_REPRO; v++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            const ProFilmSimDesc *fs = &k_pro_fsim_opts[v - PRO_FSIM_VAL_BASE];
            dst_ent[n].item_val = v;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[1] = fs->small36_icon;
            dst_prp[n].w[3] = menu_intern_u32(fs->row_label);
            n++;
        }
    } else if (is_film_sim_group(ps->expected_dgrp)) {
        if (!stock_n || n + PRO_FSIM_VAL_COUNT >= ps->pool_cap) return 0u;
        for (uint32_t k = 0; k < PRO_FSIM_VAL_COUNT; k++) {
            if (unsupported_row(ps->expected_dgrp, PRO_FSIM_VAL_BASE + k)) continue;
            const ProFilmSimDesc *fs = &k_pro_fsim_opts[k];
            dst_ent[n].item_val = PRO_FSIM_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            if (ps->expected_kind == 2u) {
                dst_prp[n].w[0] = dst_prp[0].w[0]; /* Q category: still 0x82E, movie 0xB08 */
                dst_prp[n].w[4] = fs->qmenu80_icon;
            } else {
                /* Keep w[7..11] clear. The stock guide has no cases for 0x20..0x25. */
                dst_prp[n].w[0] = ps->header_msg_id;
                if (p_idx == PARENT_FS_SETTINGS || p_idx == PARENT_MOV_FS_SETTINGS)
                    dst_prp[n].w[1] = fs->rail_icon;
                dst_prp[n].w[2] = menu_intern_u32(fs->row_label);
                dst_prp[n].w[3] = menu_intern_u32(fs->long_label);
                dst_prp[n].w[4] = fs->small36_icon;
                dst_prp[n].w[6] = fs->small36_icon;
            }
            n++;
        }
    } else if (p_idx == PARENT_FACE_EYE || p_idx == PARENT_FACE_EYE_FN ||
               p_idx == PARENT_MOV_FACE_EYE || p_idx == PARENT_MOV_FACE_EYE_FN) {
        /* XP5/6-style SUBJECT DETECTION SETTING (Still 0x01533060/80/DE68 dgrp=0x3FA
         * AND Movie 0x01533020/40/DE48 dgrp=0x3FB):
         * Update header title w[0] on stock rows 0..1 of settings/mymenu (leave Fn props untouched),
         * then append 4 RAM-only Pro Subject Detection modes (val 0x22..0x25)! */
        /* Order: FACE DETECTION ON, the five subject modes, OFF. The list stores every row it passes, and the
         * subjects need face detection, so OFF must not lie between them and the first row. */
        uint32_t subj_hdr = menu_intern_u32(k_pro_subject_titles[p_idx == PARENT_MOV_FACE_EYE || p_idx == PARENT_MOV_FACE_EYE_FN]);
        uint32_t is_settings = (p_idx == PARENT_FACE_EYE || p_idx == PARENT_MOV_FACE_EYE) ? 1u : 0u;
        if (is_settings) {
            for (uint32_t i = 0; i < stock_n; i++) {
                dst_prp[i].w[0] = subj_hdr;
            }
        }
        uint32_t off_last = stock_n == 2u && src_ent[1].item_val == 1u;
        n -= off_last;
        for (uint32_t k = 0; k < PRO_SUBJ_ROWS; k++) {
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }
            const ProSubjectAfDesc *sd = &k_pro_subj_opts[k];
            dst_ent[n].item_val = sd->item_val;
            dst_ent[n].sub_tbl  = is_settings ? &g_subj_icon_tables[k] : NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[0] = subj_hdr;
            dst_prp[n].w[1] = is_settings ? 0u : menu_intern_u32(sd->short_label);
            dst_prp[n].w[2] = menu_intern_u32(sd->row_label);
            n++;
        }
        if (off_last) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n] = src_ent[1];
            pro_copy_props(&dst_prp[n], &src_prp[1]);
            if (is_settings) dst_prp[n].w[0] = subj_hdr;
            n++;
        }
    } else if (p_idx == PARENT_MF_ASSIST || p_idx == PARENT_MOV_MF_ASSIST) {
        /* Fold MF GREEN+PDAF natively into Still (0x0154ED08/28, dgrp=0x55A)
         * and Movie (0x0154E790/B0, dgrp=0x55B) MF ASSIST tables! */
        uint32_t mfa_hdr = (stock_n > 0u) ? dst_prp[0].w[0] : 0x456u;
        for (uint32_t k = 0; k < PRO_MFA_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }
            dst_ent[n].item_val = PRO_MFA_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[0] = mfa_hdr;
            dst_prp[n].w[1] = menu_intern_u32(k_pro_mfa_opts[k].short_label);
            dst_prp[n].w[2] = menu_intern_u32(k_pro_mfa_opts[k].long_label);
            n++;
        }
    } else if (p_idx == PARENT_DRANGE_SET || p_idx == PARENT_DRANGE_FN || p_idx == PARENT_DRANGE_Q) {
        for (uint32_t k = 0; k < PRO_DR_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_DR_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            if (p_idx == PARENT_DRANGE_Q) {
                dst_prp[n].w[0] = menu_intern_u32(k_pro_dr_opts[k].short_label);
            } else {
                dst_prp[n].w[1] = (p_idx == PARENT_DRANGE_SET)
                                    ? PRO_ICON_DR800
                                    : menu_intern_u32(k_pro_dr_opts[k].short_label);
                dst_prp[n].w[2] = menu_intern_u32(k_pro_dr_opts[k].long_label);
            }
            n++;
        }
    } else if (p_idx == PARENT_DRP_SET || p_idx == PARENT_DRP_FN || p_idx == PARENT_DRP_Q) {
        for (uint32_t k = 0; k < PRO_DRP_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_DRP_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            if (p_idx == PARENT_DRP_Q) {
                dst_prp[n].w[0] = menu_intern_u32(k_pro_drp_opts[k].short_label);
            } else {
                dst_prp[n].w[1] = menu_intern_u32(k_pro_drp_opts[k].short_label);
                dst_prp[n].w[2] = menu_intern_u32(k_pro_drp_opts[k].long_label);
            }
            n++;
        }
    } else if (p_idx == PARENT_SKIN_SET || p_idx == PARENT_SKIN_FN || p_idx == PARENT_SKIN_Q) {
        for (uint32_t k = 0; k < PRO_SKIN_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_SKIN_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            if (p_idx == PARENT_SKIN_Q) {
                dst_prp[n].w[0] = menu_intern_u32(k_pro_skin_opts[k].short_label);
            } else {
                dst_prp[n].w[1] = menu_intern_u32(k_pro_skin_opts[k].short_label);
                dst_prp[n].w[2] = menu_intern_u32(k_pro_skin_opts[k].long_label);
            }
            n++;
        }
    } else if (p_idx == PARENT_RAW_REC) {
        for (uint32_t k = 0; k < PRO_RAW_REC_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_RAW_REC_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[0] = 0xB95u;
            dst_prp[n].w[1] = menu_intern_u32(k_pro_raw_rec_opts[k].short_label);
            dst_prp[n].w[2] = menu_intern_u32(k_pro_raw_rec_opts[k].long_label);
            n++;
        }
    } else if (p_idx == PARENT_TOUCH_SET) {
        if (n + 1u >= ps->pool_cap) return 0u;
        dst_ent[n].item_val = PRO_TOUCH_SET_VAL;
        dst_ent[n].sub_tbl  = &g_child_tables[PRO_MENU_TOUCH_IN_MENUS];
        pro_zero_u32(dst_prp[n].w, 12u);
        dst_prp[n].w[0] = 0x933u;
        dst_prp[n].w[2] = menu_intern_u32(k_pro_menus[PRO_MENU_TOUCH_IN_MENUS].row_label);
        n++;
    } else if (p_idx == PARENT_MOV_PIXEL || p_idx == PARENT_MOV_PIXEL_Q ||
               p_idx == PARENT_MOV_FPS || p_idx == PARENT_MOV_FPS_Q ||
               p_idx == PARENT_MOV_BITRATE || p_idx == PARENT_MOV_BITRATE_Q) {
        const ProMovieChoice *choices;
        uint32_t count, first;
        if (p_idx == PARENT_MOV_PIXEL || p_idx == PARENT_MOV_PIXEL_Q) {
            choices = k_pro_mov_pix_opts;
            first = PRO_MOV_PIX_VAL_BASE;
            count = 2u; /* Keep the unverified 1:1 crop hidden. */
        } else if (p_idx == PARENT_MOV_FPS || p_idx == PARENT_MOV_FPS_Q) {
            choices = k_pro_mov_fps_opts;
            first = PRO_MOV_FPS_VAL_BASE;
            count = PRO_MOV_FPS_VAL_COUNT;
        } else {
            choices = k_pro_mov_br_opts;
            first = PRO_MOV_BR_VAL_BASE;
            count = PRO_MOV_BR_VAL_COUNT;
        }
        for (uint32_t k = 0; k < count; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = first + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            const ProMovieChoice *v = &choices[k];
            if (p_idx == PARENT_MOV_PIXEL_Q || p_idx == PARENT_MOV_FPS_Q ||
                p_idx == PARENT_MOV_BITRATE_Q) {
                dst_prp[n].w[0] = dst_prp[0].w[0];
                dst_prp[n].w[4] = v->tile;
            } else {
                dst_prp[n].w[0] = 0x981u;
                dst_prp[n].w[1] = v->rail;
                dst_prp[n].w[3] = menu_intern_u32(v->detail);
                dst_prp[n].w[2] = v->badge ? v->badge : dst_prp[n].w[3];
            }
            n++;
        }
    } else if (p_idx == PARENT_MOV_FMT) {
        /* Unreachable (v0.1.0 keeps FILE FORMAT 100% stock); retained for clarity. */
        return 1u;
    } else {
        for (uint32_t o = 0; o < sizeof(k_pro_order); o++) {
            const uint32_t m = k_pro_order[o];
            const ProMenuDesc *md = &k_pro_menus[m];
            if (md->parent_idx != (p_idx == PARENT_DRIVE_ALT ? PARENT_DRIVE : p_idx)) {
                continue;
            }
            if (fold_of_menu(m) || (ps->expected_kind == 13u && !mode_offered(m))) continue;     /* the packer builds those lists */
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }

            const uint32_t at = place_row(m, dst_ent, n, src_ent, stock_n);
            if (at > n) return 0u;
            for (uint32_t i = n; i > at; i--) { dst_ent[i] = dst_ent[i - 1u]; dst_prp[i] = dst_prp[i - 1u]; }
            dst_ent[at].item_val = (p_idx == PARENT_POWER_MGMT || p_idx == PARENT_CONNECTION || ps->expected_kind == 13u)
                                    ? (uint32_t)md->parent_val
                                    : (PRO_ITEM_VAL_BASE + m);
            dst_ent[at].sub_tbl  = p_idx == PARENT_DRIVE_ALT ? &g_drive_menu_tables[md->parent_val - PRO_DRV_VAL_BASE]
                                                             : &g_child_tables[m];
            pro_zero_u32(dst_prp[at].w, 12u);
            if (ps->expected_kind == 13u) {
                dst_prp[at].w[1] = md->icon_id;
                if (p_idx == PARENT_DRIVE_ALT) dst_prp[at].w[2] = md->icon_id;    /* beside DRIVE MODE in the menu */
            } else {
                /* SET UP lists: w[0] header, w[2] label. The tabs: w[0] header, w[1] label. */
                dst_prp[at].w[0] = ps->header_msg_id;
                dst_prp[at].w[ps->expected_kind == 8u ? 2u : 1u] = menu_intern_u32(md->row_label);
            }
            n++;
        }
    }

    dst_ent[n].item_val = FUJI_MENU_SENTINEL_VAL;
    dst_ent[n].sub_tbl  = NULL;
    pro_fill_props_sentinel(&dst_prp[n]);

    bk->new_count = (uint8_t)n;

    pro_clean_dcache_range((uintptr_t)dst_ent, (n + 1u) * (uint32_t)sizeof(FujiMenuEntry));
    pro_clean_dcache_range((uintptr_t)dst_prp, (n + 1u) * (uint32_t)sizeof(FujiMenuItemProps));
    tbl->entries = dst_ent;
    tbl->props48 = dst_prp;
    if (ps->expected_kind == 13u) tbl->items_per_page = n;    /* all on one page */
    pro_clean_dcache_range((uintptr_t)tbl, (uint32_t)sizeof(FujiMenuTable));
    return 1u;
}

/* =========================================================================
 * Public Lifecycle & ABI-Stable Getters
 * ========================================================================= */

/* =========================================================================
 * POWER_MGMT (0x12D) & CONNECTION (0x1DF) Submenu PUSH Wrappers (GFX100S 2.13)
 *
 * Stock state-machine handlers referenced exclusively via 4 RAM table pointers
 * (0x026F08A0, 0x026F08E4, 0x026F096C, 0x026F09F8) hardcode stock item_val
 * allowlists (0x12D: {0..8}, 0x1DF: {0,2,6,7,8,12,14}), emitting 0x17 (POP back
 * to SET UP) on OK and dropping RIGHT for Pro rows 0x20..0x23 / 0x20..0x21.
 * build_unified_mod.py redirects those 4 table slots to these wrappers (because
 * gfx_pro_native_menus_install() is pre-run in Unicorn at build time). Each
 * wrapper emits the exact stock PUSH sequence (0x02137E60(0x16, 0x25) ->
 * 0x01F5F66C()) ONLY for Pro rows and delegates all stock rows untouched.
 * ========================================================================= */
#if defined(__arm__)
#define FUJI_SM_FN_PWR_CONN_RT1    0x02038EF0u
#define FUJI_SM_FN_PWR_OK_ALT      0x0203CC18u
#define FUJI_SM_FN_PWR_CONN_OKRT2  0x0203E898u
#define FUJI_SM_FN_PWR_OK          0x020433BCu

#define FUJI_FN_GET_DISP_GRP       0x01022C60u
#define FUJI_FN_GET_ITEM_VAL       0x01022C90u
#define FUJI_FN_SEND_MENU_EVENT    0x02137E60u
#define FUJI_FN_RUN_MENU_EVENT     0x01F5F66Cu
#define FUJI_FN_PLAY_MENU_SND      0x02123E70u
#define FUJI_FN_CHECK_BUSY_21238E8 0x021238E8u
#define FUJI_FLAG_PUSH_DONE_ADDR   (0x01CBFB70u + 0x4CCu)

static uint32_t pro_is_pwr_item_now(void) {
    uint32_t dgrp = ((uint32_t (*)(void))FUJI_FN_GET_DISP_GRP)();
    uint32_t val  = ((uint32_t (*)(void))FUJI_FN_GET_ITEM_VAL)();
    return (dgrp == FUJI_DGRP_POWER && val >= PRO_PWR_VAL_BASE && val <= PRO_PWR_VAL_LAST)
           ? 1u : 0u;
}

static uint32_t pro_is_pwr_conn_item_now(void) {
    uint32_t dgrp = ((uint32_t (*)(void))FUJI_FN_GET_DISP_GRP)();
    uint32_t val  = ((uint32_t (*)(void))FUJI_FN_GET_ITEM_VAL)();
    return ((dgrp == FUJI_DGRP_POWER && val >= PRO_PWR_VAL_BASE && val <= PRO_PWR_VAL_LAST) ||
            (dgrp == FUJI_DGRP_CONN  && val >= PRO_CONN_VAL_BASE && val <= PRO_CONN_VAL_LAST) ||
            (dgrp == FUJI_DGRP_TOUCH_SET && val == PRO_TOUCH_SET_VAL))
           ? 1u : 0u;
}

static uint32_t pro_pwr_conn_push_submenu(void) {
    ((void (*)(uint32_t, uint32_t))FUJI_FN_SEND_MENU_EVENT)(0x16u, 0x25u);
    int32_t ret = ((int32_t (*)(void))FUJI_FN_RUN_MENU_EVENT)();
    if (ret == -1 || ret == 2) {
        ((void (*)(uint32_t))FUJI_FN_PLAY_MENU_SND)(0x91Fu);
        *(volatile uint8_t *)FUJI_FLAG_PUSH_DONE_ADDR = 1u;
    }
    return (uint32_t)ret;
}

uint32_t gfx_pro_wrap_pwr_conn_rt1(void) {
    if (pro_is_pwr_conn_item_now()) {
        return pro_pwr_conn_push_submenu();
    }
    return ((uint32_t (*)(void))FUJI_SM_FN_PWR_CONN_RT1)();
}

uint32_t gfx_pro_wrap_pwr_ok_alt(void) {
    if (pro_is_pwr_item_now()) {
        return pro_pwr_conn_push_submenu();
    }
    return ((uint32_t (*)(void))FUJI_SM_FN_PWR_OK_ALT)();
}

uint32_t gfx_pro_wrap_pwr_conn_okrt2(void) {
    if (((uint32_t (*)(uint32_t))FUJI_FN_CHECK_BUSY_21238E8)(0u) != 0u) {
        return 0u;
    }
    if (pro_is_pwr_conn_item_now()) {
        return pro_pwr_conn_push_submenu();
    }
    return ((uint32_t (*)(void))FUJI_SM_FN_PWR_CONN_OKRT2)();
}

uint32_t gfx_pro_wrap_pwr_ok(void) {
    if (pro_is_pwr_item_now()) {
        return pro_pwr_conn_push_submenu();
    }
    return ((uint32_t (*)(void))FUJI_SM_FN_PWR_OK)();
}
#endif

uint32_t gfx_pro_native_menus_install(void) {
    if (g_pro_menu_state.magic == PRO_MENU_STATE_MAGIC &&
        g_pro_menu_state.installed != 0u) {
        return 1u;
    }

    pro_zero_u32((uint32_t *)(void *)&g_pro_menu_state,
                 (uint32_t)(sizeof(g_pro_menu_state) / 4u));
    pro_zero_u32((uint32_t *)(void *)g_parent_backups,
                 (uint32_t)(sizeof(g_parent_backups) / 4u));
    g_menu_str_used = 0u;
    __atomic_store_n(PRO_VID_BR_MODE_PTR,  0u, __ATOMIC_RELEASE);
    __atomic_store_n(PRO_MOV_PIX_MODE_PTR, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(PRO_MOV_FPS_MODE_PTR, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(PRO_MOV_FMT_MODE_PTR, 0u, __ATOMIC_RELEASE);

    g_pro_menu_state.magic = PRO_MENU_STATE_MAGIC;
    for (uint32_t m = 0; m < PRO_VALUE_COUNT; m++) {
        g_pro_menu_state.values[m] = k_pro_menus[m].default_val;
    }
    if (gfx_pro_tc_set_menu_mode) gfx_pro_tc_set_menu_mode(0u);
    gfx_pro_ui_theme_init();

    build_child_tables();
    pro_clean_dcache_range((uintptr_t)g_child_tables, (uint32_t)sizeof(g_child_tables));
    pro_clean_dcache_range((uintptr_t)g_child_entries, (uint32_t)sizeof(g_child_entries));
    pro_clean_dcache_range((uintptr_t)g_fold_space, (uint32_t)sizeof(g_fold_space));
    pro_clean_dcache_range((uintptr_t)g_child_props, (uint32_t)sizeof(g_child_props));
    pro_clean_dcache_range((uintptr_t)g_subj_icon_tables, (uint32_t)sizeof(g_subj_icon_tables));
    pro_clean_dcache_range((uintptr_t)g_subj_icon_entries, (uint32_t)sizeof(g_subj_icon_entries));
    pro_clean_dcache_range((uintptr_t)g_subj_icon_props, (uint32_t)sizeof(g_subj_icon_props));

    for (uint32_t p = 0; p < PARENT_COUNT; p++) {
        if (!extend_single_parent(p)) {
            for (uint32_t q = 0; q < p; q++) {
                FujiMenuTable *tbl = (FujiMenuTable *)(uintptr_t)g_parent_backups[q].table_addr;
                if (q == PARENT_DRIVE || q == PARENT_DRIVE_ALT) {
                    tbl->items_per_page = g_parent_backups[q].orig_ipp;
                }
                tbl->entries = g_parent_backups[q].orig_entries;
                tbl->props48 = g_parent_backups[q].orig_props48;
                pro_clean_dcache_range((uintptr_t)tbl, (uint32_t)sizeof(FujiMenuTable));
            }
            return 0u;
        }
    }

    pro_clean_dcache_range((uintptr_t)g_menu_str_pool, g_menu_str_used);
    pro_clean_dcache_range((uintptr_t)g_parent_backups, (uint32_t)sizeof(g_parent_backups));
    g_pro_menu_state.installed = 1u;
    pro_clean_dcache_range((uintptr_t)&g_pro_menu_state, (uint32_t)sizeof(g_pro_menu_state));
    return 1u;
}

uint32_t gfx_pro_native_menus_uninstall(void) {
    if (g_pro_menu_state.magic != PRO_MENU_STATE_MAGIC ||
        g_pro_menu_state.installed == 0u) {
        return 0u;
    }

    for (uint32_t p = 0; p < PARENT_COUNT; p++) {
        if (g_parent_backups[p].table_addr != 0u &&
            g_parent_backups[p].orig_entries != NULL &&
            g_parent_backups[p].orig_props48 != NULL) {
            FujiMenuTable *tbl = (FujiMenuTable *)(uintptr_t)g_parent_backups[p].table_addr;
            if (p == PARENT_DRIVE || p == PARENT_DRIVE_ALT) {
                tbl->items_per_page = g_parent_backups[p].orig_ipp;
            }
            tbl->entries = g_parent_backups[p].orig_entries;
            tbl->props48 = g_parent_backups[p].orig_props48;
            pro_clean_dcache_range((uintptr_t)tbl, (uint32_t)sizeof(FujiMenuTable));
        }
    }

    g_pro_menu_state.installed = 0u;
    pro_clean_dcache_range((uintptr_t)&g_pro_menu_state, (uint32_t)sizeof(g_pro_menu_state));
    return 1u;
}

const ProNativeMenuState *gfx_pro_native_menus_state(void) {
    pro_menu_ensure_state_init();
    return &g_pro_menu_state;
}

/* A live slot swap keeps the menu bytes. Older builds saved FAST as 1 and AHEAD as 2,
 * so AHEAD has a new number and both old ones read as OFF. */
#define CLARITY_AHEAD_SAVED 3u

uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id) {
    if (menu_id >= PRO_DGRP_COUNT) {
        return 0u;
    }
    pro_menu_ensure_state_init();
    if (menu_id == PRO_MENU_COLOUR_PIPELINE) {
        uint32_t film = __atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE);
        return is_still_only_film(film) ? film - PRO_FSIM_VAL_NATURAL + 1u : 0u;
    }
    uint32_t val = (uint32_t)__atomic_load_n(&g_pro_menu_state.values[menu_id], __ATOMIC_ACQUIRE);
#ifdef PRO_CLARITY_AHEAD
    if (menu_id == PRO_MENU_ASYNC_CLARITY) val = val == CLARITY_AHEAD_SAVED ? 1u : 0u;
#else
    if (menu_id == PRO_MENU_ASYNC_CLARITY) return 0u;   /* not in this build, a saved AHEAD reads as OFF */
#endif
    if (val >= (uint32_t)k_pro_menus[menu_id].opt_count) {
        gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, val, menu_id);
        return 0u;
    }
    /* A saved DISP. or BOTH without a .cube reads as OFF. NATURAL COLOR is 3 and stays. */
    if (menu_id == PRO_MENU_CUSTOM_3D_LUT && (val == 1u || val == 2u) && !cube_supported()) return 0u;
#ifndef PRO_HDR_JPEG
    if (menu_id == PRO_MENU_PRO_JPEG_HDR && val > 2u) return 0u;   /* HDR is not in this build */
#endif
#ifndef PRO_USB_SSD
    if (menu_id == PRO_MENU_USBC_TETHER_UVC && val > 1u) return 0u; /* CHECK and SSD are not in this build */
#endif
#ifdef PRO_SAVED_SERIES
    if (series_mode(menu_id)) return pro_ser_option(series_mode(menu_id));
#endif
    /* The capture engine is the owner of every multi-frame choice. */
    if (capture_mode(menu_id)) return pro_mf_option(capture_mode(menu_id));
#ifndef PRO_SAVED_SERIES
    if (menu_id == PRO_MENU_DUAL_GAIN_ISO && gfx_pro_native_menus_get_sw_dgo()) return 0u;
#endif
    return val;
}

uint32_t gfx_pro_native_menus_get_mf_green(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_MF_GREEN_PDAF);
}

uint32_t gfx_pro_native_menus_get_glass(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_GLASS_EFFECT);
}

uint32_t gfx_pro_native_menus_get_starlight(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_STARLIGHT_MODE);
}

uint32_t gfx_pro_native_menus_get_lcd_refresh(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_REAR_LCD_REFRESH);
}

/* One read, no first-time setup and no lock. OFF until the menu state is there. */
uint32_t gfx_pro_native_menus_peek_lcd_refresh(void) {
    if (__atomic_load_n(&g_pro_menu_state.magic, __ATOMIC_ACQUIRE) != PRO_MENU_STATE_MAGIC) return 0u;
    return __atomic_load_n(&g_pro_menu_state.values[PRO_MENU_REAR_LCD_REFRESH], __ATOMIC_RELAXED);
}

const char *gfx_pro_native_menus_row_label(uint32_t menu_id) {
    return menu_id < PRO_DGRP_COUNT ? k_pro_menus[menu_id].row_label : 0;
}

const char *gfx_pro_native_menus_option_label(uint32_t menu_id, uint32_t value, uint32_t popup) {
    if (menu_id >= PRO_DGRP_COUNT || value >= k_pro_menus[menu_id].opt_count) return 0;
    const ProChoice *c = &k_pro_opts[k_pro_menus[menu_id].opt_offset + value];
    if (c->short_label) return popup && c->long_label ? c->long_label : c->short_label;
    return c->compact == 0xAB0u ? "OFF" : c->compact == 0xAAFu ? "ON" : 0;   /* stock's own words there */
}

uint32_t gfx_pro_native_menus_get_display_profile(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_DISPLAY_PROFILE);
}

uint32_t gfx_pro_native_menus_get_toplcd_hud(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_TOP_LCD_PRO_HUD);
}

uint32_t gfx_pro_native_menus_get_telem_level(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_LEVEL_TELEM_HUD);
}

uint32_t gfx_pro_native_menus_get_touch_menu(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_TOUCH_IN_MENUS);
}

uint32_t gfx_pro_native_menus_get_pb_focus_point(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_PB_FOCUS_POINT);
}

uint32_t gfx_pro_native_menus_get_ai_subject_af(void) {
    pro_menu_ensure_state_init();
    uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_subject_af, __ATOMIC_ACQUIRE);
    return (v > 1u && v <= PRO_SUBJ_VAL_COUNT) ? v : 0u; /* 1 was AUTO */
}

uint32_t gfx_pro_native_menus_get_dual_gain(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_DUAL_GAIN_ISO);
}

uint32_t gfx_pro_native_menus_get_sw_dgo(void) {
#ifdef PRO_SAVED_SERIES
    return pro_ser_mode() == PRO_SER_PAIR;
#else
    return pro_mf_mode() == PRO_MF_DGO;
#endif
}

uint32_t gfx_pro_native_menus_get_jpeg_hdr(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_PRO_JPEG_HDR);
}

uint32_t gfx_pro_native_menus_get_film_sim_pro(void) {
    pro_menu_ensure_state_init();
    if (gfx_pro_native_menus_get_val(PRO_MENU_CUSTOM_3D_LUT) == 3u) {
        return 5u; /* PRO_FSIM_PRO_NATURAL_COLOR = 5 (IMX461 Natural Color 3D LUT) */
    }
    uint32_t fs = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE);
    if (fs == PRO_FSIM_VAL_USER_CUBE_LUT && !cube_supported()) return 0u;
    if (is_still_only_film(fs)) /* 6 and 7. Mode 5 is the older CUSTOM 3D LUT choice. */
        return movie_active() ? 0u : (fs - PRO_FSIM_VAL_BASE) + 2u;
    if (fs >= PRO_FSIM_VAL_BASE && fs <= PRO_FSIM_VAL_LAST) {
        return (fs - PRO_FSIM_VAL_BASE) + 1u; /* 1=REALA ACE, 2=FORTE CHROME, 3=WARM NEG+, 4=USER .CUBE */
    }
    return 0u;
}

uint32_t gfx_pro_native_menus_get_soft_sleep(void) {
    return 0u;
}

uint32_t gfx_pro_native_menus_get_vid_bitrate(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_PRO_VID_BITRATE);
}

uint32_t gfx_pro_native_menus_get_open_gate(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_OPEN_GATE_43);
}

uint32_t gfx_pro_native_menus_get_record_mode(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_PRO_RECORD_MODE);
}

const FujiMenuTable *gfx_pro_native_menus_get_child_table(uint32_t menu_id) {
    if (menu_id >= PRO_DGRP_COUNT) {
        return NULL;
    }
    return &g_child_tables[menu_id];
}

/* =========================================================================
 * 4 NVRAM-Safe Menu Hook Dispatchers (C Core)
 * ========================================================================= */

static inline uint32_t is_pro_dgrp(uint16_t disp_grp) {
    return (disp_grp >= PRO_DGRP_BASE && disp_grp <= PRO_DGRP_LAST) ? 1u : 0u;
}

/* Autofocus options (pro_af_options.h). Zero is stock. */
uint8_t g_pro_af_option[AFOPT_COUNT];
const uint8_t g_pro_af_option_counts[AFOPT_COUNT] = {
#ifdef PRO_SUBJECT_BENCH
    3, 2, 3, 3, 2,
#else
    3, 2, 3, 2, 2,
#endif
#ifdef PRO_PEOPLE
    2,
#endif
#ifdef PRO_SECOND_LOOK
    2,
#endif
};

static inline uint32_t is_pro_parent_item(uint16_t disp_grp, uint32_t item_val) {
    if (disp_grp == FUJI_DGRP_MENUCOM_ITEM && pro_af_parent(item_val)) return 1u;
#ifdef PRO_FEATURE_TESTS
    if (disp_grp == FUJI_DGRP_MENUCOM_ITEM &&
        item_val >= TRIAL_PARENT && item_val < TRIAL_PARENT + TRIAL_GROUPS) return 1u;
#endif
    if (disp_grp == FUJI_DGRP_MENUCOM_ITEM &&
        item_val >= PRO_ITEM_VAL_BASE && item_val <= PRO_ITEM_VAL_LAST) {
        return 1u;
    }
    if (disp_grp == FUJI_DGRP_CONN &&
        item_val >= PRO_CONN_VAL_BASE && item_val <= PRO_CONN_VAL_LAST) {
        return 1u;
    }
    if (disp_grp == FUJI_DGRP_POWER &&
        item_val >= PRO_PWR_VAL_BASE && item_val <= PRO_PWR_VAL_LAST) {
        return 1u;
    }
    if (disp_grp == FUJI_DGRP_TOUCH_SET && item_val == PRO_TOUCH_SET_VAL) {
        return 1u;
    }
    return 0u;
}

static inline uint32_t is_pro_fsim_val(uint16_t disp_grp, uint32_t item_val) {
    if (disp_grp == FUJI_DGRP_CONV_FILM) return is_still_only_film(item_val);
    return (is_film_sim_group(disp_grp) &&
            item_val >= PRO_FSIM_VAL_BASE && item_val <= PRO_FSIM_VAL_LAST) ? 1u : 0u;
}

static inline uint32_t is_pro_subj_val(uint16_t disp_grp, uint32_t item_val) {
    return ((disp_grp == FUJI_DGRP_FACE_EYE || disp_grp == FUJI_DGRP_MOV_FACE_EYE) &&
            item_val >= PRO_SUBJ_VAL_BASE && item_val <= PRO_SUBJ_VAL_LAST) ? 1u : 0u;
}

static inline uint32_t is_pro_mfa_val(uint16_t disp_grp, uint32_t item_val) {
    return ((disp_grp == FUJI_DGRP_MF_ASSIST || disp_grp == FUJI_DGRP_MOV_MF_ASSIST) &&
            item_val >= PRO_MFA_VAL_BASE && item_val <= PRO_MFA_VAL_LAST) ? 1u : 0u;
}

static inline uint32_t is_pro_folded_iq_val(uint16_t disp_grp, uint32_t item_val) {
    if (disp_grp == FUJI_DGRP_DRANGE)      return (item_val >= PRO_DR_VAL_BASE && item_val <= PRO_DR_VAL_LAST) ? 1u : 0u;
    if (disp_grp == FUJI_DGRP_DRP)         return (item_val >= PRO_DRP_VAL_BASE && item_val <= PRO_DRP_VAL_LAST) ? 1u : 0u;
    if (disp_grp == FUJI_DGRP_SMOOTH_SKIN) return (item_val >= PRO_SKIN_VAL_BASE && item_val <= PRO_SKIN_VAL_LAST) ? 1u : 0u;
    if (disp_grp == FUJI_DGRP_RAW_REC)     return (item_val >= PRO_RAW_REC_VAL_BASE && item_val <= PRO_RAW_REC_VAL_LAST) ? 1u : 0u;
    if (disp_grp == FUJI_DGRP_MOVIE_PIXEL)   return (item_val >= PRO_MOV_PIX_VAL_BASE && item_val <= PRO_MOV_PIX_VAL_LAST) ? 1u : 0u;
    if (disp_grp == FUJI_DGRP_MOVIE_FPS)     return (item_val >= PRO_MOV_FPS_VAL_BASE && item_val <= PRO_MOV_FPS_VAL_LAST) ? 1u : 0u;
    if (disp_grp == FUJI_DGRP_MOVIE_BITRATE) return (item_val >= PRO_MOV_BR_VAL_BASE && item_val <= PRO_MOV_BR_VAL_LAST) ? 1u : 0u;
    if (disp_grp == FUJI_DGRP_MOVIE_FMT)     return (item_val >= PRO_MOV_FMT_VAL_BASE && item_val <= PRO_MOV_FMT_VAL_LAST) ? 1u : 0u;
    if (is_pro_mfa_val(disp_grp, item_val)) return 1u;
    return 0u;
}

/* All 7 non-PixelShift stock DRIVE child tables (0x015012C8 rows 0..6):
 *   STILL(0x05F3), CH(0x05F9), CL(0x05FB), AE BKT(0x05FE),
 *   ISO BKT(0x0600), FS BKT(0x0609), WB BKT(0x05E0).
 * Stock DRIVE controller 0x0206C9A0 commits/gates the CHILD disp_grp (not 0x0608!),
 * so switching from LIVE ND/GND back to any stock DRIVE row passes through one of
 * these disp_grps (or 0x060F for Pixel Shift). */
static inline uint32_t is_stock_drive_child_dgrp(uint16_t disp_grp) {
    return (disp_grp == 0x05F3u || disp_grp == 0x05F9u || disp_grp == 0x05FBu ||
            disp_grp == 0x05FEu || disp_grp == 0x0600u || disp_grp == 0x0609u ||
            disp_grp == 0x05E0u) ? 1u : 0u;
}

static uint32_t es_effect(uint32_t choice);
static uint32_t menu_open(void) {
#if defined(__arm__)
    return *(const volatile uint8_t *)0x01B08A24u != 0u;
#else
    return 1u;
#endif
}
#include "pro_menu_drive.inc"

/* Fast zero-barrier filters: return 0 immediately for 100% of unhandled stock calls
 * so stock firmware never pays 6x dmb ish + 3x ldrex/strex on ProGuardTelem! */
/* NATURAL or NATURAL REPRO as chosen for the RAW conversion on screen, else 0. */
static uint32_t conversion_film(void) {
#if defined(__arm__)
    uint32_t v = *(const volatile uint8_t *)FUJI_CONV_FILM;
    return is_still_only_film(v) ? v : 0u;
#else
    return 0u;
#endif
}

static inline uint32_t is_pro_interesting_get_dgrp(uint16_t disp_grp) {
    if (is_pro_dgrp(disp_grp) || is_subj_icon_dgrp(disp_grp)) return 1u;
    if (disp_grp == FUJI_DGRP_DRV_MENU) return menu_open() && drive_now() != 0;
    if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT) return g_pro_menu_state.pro_ps_mode >= PRO_PS_VAL_BASE;
    if (is_film_sim_group(disp_grp)) return g_pro_menu_state.pro_film_sim_mode != 0u;
    if (disp_grp == FUJI_DGRP_CONV_FILM) return conversion_film() != 0u;
    if (disp_grp == FUJI_DGRP_FACE_EYE || disp_grp == FUJI_DGRP_MOV_FACE_EYE) return g_pro_menu_state.pro_subject_af != 0u;
    if (disp_grp == FUJI_DGRP_MF_ASSIST || disp_grp == FUJI_DGRP_MOV_MF_ASSIST) {
        return g_pro_menu_state.values[PRO_MENU_MF_GREEN_PDAF] != 0u;
    }
    if (disp_grp == FUJI_DGRP_DRANGE) return HAS_DR800 && g_pro_menu_state.pro_dr_mode != 0u;
    if (disp_grp == FUJI_DGRP_DRP) return g_pro_menu_state.pro_drp_mode != 0u;
    if (disp_grp == FUJI_DGRP_SMOOTH_SKIN) return g_pro_menu_state.pro_skin_mode != 0u;
    if (disp_grp == FUJI_DGRP_RAW_REC) return g_pro_menu_state.pro_raw_rec_mode != 0u;
    if (disp_grp == FUJI_DGRP_RAW_BIT) return 0u;
    if (disp_grp == FUJI_DGRP_MOVIE_PIXEL) {
        uint8_t v = __atomic_load_n(PRO_MOV_PIX_MODE_PTR, __ATOMIC_ACQUIRE);
        return (v >= PRO_MOV_PIX_VAL_BASE && v <= PRO_MOV_PIX_VAL_LAST) ? 1u : 0u;
    }
    if (disp_grp == FUJI_DGRP_MOVIE_FPS) {
        uint8_t v = __atomic_load_n(PRO_MOV_FPS_MODE_PTR, __ATOMIC_ACQUIRE);
        return (v >= PRO_MOV_FPS_VAL_BASE && v <= PRO_MOV_FPS_VAL_LAST) ? 1u : 0u;
    }
    if (disp_grp == FUJI_DGRP_MOVIE_BITRATE) {
        uint8_t br = __atomic_load_n(PRO_VID_BR_MODE_PTR, __ATOMIC_ACQUIRE);
        return (br >= PRO_MOV_BR_VAL_BASE && br <= PRO_MOV_BR_VAL_LAST) ? 1u : 0u;
    }
    if (disp_grp == FUJI_DGRP_MOVIE_FMT) {
        uint8_t v = __atomic_load_n(PRO_MOV_FMT_MODE_PTR, __ATOMIC_ACQUIRE);
        return (v >= PRO_MOV_FMT_VAL_BASE && v <= PRO_MOV_FMT_VAL_LAST) ? 1u : 0u;
    }
    return 0u;
}

static inline uint32_t is_pro_interesting_pred_pair(uint16_t disp_grp, uint32_t item_val) {
    if (is_pro_dgrp(disp_grp) || is_subj_icon_dgrp(disp_grp)) return 1u;
    if (is_pro_parent_item(disp_grp, item_val)) return 1u;
    if (disp_grp == FUJI_DGRP_DRV_MENU && item_val >= PRO_DRV_VAL_BASE && item_val <= PRO_DRV_VAL_LAST) return 1u;
    if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT && item_val >= PRO_PS_VAL_BASE && item_val <= PRO_PS_VAL_LAST) return 1u;
    if (is_pro_fsim_val(disp_grp, item_val) || is_pro_subj_val(disp_grp, item_val) ||
        is_pro_folded_iq_val(disp_grp, item_val)) return 1u;
    return 0u;
}

/* 2880 x 2160 records at 23.98, 24, 25 and 29.97p, 3840 x 2880 at 23.98 and 24p.
 * Both take the rate UHD shows. 3840 x 2880 selects 23.98p if it has not got that one.
 * Other rates are unavailable while it is selected. Any change of size
 * leaves it, so the row shown is always the row recorded. */
#define PRO_MOV_PIX_FULL 0x20u
#define PRO_MOV_PIX_GATE 0x21u
#define IS_GATE_ROW(v) ((v) == PRO_MOV_PIX_FULL || (v) == PRO_MOV_PIX_GATE)
#define FUJI_MOV_FPS_2997 3u
/* 75p stands on stock Full HD 16:9 at 59.94p. See pro_gate_table.c. */
#define FUJI_MOV_FPS_5994 5u
#if defined(__arm__)
#define FUJI_UI_BLOCK ((const volatile uint8_t *)0x01c97eb8u)
static uint32_t gate_row_on(void) {
    uint32_t set = pro_gate_selected ? pro_gate_selected((const uint8_t *)FUJI_UI_BLOCK) : 0u;
    return set == PRO_GATE_TABLE_43 || set == PRO_GATE_TABLE_FULL;
}
/* No feature switch here: the bitrate rows need this limit in every build. */
/* Tier 2 is 600 Mb/s, 3 is 720. */
static uint32_t rate_too_big(uint32_t tier) {
    return FUJI_UI_BLOCK[0] == 44u && !pro_movie_size_fits(FUJI_UI_BLOCK[0x6c], tier == 2u ? 600000000u : 720000000u);
}
static uint32_t fhd_shown(void) {
    return FUJI_UI_BLOCK[0] == 44u && FUJI_UI_BLOCK[0x6c] == 7u && FUJI_UI_BLOCK[0x70] == 2u;
}

/* UHD and this row share every stock setting. No live view restart is asked for here: the gate gives our movie rows
 * stock's answer, so stock asks once after every store, also when the list opens on the row in use. */
#define STOCK_COMMIT ((void (*)(uint32_t, uint32_t))0x0215DEBCu)
/* Stock keeps one chosen rate. A size that has not got it shows a lower one, and Full HD brings 59.94p back.
 * Storing a rate for a row of ours would lose that choice. It is kept here, plus 1, and put back when the row is left,
 * unless a rate was chosen on it. The size stored next (0x011801F4) works out the rate shown.
 * Stock keeps the rate twice, in 0x408 for +0x6E and in 0x409 for +0x6F, and a chosen rate goes into both (0x02165494).
 * Both are kept and put back. With two different rates a clip may never end:
 * it ends at a whole second of +0x6E (0x02333650), its one-second buffer is full by the pictures of +0x6F (0x02333154),
 * and stock waits for a part-filled last buffer for ever. tests/replay_rate_pair.py runs both. */
#define RATE_KEPT(group) ((uint32_t (*)(uint32_t, uint32_t))0x01021470u)(group, 0u)
static uint8_t s_rate_chosen, s_rate_play, s_rate_nested;      /* s_rate_play counts only while s_rate_chosen is set */
static void gate_rate_back(void) {
    /* One call, run twice: for two the compiler keeps the address in a register, and the wait guard can't read that. */
    if (s_rate_chosen) for (uint32_t play = 0u; play < 2u; ++play)
        ((void (*)(uint32_t, uint32_t, uint32_t))0x01021450u)(play ? FUJI_DGRP_MOVIE_PLAY_FPS : FUJI_DGRP_MOVIE_FPS,
                                                              play ? s_rate_play : s_rate_chosen - 1u, 0u);
    s_rate_chosen = 0u;
}
/* UHD is set. The rate must be one this row has. */
static void gate_rate_fit(uint32_t row) {
    uint32_t full = row == PRO_MOV_PIX_FULL, rate = pro_movie_rate(FUJI_UI_BLOCK);
    uint32_t chosen = RATE_KEPT(FUJI_DGRP_MOVIE_FPS), play = RATE_KEPT(FUJI_DGRP_MOVIE_PLAY_FPS);
    if (rate <= (uint32_t)(full ? PRO_GATE_FULL_LAST : PRO_GATE_43_LAST)) return;
    s_rate_nested = 1u;
    STOCK_COMMIT(FUJI_DGRP_MOVIE_FPS, full ? 0u : PRO_GATE_43_LAST);
    s_rate_nested = 0u;
    s_rate_chosen = chosen < 0xFFu && play < 0xFFu ? (uint8_t)(chosen + 1u) : 0u;
    s_rate_play = (uint8_t)play;
}
static void gate_row_commit(uint16_t group, uint32_t value) {
    if (!HAS_43 && !HAS_FULL && !HAS_75P) return;
    if (group == FUJI_DGRP_MOVIE_FPS) {
        /* Opening the rate list stores the rate in use once more. That is no choice. */
        if (!s_rate_nested && value != pro_movie_rate(FUJI_UI_BLOCK)) s_rate_chosen = 0u;
        uint32_t was75 = *PRO_MOV_FPS_MODE_PTR == PRO_MOV_FPS_VAL_BASE;
        uint32_t on75 = value == PRO_MOV_FPS_VAL_BASE;
        if (!was75 && !on75) return;
        /* As below: the stock rate first, because choosing one drops this row. */
        if (on75 && pro_movie_rate(FUJI_UI_BLOCK) != FUJI_MOV_FPS_5994)
            ((void (*)(uint32_t, uint32_t))0x0215DEBCu)(FUJI_DGRP_MOVIE_FPS, FUJI_MOV_FPS_5994);
        __atomic_store_n(PRO_MOV_FPS_MODE_PTR, on75 ? PRO_MOV_FPS_VAL_BASE : 0u, __ATOMIC_RELEASE);
        return;
    }
    if (group != FUJI_DGRP_MOVIE_PIXEL) return;
    uint32_t was = *PRO_MOV_PIX_MODE_PTR, on = IS_GATE_ROW(value);
    if (!IS_GATE_ROW(was) && !on) return;
    if (was != value) {
        __atomic_store_n(PRO_MOV_PIX_MODE_PTR, 0u, __ATOMIC_RELEASE);
        if (!IS_GATE_ROW(was)) s_rate_chosen = 0u;     /* left over from a row that something else dropped */
        gate_rate_back();
        /* UHD first: it may bring a rate this row has. Then the rate: choosing one drops a row that is not in effect. */
        if (on) {
            STOCK_COMMIT(FUJI_DGRP_MOVIE_PIXEL, 0u);
            gate_rate_fit(value);
        }
    }
    __atomic_store_n(PRO_MOV_PIX_MODE_PTR, on ? (uint8_t)value : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(PRO_MOV_FPS_MODE_PTR, 0u, __ATOMIC_RELEASE);
}
#else
static uint32_t gate_row_on(void) { return 0u; }
static uint32_t rate_too_big(uint32_t tier) { (void)tier; return 0u; }
static uint32_t fhd_shown(void) { return 0u; }
static void gate_row_commit(uint16_t group, uint32_t value) { (void)group; (void)value; }
#endif

#define IS_RAW_ROW(v) (HAS_RAW && (v) >= 8u && (v) <= 10u)      /* 4K, 2.3K, 3K */
/* 23.98p to 25p, and 29.97p for the two smaller sizes. The same limits as k_area in pro_movie_raw.c. */
static uint32_t raw_shown(uint32_t row) {
    return HAS_RAW && FUJI_UI_BLOCK[0] == 44u && FUJI_UI_BLOCK[0x6c] == 8u && FUJI_UI_BLOCK[0x573] != 1u &&
           FUJI_UI_BLOCK[0x70] == 2u && FUJI_UI_BLOCK[0x6e]-1u < (row == 8u ? 3u : 4u) && !gate_row_on();
}

static uint32_t gate_rate_blocked(uint16_t group, uint32_t value) {
    return group == FUJI_DGRP_MOVIE_FPS && value <= FUJI_MOV_FPS_STOCK_VAL_MAX &&
           value > (uint32_t)(*PRO_MOV_PIX_MODE_PTR == PRO_MOV_PIX_FULL ? PRO_GATE_FULL_LAST : PRO_GATE_43_LAST) && gate_row_on();
}

/* Native movie/Q rows and direct extension rows name the same requests.
 * Queries are side-effect free. Only an actual commit records a refusal.
 * Builds without the format module must leave these choices disabled. */
static uint32_t movie_choice_blocked(uint16_t group, uint32_t value, uint32_t commit) {
    uint32_t og = 0u, hf = 0u;
    switch (group) {
        /* 600 and 720 Mb/s do not fit the stock Full HD buffers. See pro_movie_limit.c. */
        case FUJI_DGRP_MOVIE_BITRATE:
            return (value == PRO_MOV_BR_VAL_BASE+1u || value == PRO_MOV_BR_VAL_BASE+2u) && rate_too_big(value-PRO_MOV_BR_VAL_BASE+1u);
        case PRO_DGRP_BASE + PRO_MENU_PRO_VID_BITRATE: return (value == 2u || value == 3u) && rate_too_big(value);
        case FUJI_DGRP_MOVIE_PIXEL:
            return IS_GATE_ROW(value) && !HAS_GATE_ROW(value);
        case FUJI_DGRP_MOVIE_FPS:
            if (gate_rate_blocked(group, value)) return 1u;
            if (value == PRO_MOV_FPS_VAL_BASE) return !HAS_75P || !fhd_shown();
            if (value < PRO_MOV_FPS_VAL_BASE || value > PRO_MOV_FPS_VAL_LAST) return 0u;
            hf = value - PRO_MOV_FPS_VAL_BASE + 1u;
            break;
        case PRO_DGRP_BASE + PRO_MENU_OPEN_GATE_43:
            if (value != 1u && value != 2u) return 0u;
            og = value;
            break;
        case PRO_DGRP_BASE + PRO_MENU_PRO_RECORD_MODE:
            if (value == 3u || value == 4u) og = value - 2u;
            /* RAW: 4K 16:9 up to 25p or 29.97p. See pro_movie_raw.c. */
            else if (IS_RAW_ROW(value)) return !raw_shown(value);
            else if (value == 6u || value == 10u) hf = value == 6u ? 1u : 2u;
            /* MJPEG: Full HD 16:9 up to 29.97p. See pro_movie_mjpeg.c. */
            else return value == 7u && (!HAS_MJPEG || !fhd_shown() || pro_movie_rate(FUJI_UI_BLOCK) > FUJI_MOV_FPS_2997);
            break;
        default: return 0u;
    }
    if (!pro_format_movie_reject_reason || !pro_format_movie_check_request) return 1u;
    return commit ? pro_format_movie_check_request(og, hf) : pro_format_movie_reject_reason(og, hf);
}

/* CLARITY SPEED is not in every build. Without it an old My Menu entry of the row is hidden, and its list takes nothing. */
#ifdef PRO_CLARITY_AHEAD
#define OR_NO_CLARITY_ROW(value)
#else
#define OR_NO_CLARITY_ROW(value) || (value) == PRO_ITEM_VAL_BASE + PRO_MENU_ASYNC_CLARITY
#endif
/* The same for MJPEG / RAW MOVIE without either of them, and for ES SHORT LAG. */
#if defined(PRO_MJPEG) || defined(PRO_MOVIE_RAW)
#define OR_NO_RECORD_ROW(value)
#else
#define OR_NO_RECORD_ROW(value) || (value) == PRO_ITEM_VAL_BASE + PRO_MENU_PRO_RECORD_MODE
#endif
#ifdef PRO_ES_SHORT
#define OR_NO_ES_SHORT_ROW(value)
#else
#define OR_NO_ES_SHORT_ROW(value) || (value) == PRO_ITEM_VAL_BASE + PRO_MENU_ES_SHORT
#endif
/* LCD REFRESH has a group of its own, so that a kit can go without it. A choice saved by another kit then does nothing. */
#ifdef PRO_LCD_REFRESH
#define OR_NO_LCD_ROW(value)
#else
#define OR_NO_LCD_ROW(value) || (value) == PRO_ITEM_VAL_BASE + PRO_MENU_REAR_LCD_REFRESH
#endif

/* Never pass stale extension IDs through to a stock settings writer. */
static uint32_t unsupported_row(uint16_t group, uint32_t value) {
    switch (group) {
        /* The sizes and rates of this list stand on the stock rows. */
        case PRO_DGRP_BASE + PRO_MENU_PRO_RECORD_MODE: return value && (value != 7u || !HAS_MJPEG) && !IS_RAW_ROW(value);
        case FUJI_DGRP_DRV_MENU:
            return drive_of_value(group, value) && (movie_active() || !mode_offered(drive_of_value(group, value)->menu));
        /* A row this build leaves out, also when an old My Menu entry still names it. */
        case FUJI_DGRP_MENUCOM_ITEM: return value >= PRO_ITEM_VAL_BASE && value <= PRO_ITEM_VAL_LAST &&
                                            (!mode_offered(value - PRO_ITEM_VAL_BASE) || drive_of_menu(value - PRO_ITEM_VAL_BASE) ||
                                             fold_of_menu(value - PRO_ITEM_VAL_BASE) || value == PRO_ITEM_VAL_BASE + PRO_MENU_STARLIGHT_MODE ||
                                             value == PRO_ITEM_VAL_BASE + PRO_MENU_SOFT_SLEEP OR_NO_CLARITY_ROW(value)
                                             OR_NO_RECORD_ROW(value) OR_NO_ES_SHORT_ROW(value) OR_NO_LCD_ROW(value));
#ifndef PRO_CLARITY_AHEAD
        case PRO_DGRP_BASE + PRO_MENU_ASYNC_CLARITY: return value != 0u;
#endif
#ifndef PRO_LCD_REFRESH
        case PRO_DGRP_BASE + PRO_MENU_REAR_LCD_REFRESH: return value != 0u;
#endif
        case FUJI_DGRP_POWER: return value == PRO_PWR_VAL_LAST; /* SOFT SLEEP */
        case PRO_DGRP_BASE + PRO_MENU_SOFT_SLEEP: return 1u;
        /* AUTO SUBJECT and its old icon list. */
        case FUJI_DGRP_FACE_EYE:
        case FUJI_DGRP_MOV_FACE_EYE: return value == PRO_SUBJ_VAL_AUTO_AI;
        case 0x0810u: return 1u;                               /* the icon list AUTO SUBJECT had */
        case FUJI_DGRP_DRV_PIXEL_SHIFT: return value >= PRO_PS_VAL_BASE && value <= PRO_PS_VAL_LAST;
        case FUJI_DGRP_RAW_BIT: return value > FUJI_RAW_BIT_STOCK_VAL_MAX;
        /* The 1:1 crop does not record its own size. */
        case FUJI_DGRP_MOVIE_PIXEL: return value == PRO_MOV_PIX_VAL_LAST || (IS_GATE_ROW(value) && !HAS_GATE_ROW(value));
        case FUJI_DGRP_MOVIE_FPS: return value > PRO_MOV_FPS_VAL_BASE || (value == PRO_MOV_FPS_VAL_BASE && !HAS_75P);
        case PRO_DGRP_BASE + PRO_MENU_OPEN_GATE_43: return value == 3u;
        case FUJI_DGRP_MOV_FILM_SIM:
            if (is_still_only_film(value)) return 1u;
            /* fall through */
        case FUJI_DGRP_FILM_SIM:
            return value == PRO_FSIM_VAL_USER_CUBE_LUT && !cube_supported();
        case FUJI_DGRP_DRANGE: return value == PRO_DR_VAL_LAST || (value == PRO_DR_VAL_BASE && !HAS_DR800);
        case FUJI_DGRP_MOVIE_FMT: return is_pro_folded_iq_val(group, value);
        default: return 0u;
    }
}

/* NATURAL and NATURAL REPRO replace the camera's colour and stand on the standard film. They are chosen in
 * COLOUR PIPELINE. The film lists keep their rows, never shown, so the greyed FILM SIMULATION can name the one that is on.
 * 0 = as before, 2 = greyed and passed over, as stock does with a setting that has no effect, 3 = hidden. */
static uint32_t film_row_off(uint16_t group, uint32_t value) {
    if (group == FUJI_DGRP_FILM_SIM && is_still_only_film(value)) return 3u;
    if (group != FUJI_DGRP_FILM_SIM && group != FUJI_DGRP_FILM_SIM_ACROS && group != FUJI_DGRP_FILM_SIM_MONO &&
        !(group == FUJI_DGRP_MENUCOM_ITEM && value == FUJI_ITEM_FILM_SIM)) return 0u;
    return !movie_active() && gfx_pro_native_menus_get_val(PRO_MENU_COLOUR_PIPELINE) ? 2u : 0u;
}

static uint32_t menu_option_available(uint32_t idx, uint32_t val) {
    if (val > PRO_JOINED && val < PRO_BLOCKED && joined_menu(idx) != PRO_NO_MENU)
        return val - PRO_JOINED < k_pro_menus[joined_menu(idx)].opt_count && mode_offered(joined_menu(idx));
    if (val >= k_pro_menus[idx].opt_count || (val && !mode_offered(idx))) return 0u;
#ifndef PRO_HDR_JPEG
    if (idx == PRO_MENU_PRO_JPEG_HDR && val > 2u) return 0u;
#endif
    if (idx == PRO_MENU_CUSTOM_3D_LUT && (val == 1u || val == 2u))
        return cube_supported();
    if ((idx == PRO_MENU_CUSTOM_RECIPES && val == 3u) || (idx == PRO_MENU_ADAPTED_LENSES && val))
        return g_pro_card_reader;
    if (idx == PRO_MENU_FLOG2_GAMUT && val == 7u)
        return g_pro_card_reader || (gfx_pro_hwlut_user_log && pro_real_log_fits(gfx_pro_hwlut_user_log()));
    return 1u;
}

/* What this choice of ES FAST / PRESHOT does right now: 1 = 12-bit RAW, 2 = stock's pre-shoot drive. LIVE GND can use neither. */
extern uint32_t gfx_pro_shoot_es_effect(uint32_t choice) __attribute__((weak));
static uint32_t es_effect(uint32_t choice) {
    return choice && !movie_active() && gfx_pro_shoot_es_effect ? gfx_pro_shoot_es_effect(choice) : 0u;
}

/* The row that has to be turned off before this choice can be used, or PRO_NO_MENU.
 * A row that is on itself is never blocked, so there is always a way back. */
/* pro_multiframe.c says in which drives a photo gets the gradient. 2 is stock's pre-shoot drive: es_effect answers
 * for that one, because the number changes only after the menu is closed. */
static uint32_t gnd_drive(void) {
#if defined(__arm__)
    return movie_active() || *(volatile const uint8_t *)(uintptr_t)0x01C97EBCu == 2u || pro_mf_gnd_drive();
#else
    return 1u;
#endif
}

static uint32_t blocked_by(uint32_t idx, uint32_t val) {
    static const uint8_t k_mf_row[] = { PRO_NO_MENU, PRO_MENU_LIVE_ND, PRO_MENU_DRIVE_SW_DGO,
                                        PRO_MENU_LIVE_GND, PRO_MENU_STAR_TRAILS, PRO_MENU_FOCUS_STACK };
#ifdef PRO_SAVED_SERIES
    /* The rows for saved photos exclude each other. LIVE GND works while shooting, beside them. */
    const uint32_t mf = pro_ser_mode(), nd = 0u, gnd = pro_mf_mode() == PRO_MF_GND;
#else
    const uint32_t mf = pro_mf_mode(), nd = mf == PRO_MF_ND, gnd = mf == PRO_MF_GND;
#endif
    if (drive_of_menu(idx)) return drive_blocked_by(idx);
    if (!val) return PRO_NO_MENU;
    if (idx == PRO_MENU_FLOG2_GAMUT) {   /* also when it is on: it does nothing then */
        const uint32_t log = fuji_stock_log();
        if (pro_real_log_value(val)) return log == 1u ? PRO_NO_MENU : log ? BY_HLG : BY_NO_F_LOG;
        return log ? (log == 2u ? BY_HLG : BY_F_LOG) : PRO_NO_MENU;
    }
    if (idx == PRO_MENU_ES_FAST_PRESHOT) {
        if (gnd && !gfx_pro_native_menus_get_val(idx) && es_effect(val)) return PRO_MENU_LIVE_GND;
        return val >= 2u && nd ? PRO_MENU_LIVE_ND : PRO_NO_MENU;
    }
    if (gfx_pro_native_menus_get_val(idx)) return PRO_NO_MENU;
    if (idx == PRO_MENU_BULB_TIMER)
        return nd && !gfx_pro_native_menus_get_val(PRO_MENU_EXT_SHUTTER) ? PRO_MENU_LIVE_ND : PRO_NO_MENU;
    if (idx == PRO_MENU_SHUTTER_ANGLE)
        return gfx_pro_native_menus_get_val(PRO_MENU_SYNCHRO_SCAN) ? PRO_MENU_SYNCHRO_SCAN : PRO_NO_MENU;
    if (idx == PRO_MENU_SYNCHRO_SCAN)
        return gfx_pro_native_menus_get_val(PRO_MENU_SHUTTER_ANGLE) ? PRO_MENU_SHUTTER_ANGLE : PRO_NO_MENU;
#ifdef PRO_SAVED_SERIES
    if (series_mode(idx)) return k_mf_row[mf];
#else
    if (!capture_mode(idx)) return PRO_NO_MENU;
    if (mf != PRO_MF_OFF) return k_mf_row[mf];
#endif
    if (idx == PRO_MENU_LIVE_GND) {
        const uint32_t es = es_effect(gfx_pro_native_menus_get_val(PRO_MENU_ES_FAST_PRESHOT));
        if (es) return es & 2u ? BY_PRE : PRO_MENU_ES_FAST_PRESHOT;
        if (!gnd_drive()) return BY_DRIVE;
    }
    return PRO_NO_MENU;
}

/* A colour look and a log profile replace each other, so neither is greyed. The one that is off
 * names the other: LOG ON, or LOOK for a custom film or LUT. */
static uint32_t replaced_by(uint32_t idx) {
    if (idx == PRO_MENU_CUSTOM_3D_LUT && gfx_pro_native_menus_get_val(PRO_MENU_FLOG2_GAMUT)) return PRO_MENU_FLOG2_GAMUT;
    uint32_t film = __atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE);
    if (film == PRO_FSIM_VAL_USER_CUBE_LUT && !cube_supported()) film = 0u;   /* kept from an older build, no look */
    if (idx == PRO_MENU_FLOG2_GAMUT && (gfx_pro_native_menus_get_val(PRO_MENU_CUSTOM_3D_LUT) || film)) return PRO_MENU_CUSTOM_3D_LUT;
    return PRO_NO_MENU;
}

/* What blocks the whole row: every choice but OFF. ES FAST / PRESHOT can have PRE free while 12 BIT is not. */
static uint32_t row_blocked_by(uint32_t idx) {
    const uint32_t by = blocked_by(idx, 1u);
    return idx == PRO_MENU_ES_FAST_PRESHOT && blocked_by(idx, 2u) == PRO_NO_MENU ? PRO_NO_MENU : by;
}

/* Row value of the Shooting and Movie tabs: greyed while every choice but OFF is blocked. */
static uint32_t row_blocked(uint16_t group, uint32_t value) {
    if (group != FUJI_DGRP_MENUCOM_ITEM || value < PRO_ITEM_VAL_BASE || value > PRO_ITEM_VAL_LAST) return 0u;
    if (value - PRO_ITEM_VAL_BASE == PRO_MENU_FLOG2_GAMUT) return fuji_stock_log() == 2u;   /* HLG without F-LOG, the others with it */
    return row_blocked_by(value - PRO_ITEM_VAL_BASE) != PRO_NO_MENU;
}

/* BIRD, ANIMAL and VEHICLE travel through the stock face list, and HUMAN / EYE is stock face detection.
 * All need stock FACE DETECTION ON. Refuse them while it is OFF. Never change it here. */
#if defined(__arm__)
static uint32_t stock_menu_get(uint32_t group);

/* Live View ignores a film it already has. This is the end of the stock setter, the part that
 * asks for a new picture, so a look can change while the film below stays 0. */
static void refresh_live_view(void) {
#if defined(__arm__)
    ((void (*)(void))0x023785DCu)();
#endif
}
static uint32_t subject_blocked(uint16_t group, uint32_t value) {
    if (is_subj_icon_dgrp(group)) {
        uint32_t k = (uint32_t)(group - PRO_SUBJ_ICON_DGRP_BASE);
        if (value || k >= PRO_SUBJ_ROWS) return 0u;
        value = k_pro_subj_opts[k].item_val;
        group = movie_active() ? FUJI_DGRP_MOV_FACE_EYE : FUJI_DGRP_FACE_EYE;
    }
    return is_pro_subj_val(group, value) && stock_menu_get(group) == 1u;
}
#else
#define subject_blocked(group, value) 0u
#endif

static void cancel_check(void);
static uint32_t menu_store(uint16_t disp_grp, uint32_t item_val);
#include "pro_menu_fold.inc"

/* Hook 1: menu_pred @ 0x02170F44 — 0 = enabled, 1 = grayed, 3 = hidden. */
uint32_t gfx_pro_hook_menu_pred(uint16_t disp_grp, uint32_t item_val, uint32_t *out_ret) {
    cancel_check();                         /* first: which rows of the page are grey depends on what BACK brings back */
    if (pro_af_group(disp_grp)) {
        if (out_ret) *out_ret = pro_af_pred(disp_grp - AFOPT_FIRST, item_val);
        return 1u;
    }
#ifdef PRO_FEATURE_TESTS
    if (pro_trial_group(disp_grp)) {
        if (out_ret) *out_ret = pro_trial_pred(disp_grp - TRIAL_FIRST, item_val);
        return 1u;
    }
#endif
    if (fold_of(disp_grp, item_val)) {
        if (out_ret) *out_ret = fold_pred(fold_of(disp_grp, item_val), item_val - PRO_FOLD_VAL);
        return 1u;
    }
    if (unsupported_row(disp_grp, item_val)) {
        if (out_ret) *out_ret = 3u;
        return 1u;
    }
    if (film_row_off(disp_grp, item_val)) {
        if (out_ret) *out_ret = film_row_off(disp_grp, item_val);
        return 1u;
    }
    if (movie_choice_blocked(disp_grp, item_val, 0u)) {
        /* 2 is the stock answer for a rate the selected size does not have. */
        if (out_ret) *out_ret = gate_rate_blocked(disp_grp, item_val) ? 2u : 1u;
        return 1u;
    }
    if (subject_blocked(disp_grp, item_val)) {
        if (out_ret) *out_ret = 1u;
        return 1u;
    }
    if (!is_pro_interesting_pred_pair(disp_grp, item_val)) {
        return 0u;
    }
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u;

    if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE);
        if (out_ret != NULL) {
            const ProDriveMode *d = drive_of_menu(idx);
            *out_ret = d ? drive_value_pred(d, item_val) :
                       !menu_option_available(idx, item_val) ? 3u : blocked_by(idx, item_val) != PRO_NO_MENU;
        }
        handled = 1u;
    } else if (is_subj_icon_dgrp(disp_grp)) {
        if (out_ret != NULL) {
            *out_ret = (item_val == 0u) ? 0u : 3u;
        }
        handled = 1u;
    } else if (is_pro_parent_item(disp_grp, item_val)) {
        if (out_ret != NULL) {
            *out_ret = row_blocked(disp_grp, item_val);
        }
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_MENU &&
               item_val >= PRO_DRV_VAL_BASE && item_val <= PRO_DRV_VAL_LAST) {
        if (out_ret != NULL) {
            *out_ret = 0u;
        }
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT &&
               item_val >= PRO_PS_VAL_BASE && item_val <= PRO_PS_VAL_LAST) {
        if (out_ret != NULL) {
            *out_ret = 0u;
        }
        handled = 1u;
    } else if (is_pro_fsim_val(disp_grp, item_val) || is_pro_subj_val(disp_grp, item_val) ||
               is_pro_folded_iq_val(disp_grp, item_val)) {
        if (out_ret != NULL) {
            *out_ret = disp_grp == FUJI_DGRP_DRANGE && !pro_picture_dr_ready();
        }
        handled = 1u;
    }

    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_MENU);
    return handled;
}

/* Hook 2: menu_get @ 0x021697E4 — u32(u16 disp_grp) */
static uint32_t card_kind(uint32_t idx) {
    return idx == PRO_MENU_CUSTOM_3D_LUT ? PRO_CARD_LUT : idx == PRO_MENU_CUSTOM_RECIPES ? PRO_CARD_RECIPE :
           idx == PRO_MENU_ADAPTED_LENSES ? PRO_CARD_LENS : idx == PRO_MENU_FLOG2_GAMUT ? PRO_CARD_LOG : PRO_CARD_KINDS;
}
#include "pro_menu_cancel.inc"

/* What a row has to say about its file: LOADING, or why it was refused. While something else is on, only for a moment. */
static uint32_t card_news(uint32_t idx, uint32_t on) {
    const uint32_t kind = card_kind(idx), says = kind < PRO_CARD_KINDS ? pro_card_row(kind) : 0u;
#ifdef __arm__
    /* The row's own list is opening: stock asks which row to mark. That is the choice that is on. */
    if (on && CANCEL_OPEN && ((const FujiMenuTable *)(uintptr_t)CANCEL_LIST)->disp_grp == PRO_DGRP_BASE + idx) return 0u;
#endif
    return says == PRO_CARD_LOADING || (says && (!on || pro_card_recent(kind))) ? PRO_REFUSED + says : 0u;
}

uint32_t gfx_pro_hook_menu_get(uint16_t disp_grp, uint32_t *out_ret) {
    cancel_check();
    card_check();
    if (pro_af_group(disp_grp)) {
        if (out_ret) *out_ret = pro_af_option(disp_grp - AFOPT_FIRST);
        return 1u;
    }
#ifdef PRO_FEATURE_TESTS
    if (pro_trial_group(disp_grp)) {
        if (out_ret) *out_ret = pro_trial_get(disp_grp - TRIAL_FIRST);
        return 1u;
    }
#endif
    const ProFold *fold = fold_of_group(disp_grp);
    if (fold && fold_now(fold)) {
        if (out_ret) *out_ret = fold_now(fold);
        return 1u;
    }
    if (!is_pro_interesting_get_dgrp(disp_grp)) {
        return 0u;
    }
    pro_menu_ensure_state_init();
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u;

    if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE);
        uint32_t val = gfx_pro_native_menus_get_val(idx), other = joined_menu(idx);
        if (drive_of_menu(idx)) val = drive_value(drive_of_menu(idx));
        else if (other != PRO_NO_MENU && gfx_pro_native_menus_get_val(other))
            val = PRO_JOINED + gfx_pro_native_menus_get_val(other);
        else if (idx == PRO_MENU_FLOG2_GAMUT && blocked_by(idx, val ? val : 1u) != PRO_NO_MENU)
            val = PRO_BLOCKED + blocked_by(idx, val ? val : 1u);
        else if (!val && idx != PRO_MENU_FLOG2_GAMUT && row_blocked_by(idx) != PRO_NO_MENU)
            val = PRO_BLOCKED + row_blocked_by(idx);
        else {
            const uint32_t by = val ? PRO_NO_MENU : replaced_by(idx), news = card_news(idx, val || by != PRO_NO_MENU);
            if (news) val = news;
            else if (by != PRO_NO_MENU) val = PRO_BLOCKED + by;
        }
        if (movie_choice_blocked(disp_grp, val, 0u) ||
            (idx == PRO_MENU_OPEN_GATE_43 && val == 3u)) val = 0u;
        if (out_ret != NULL) {
            *out_ret = val;
        }
        handled = 1u;
    } else if (is_subj_icon_dgrp(disp_grp)) {
        if (out_ret != NULL) {
            *out_ret = 0u;
        }
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_MENU) {
        const ProDriveMode *d = drive_now();
        if (d) {
            if (out_ret) *out_ret = d->value;
            handled = 1u;
        }
    } else if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT) {
        uint32_t ps = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_ps_mode, __ATOMIC_ACQUIRE);
        if (ps >= PRO_PS_VAL_BASE) {
            if (ps > PRO_PS_VAL_LAST) {
                gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, ps, (uint32_t)disp_grp);
            } else {
                if (out_ret != NULL) {
                    *out_ret = ps;
                }
                handled = 1u;
            }
        }
    } else if (disp_grp == FUJI_DGRP_CONV_FILM) {
        if (out_ret != NULL) *out_ret = conversion_film();
        handled = 1u;
    } else if (is_film_sim_group(disp_grp)) {
        uint32_t fs = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE);
        if (fs != 0u && !unsupported_row(disp_grp, fs)) {
            if (fs < PRO_FSIM_VAL_BASE || fs > PRO_FSIM_VAL_LAST) {
                gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, fs, (uint32_t)disp_grp);
            } else {
                if (out_ret != NULL) {
                    *out_ret = fs;
                }
                handled = 1u;
            }
        }
    } else if (disp_grp == FUJI_DGRP_FACE_EYE || disp_grp == FUJI_DGRP_MOV_FACE_EYE) {
        uint32_t sj = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_subject_af, __ATOMIC_ACQUIRE);
        if (sj > 1u) { /* 1 was AUTO: stock shows its own row */
            if (sj > PRO_SUBJ_VAL_COUNT) {
                gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, sj, (uint32_t)disp_grp);
            } else {
                if (out_ret != NULL) {
                    *out_ret = 0x0020u + sj; /* 0x22..0x25 */
                }
                handled = 1u;
            }
        }
    } else if (disp_grp == FUJI_DGRP_MF_ASSIST || disp_grp == FUJI_DGRP_MOV_MF_ASSIST) {
        uint32_t mf = (uint32_t)__atomic_load_n(&g_pro_menu_state.values[PRO_MENU_MF_GREEN_PDAF], __ATOMIC_ACQUIRE);
        if (mf >= 1u && mf <= PRO_MFA_VAL_COUNT) {
            if (out_ret != NULL) {
                *out_ret = PRO_MFA_VAL_BASE + (mf - 1u); /* 0x20..0x22 */
            }
            handled = 1u;
        }
    } else if (disp_grp == FUJI_DGRP_DRANGE) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_dr_mode, __ATOMIC_ACQUIRE);
        /* Below ISO 800 the camera really is at DR400, so show that. */
        if (HAS_DR800 && v == PRO_DR_VAL_BASE && pro_picture_dr_ready()) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_DRP) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_drp_mode, __ATOMIC_ACQUIRE);
        if (v >= PRO_DRP_VAL_BASE && v <= PRO_DRP_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_SMOOTH_SKIN) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_skin_mode, __ATOMIC_ACQUIRE);
        if (v >= PRO_SKIN_VAL_BASE && v <= PRO_SKIN_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_RAW_REC) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_raw_rec_mode, __ATOMIC_ACQUIRE);
        if (v >= PRO_RAW_REC_VAL_BASE && v <= PRO_RAW_REC_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_MOVIE_PIXEL) {
        uint32_t v = (uint32_t)__atomic_load_n(PRO_MOV_PIX_MODE_PTR, __ATOMIC_ACQUIRE);
        if (IS_GATE_ROW(v) && gate_row_on()) {
            if (out_ret) *out_ret = v;
            handled = 1u;
        }
    } else if (disp_grp == FUJI_DGRP_MOVIE_FPS) {
        uint32_t v = (uint32_t)__atomic_load_n(PRO_MOV_FPS_MODE_PTR, __ATOMIC_ACQUIRE);
        if (v >= PRO_MOV_FPS_VAL_BASE && v <= PRO_MOV_FPS_VAL_LAST && !movie_choice_blocked(disp_grp, v, 0u)) {
            if (out_ret) *out_ret = v;
            handled = 1u;
        }
    } else if (disp_grp == FUJI_DGRP_MOVIE_BITRATE) {
        uint32_t v = (uint32_t)__atomic_load_n(PRO_VID_BR_MODE_PTR, __ATOMIC_ACQUIRE);
        if (v >= PRO_MOV_BR_VAL_BASE && v <= PRO_MOV_BR_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_MOVIE_FMT) {
        uint32_t v = (uint32_t)__atomic_load_n(PRO_MOV_FMT_MODE_PTR, __ATOMIC_ACQUIRE);
        if (v >= PRO_MOV_FMT_VAL_BASE && v <= PRO_MOV_FMT_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    }

    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_MENU);
    return handled;
}

/* Hook 3: menu_gate @ 0x0215B650 — u32(u32 mode, u16 disp_grp, u32 item_val)
 * Verified from 0x0206c9b8..0x0206ca8c, 0x01f83848..0x01f83918, stock 0x608/0x451 probes,
 * and live 4-core emulator:
 *   - Container rows (parent items opening a child sub_tbl under 0x009/0x1DF/0x12D):
 *       return 0 on modes 1/2/3 so 0x0206ca80 & 0x0214e06c push sub_tbl cleanly.
 *   - Live-commit DRIVE left-column items (0x608, 0x20..0x22):
 *       MUST match stock 0x608 (mode1=1, mode2=0, mode3=0 = leaf_ok_ret) so scrolling
 *       UP/DOWN live-commits pro_drive_mode (RAM-only) and 0x01f3d040(POP)->0x01f3cc54
 *       ->0x02186214(0x608) restores the exact LIVE ND (idx 8) / LIVE GND (idx 9) cursor!
 *   - Leaf options (is_pro_dgrp 0x7D5..0x80C, PIXEL SHIFT 5..6, Film Sim Pro 0x20..0x23):
 *       mode == 1: return 1 so 0x0206ca7c dispatches 0x02137bf8 -> menu_commit!
 *       mode == 2: return 0 for synchronous immediate close (ZERO async BKUP wait!).
 *       mode == 3: return 0 (unlocked / allowed). */
uint32_t gfx_pro_hook_menu_gate(uint32_t mode, uint16_t disp_grp, uint32_t item_val, uint32_t *out_ret) {
    cancel_check();
    card_check();
    if (pro_af_group(disp_grp)) {
        if (out_ret) *out_ret = mode == 1u && !pro_af_pred(disp_grp - AFOPT_FIRST, item_val);
        return 1u;
    }
#ifdef PRO_FEATURE_TESTS
    if (pro_trial_group(disp_grp)) {
        if (out_ret) *out_ret = mode == 1u && !pro_trial_pred(disp_grp - TRIAL_FIRST, item_val);
        return 1u;
    }
#endif
    if (fold_of(disp_grp, item_val)) {
        if (out_ret) *out_ret = mode == 1u && !fold_pred(fold_of(disp_grp, item_val), item_val - PRO_FOLD_VAL);
        return 1u;
    }
    if (unsupported_row(disp_grp, item_val) || movie_choice_blocked(disp_grp, item_val, 0u) ||
        subject_blocked(disp_grp, item_val) || film_row_off(disp_grp, item_val)) {
        if (out_ret) *out_ret = 0u;
        return 1u;
    }
#if defined(__arm__) && (!PRO_GATE_43_CLOSED || defined(PRO_RATE_75P))
    /* Our movie sizes, 75p and bit rates answer as the stock row they stand on. With 0 for mode 3 stock (0x01F836DC) ends
     * the step at once and asks for no live view restart. Its key handling waits for that restart when a list opens
     * (0x02032974), and without it OK and RIGHT stay dead on the row in use. */
    if (is_pro_folded_iq_val(disp_grp, item_val) &&
        (disp_grp == FUJI_DGRP_MOVIE_PIXEL || disp_grp == FUJI_DGRP_MOVIE_FPS || disp_grp == FUJI_DGRP_MOVIE_BITRATE)) {
        uint32_t base = disp_grp == FUJI_DGRP_MOVIE_FPS ? FUJI_MOV_FPS_5994 : 0u;
        uint32_t r = ((uint32_t (*)(uint32_t, uint32_t, uint32_t))FUJI_HOOK_MENU_GATE_ADDR)(mode, disp_grp, base);
        if (out_ret) *out_ret = r;
        return 1u;
    }
#endif
    if (!is_pro_interesting_pred_pair(disp_grp, item_val)) {
        return 0u;
    }
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u;
    uint32_t leaf_ok_ret = (mode == 1u) ? 1u : 0u;

    if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE);
        const ProDriveMode *d = drive_of_menu(idx);
        uint32_t valid = d ? !drive_value_pred(d, item_val) :
                         menu_option_available(idx, item_val) && blocked_by(idx, item_val) == PRO_NO_MENU;
        if (out_ret != NULL) {
            /* Out-of-range Pro option: return 0 on ALL modes (1/2/3) so 0x0206C9B8
             * never commits it and 0x01F83848 never enters infinite async BKUP wait! */
            *out_ret = valid ? leaf_ok_ret : 0u;
        }
        handled = 1u;
    } else if (is_subj_icon_dgrp(disp_grp)) {
        if (out_ret != NULL) {
            *out_ret = (item_val == 0u) ? leaf_ok_ret : 0u;
        }
        handled = 1u;
    } else if (is_pro_parent_item(disp_grp, item_val)) {
        if (out_ret != NULL) {
            *out_ret = 0u;
        }
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_MENU &&
               item_val >= PRO_DRV_VAL_BASE && item_val <= PRO_DRV_VAL_LAST) {
        /* Matches all 8 stock DRIVE modes (0x00..0x0E): mode1=1, mode2=0, mode3=0! */
        if (out_ret != NULL) {
            *out_ret = leaf_ok_ret;
        }
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT &&
               item_val >= PRO_PS_VAL_BASE && item_val <= PRO_PS_VAL_LAST) {
        if (out_ret != NULL) {
            *out_ret = leaf_ok_ret;
        }
        handled = 1u;
    } else if (is_pro_fsim_val(disp_grp, item_val) || is_pro_subj_val(disp_grp, item_val) ||
               is_pro_folded_iq_val(disp_grp, item_val)) {
        /* Synchronous RAM-only commit (mode1=1, mode2=0, mode3=0; zero BKUP!)
         * Stock answers 0, 0, 1 for the RAW CONVERSION list, which is applied and never committed. */
        if (out_ret != NULL) {
            *out_ret = disp_grp == FUJI_DGRP_CONV_FILM ? mode == 3u : leaf_ok_ret;
        }
        handled = 1u;
    }

    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_MENU);
    return handled;
}

/* What colours the picture: a recipe, our film, a 3D LUT and a log curve. */
static uint32_t look_now(void) {
    return (uint32_t)__atomic_load_n(&g_pro_menu_state.values[PRO_MENU_CUSTOM_RECIPES], __ATOMIC_ACQUIRE) << 24 |
           (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE) << 16 |
           (uint32_t)__atomic_load_n(&g_pro_menu_state.values[PRO_MENU_CUSTOM_3D_LUT], __ATOMIC_ACQUIRE) << 8 |
           __atomic_load_n(&g_pro_menu_state.values[PRO_MENU_FLOG2_GAMUT], __ATOMIC_ACQUIRE);
}

/* Hook 4: menu_commit @ 0x0215DEBC — void(u16 disp_grp, u32 item_val)
 * STRICTLY RAM-ONLY: never touches stock BKUP! Syncs orthogonal Glass/Starlight themes live! */
static void leave_log(void) {
    __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_FLOG2_GAMUT], 0u, __ATOMIC_RELEASE);
}

/* A timed bulb, pre-shot frames and LIVE ND exclude each other. The menu greys them
 * (blocked_by). Should a choice still arrive, the last one wins: LIVE ND turns the others off here, and they turn it off in prepare_option. */
static void nd_wins(void) {
    uint8_t *v = g_pro_menu_state.values;
    uint32_t es = __atomic_load_n(&v[PRO_MENU_ES_FAST_PRESHOT], __ATOMIC_ACQUIRE);
    __atomic_store_n(&v[PRO_MENU_EXT_SHUTTER], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&v[PRO_MENU_BULB_TIMER], 0u, __ATOMIC_RELEASE);
    if (es >= 2u) __atomic_store_n(&v[PRO_MENU_ES_FAST_PRESHOT], es == 3u ? 1u : 0u, __ATOMIC_RELEASE);
}


/* 1 when the LUT is in memory. Otherwise it is being read, and this choice comes again when it is complete. */
static uint32_t card_lut(uint32_t group, uint32_t val) {
    return (gfx_pro_hwlut_has_user_cube && gfx_pro_hwlut_has_user_cube()) || card_kept(PRO_MENU_CUSTOM_3D_LUT, val) ||
           pro_card_use(PRO_CARD_LUT, group, val, 0);
}

/* The same for a log curve. A curve that makes no sense changes nothing. The two places take turns, so a picture that
 * is being set up never sees half a curve. */
static uint32_t card_log(uint32_t val) {
    static ProSdLogProfile s_file[2];
    uint32_t n;
    if (gfx_pro_hwlut_has_user_flog && gfx_pro_hwlut_has_user_flog()) return pro_real_log_fits(gfx_pro_hwlut_user_log());
    if (card_kept(PRO_MENU_FLOG2_GAMUT, val)) return 1u;
    if (!pro_card_use(PRO_CARD_LOG, PRO_DGRP_BASE + PRO_MENU_FLOG2_GAMUT, val, 0)) return 0u;
    const char *text = pro_card_text(PRO_CARD_LOG, &n);
    ProSdLogProfile *p = &s_file[gfx_pro_hwlut_user_log() == s_file];
    if (n != PRO_LOG_SD_HDR_BYTES + PRO_LOG_SD_PARAM_BYTES || !pro_log_parse_sd_profile((const uint8_t *)text, n, p) || !pro_real_log_fits(p)) {
        pro_card_bad(PRO_CARD_LOG);
        return 0u;
    }
    gfx_pro_hwlut_stage_sd_log(p);
    return 1u;
}

/* The user picked another look: a file on its way no longer counts. */
static void drop_looks(void) {
    if (s_opening) return;                                  /* stock stores the marked row when it opens a list */
    pro_card_drop(PRO_CARD_LUT);
    pro_card_drop(PRO_CARD_LOG);
}

/* Validate inputs and acquire the engine before publishing UI state. */
static uint32_t prepare_option(uint32_t idx, uint32_t val) {
    if (!menu_option_available(idx, val)) return 0u;
    if (idx == PRO_MENU_CUSTOM_RECIPES) return (val == 3u && card_kept(idx, val)) || pro_recipe_select(val);
    if (idx == PRO_MENU_ADAPTED_LENSES) return (val && card_kept(idx, val)) || pro_lens_select(val);
#ifdef PRO_USB_DIAGNOSTICS
    if (idx == PRO_MENU_USB_DIAG) return pro_usb_diag_select(val);
#endif
    if (idx == PRO_MENU_CUSTOM_3D_LUT || idx == PRO_MENU_FLOG2_GAMUT) drop_looks();
    if (idx == PRO_MENU_CUSTOM_3D_LUT && val) {
        if (val <= 2u && !card_lut(PRO_DGRP_BASE + idx, val)) return 0u;
        leave_log();
        __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, 0u, __ATOMIC_RELEASE);
    } else if (idx == PRO_MENU_FLOG2_GAMUT && val) {
        if (val == PRO_LOG_MENU_USER && !card_log(val)) return 0u;
        __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_CUSTOM_3D_LUT], 0u, __ATOMIC_RELEASE);
    } else if (idx == PRO_MENU_DUAL_GAIN_ISO) {
#ifdef PRO_SAVED_SERIES
        if (gfx_pro_native_menus_get_sw_dgo()) (void)pro_ser_select(PRO_SER_PAIR, 0u);
    } else if (series_mode(idx)) {
        if ((val || pro_ser_mode() == series_mode(idx)) && !pro_ser_select(series_mode(idx), val)) return 0u;
#else
        if (gfx_pro_native_menus_get_sw_dgo()) (void)pro_mf_select(PRO_MF_OFF, 0u);
#endif
    } else if (capture_mode(idx)) {
        if (val || pro_mf_mode() == capture_mode(idx)) {
            if (!pro_mf_select(capture_mode(idx), val)) return 0u;
            if (val && idx == PRO_MENU_LIVE_ND) nd_wins();
        }
    } else if (pro_mf_mode() == PRO_MF_ND &&
               ((val && (idx == PRO_MENU_EXT_SHUTTER || idx == PRO_MENU_BULB_TIMER)) ||
                (val >= 2u && idx == PRO_MENU_ES_FAST_PRESHOT))) {
        (void)pro_mf_select(PRO_MF_OFF, 0u);
    }
    return 1u;
}

/* Stock's own size, 0 to 3, is the one in use. gate_row_commit() has taken a 4:3 row off by then. */
static uint32_t size_in_use(uint32_t value) {
    return value <= FUJI_MOV_PIX_STOCK_VAL_MAX && FUJI_UI_BLOCK[0] == 44u && *PRO_MOV_PIX_MODE_PTR == 0u &&
           FUJI_UI_BLOCK[0x6c] == (value < 2u ? 8u : 7u) && FUJI_UI_BLOCK[0x70] == (value & 1u ? 7u : 2u);
}

MENU_STORE(uint16_t disp_grp, uint32_t item_val) {
    if (pro_af_group(disp_grp)) return pro_af_commit(disp_grp - AFOPT_FIRST, item_val);
#ifdef PRO_FEATURE_TESTS
    if (pro_trial_group(disp_grp)) return pro_trial_commit(disp_grp - TRIAL_FIRST, item_val);
#endif
    if (fold_store(disp_grp, item_val)) return 1u;
    if (unsupported_row(disp_grp, item_val) || film_row_off(disp_grp, item_val) == 3u ||
        movie_choice_blocked(disp_grp, item_val, 1u)) return 1u;
    gate_row_commit(disp_grp, item_val);
    pro_menu_ensure_state_init();
    const ProDriveMode *drive = drive_of_group(disp_grp), *row = drive_of_value(disp_grp, item_val);
    if (row) return drive_store(row, drive_value(row));
    if (drive) return drive_store(drive, item_val);
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u, look = look_now();

    if (disp_grp == PRO_DGRP_BASE + PRO_MENU_COLOUR_PIPELINE) {
        if (item_val < 3u && pro_bank_pipeline) {
            if (item_val) {
                leave_log();
                drop_looks();
                __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_CUSTOM_3D_LUT], 0u, __ATOMIC_RELEASE);
            }
            pro_bank_pipeline(item_val ? PRO_FSIM_VAL_NATURAL + item_val - 1u : 0u);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
        } else {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
        }
        handled = 1u;
    } else if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE), other = joined_menu(idx);
        if (other != PRO_NO_MENU && menu_option_available(idx, item_val)) {
            /* One row, two saved settings. Store the choice in the one it belongs to. */
            uint32_t joined = item_val > PRO_JOINED;
            __atomic_store_n(&g_pro_menu_state.values[joined ? idx : other], 0u, __ATOMIC_RELEASE);
            if (joined) { idx = other; item_val -= PRO_JOINED; }
        }
        /* A list opens while a file for it is read, or was just refused: stock found no row to mark. That is no choice. */
        if (s_opening && card_kind(idx) < PRO_CARD_KINDS && pro_card_row(card_kind(idx))) {
        } else if (prepare_option(idx, item_val)) {
            uint32_t saved = idx == PRO_MENU_ASYNC_CLARITY && item_val ? CLARITY_AHEAD_SAVED : item_val;
            __atomic_store_n(&g_pro_menu_state.values[idx], (uint8_t)saved, __ATOMIC_RELEASE);
            /* One shutter lock at a time. */
            if (item_val && (idx == PRO_MENU_SHUTTER_ANGLE || idx == PRO_MENU_SYNCHRO_SCAN))
                __atomic_store_n(&g_pro_menu_state.values[idx ^ PRO_MENU_SHUTTER_ANGLE ^ PRO_MENU_SYNCHRO_SCAN], 0u,
                                 __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[idx >> 5],
                              (1u << (idx & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);

            /* Live orthogonal UI theme updates (zero reboot needed!) */
            if (idx == PRO_MENU_GLASS_EFFECT || idx == PRO_MENU_STARLIGHT_MODE) {      /* one row: the other may just have gone off */
                gfx_pro_ui_set_glass((uint8_t)(g_pro_menu_state.values[PRO_MENU_GLASS_EFFECT] != 0u));
                gfx_pro_ui_set_starlight((uint8_t)(g_pro_menu_state.values[PRO_MENU_STARLIGHT_MODE] != 0u));
            } else if (idx == PRO_MENU_SOFT_SLEEP) {
                if (gfx_pro_soft_sleep_set_enabled != (void (*)(uint8_t))0) {
                    gfx_pro_soft_sleep_set_enabled((uint8_t)(item_val != 0u));
                }
            } else if (idx == PRO_MENU_PRO_VID_BITRATE) {
                uint8_t br_code = (item_val == 0u) ? 0u : (uint8_t)(PRO_MOV_BR_VAL_BASE + (item_val - 1u));
                __atomic_store_n(PRO_VID_BR_MODE_PTR, br_code, __ATOMIC_RELEASE);
            } else if (idx == PRO_MENU_TIMECODE) {
                if (gfx_pro_tc_set_menu_mode) gfx_pro_tc_set_menu_mode(item_val);
            } else if (idx == PRO_MENU_AUDIO_PRO_DSP) {
                if (gfx_pro_audio_filter_chosen) gfx_pro_audio_filter_chosen();
            }

            pro_menu_dmb_sy();
        } else if (card_kind(idx) == PRO_CARD_KINDS || pro_card_row(card_kind(idx)) != PRO_CARD_LOADING) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
        }
        handled = 1u;
    } else if (is_subj_icon_dgrp(disp_grp)) {
        uint32_t k = (uint32_t)(disp_grp - PRO_SUBJ_ICON_DGRP_BASE);
        if (item_val == 0u && k < PRO_SUBJ_ROWS) {
            uint32_t sval = k_pro_subj_opts[k].item_val;
            __atomic_store_n(&g_pro_menu_state.pro_subject_af, (uint8_t)(sval - 0x0020u), __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
        }
        handled = 1u;
    } else if (is_pro_parent_item(disp_grp, item_val) || (disp_grp == FUJI_DGRP_CONV_FILM && is_still_only_film(item_val))) {
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_MENU) {
        if (item_val > FUJI_DRV_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            drive_off(0);
            if (item_val != FUJI_DRV_VAL_PIXEL_SHIFT) {
                __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
            }
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (is_stock_drive_child_dgrp(disp_grp) || disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT) {
        /* A stock Drive mode was chosen: ours are off. */
        drive_off(0);
        __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
        pro_menu_dmb_sy();
        handled = disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT && item_val >= PRO_PS_VAL_BASE;
    } else if (is_film_sim_group(disp_grp)) {
        drop_looks();
        if (item_val == PRO_FSIM_VAL_USER_CUBE_LUT && !card_lut(disp_grp, item_val)) {
            handled = 1u; /* The look stays until the file is complete. */
        } else if (item_val >= PRO_FSIM_VAL_BASE && item_val <= PRO_FSIM_VAL_LAST) {
            leave_log();
            /* Switching between two stock color bases requests a refresh.
             * The live trampoline samples the selected group's actual base. */
            uint32_t prev_base = (uint32_t)__atomic_load_n(PRO_FSIM_LAST_BASE_PTR, __ATOMIC_ACQUIRE);
            uint32_t next_base = prev_base == 0u ? 1u : 0u;
            __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, (uint8_t)next_base, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_CUSTOM_3D_LUT], 0u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = (next_base == 0u) ? 2u : 3u;
        } else if (item_val > FUJI_FSIM_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            leave_log();
            /* Stock Film Simulation selected -> clear Pro override & pass through to stock */
            __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, (uint8_t)(item_val == 0u ? 0u : 1u), __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_CUSTOM_3D_LUT], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_FILM_SIM_ACROS || disp_grp == FUJI_DGRP_FILM_SIM_MONO ||
               disp_grp == FUJI_DGRP_MOV_FILM_SIM_ACROS || disp_grp == FUJI_DGRP_MOV_FILM_SIM_MONO) {
        leave_log();
        drop_looks();
        /* Selecting B&W sub-filter clears any active Pro Look override */
        __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_CUSTOM_3D_LUT], 0u, __ATOMIC_RELEASE);
        pro_menu_dmb_sy();
        handled = 0u;
    } else if (disp_grp == FUJI_DGRP_FACE_EYE || disp_grp == FUJI_DGRP_MOV_FACE_EYE) {
        if (item_val >= PRO_SUBJ_VAL_BASE && item_val <= PRO_SUBJ_VAL_LAST) {
            /* 100% RAM-only Pro Subject Detection commit — NEVER touches stock BKUP! */
            __atomic_store_n(&g_pro_menu_state.pro_subject_af, (uint8_t)(item_val - 0x0020u), __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_FACE_EYE_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            /* Stock FACE ON (0) or FACE OFF (1) -> clear Pro Subject AF & pass through */
            __atomic_store_n(&g_pro_menu_state.pro_subject_af, 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_EYE_PRIO || disp_grp == FUJI_DGRP_MOV_EYE_PRIO) {
        /* Selecting stock EYE AUTO/RIGHT/LEFT/OFF clears Pro Subject AF override */
        __atomic_store_n(&g_pro_menu_state.pro_subject_af, 0u, __ATOMIC_RELEASE);
        pro_menu_dmb_sy();
        handled = 0u;
    } else if (disp_grp == FUJI_DGRP_MF_ASSIST || disp_grp == FUJI_DGRP_MOV_MF_ASSIST) {
        if (item_val >= PRO_MFA_VAL_BASE && item_val <= PRO_MFA_VAL_LAST) {
            /* 100% RAM-only folded MF GREEN+PDAF commit — NEVER touches stock BKUP! */
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_MF_GREEN_PDAF],
                             (uint8_t)((item_val - PRO_MFA_VAL_BASE) + 1u), __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[PRO_MENU_MF_GREEN_PDAF >> 5],
                              (1u << (PRO_MENU_MF_GREEN_PDAF & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_MF_ASSIST_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            /* Stock MF ASSIST selected -> clear Pro MF GREEN+PDAF & pass through */
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_MF_GREEN_PDAF], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_DRANGE) {
        if (item_val == PRO_DR_VAL_BASE && !pro_picture_dr_ready()) {
            handled = 1u;
        } else if (item_val >= PRO_DR_VAL_BASE && item_val <= PRO_DR_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_dr_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_DR800_EXTENDED], (uint8_t)(item_val - PRO_DR_VAL_BASE + 1u), __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 5u; /* Stock stores DR400. */
        } else if (item_val > FUJI_DRANGE_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            __atomic_store_n(&g_pro_menu_state.pro_dr_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_DR800_EXTENDED], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_DRP) {
        if (item_val >= PRO_DRP_VAL_BASE && item_val <= PRO_DRP_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_drp_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_AREA_OPTIMAL_DR], (uint8_t)(item_val - PRO_DRP_VAL_BASE + 1u), __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 6u; /* Stock stores OFF. */
        } else if (item_val > FUJI_DRP_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            __atomic_store_n(&g_pro_menu_state.pro_drp_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_AREA_OPTIMAL_DR], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_SMOOTH_SKIN) {
        if (item_val >= PRO_SKIN_VAL_BASE && item_val <= PRO_SKIN_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_skin_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_SMOOTH_SKIN_PRO], 1u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 4u; /* Stock stores STRONG. */
        } else if (item_val > FUJI_SKIN_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            __atomic_store_n(&g_pro_menu_state.pro_skin_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_SMOOTH_SKIN_PRO], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_RAW_REC) {
        if (item_val >= PRO_RAW_REC_VAL_BASE && item_val <= PRO_RAW_REC_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_raw_rec_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_raw_bit_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_FAST_COMPACT_RAW], (uint8_t)(item_val == 0x20u ? 2u : 1u), __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_RAW_REC_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            __atomic_store_n(&g_pro_menu_state.pro_raw_rec_mode, 0u, __ATOMIC_RELEASE);
            if (__atomic_load_n(&g_pro_menu_state.pro_raw_bit_mode, __ATOMIC_ACQUIRE) >= 0x21u) {
                __atomic_store_n(&g_pro_menu_state.pro_raw_bit_mode, 0u, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_FAST_COMPACT_RAW], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_MOVIE_PIXEL) {
        /* Opening this list, stock stores the size in use once more. That is no choice: 75p, MJPEG and RAW stay. */
        if (!size_in_use(item_val) && (item_val <= FUJI_MOV_PIX_STOCK_VAL_MAX ||
            (item_val >= PRO_MOV_PIX_VAL_BASE && item_val < PRO_MOV_PIX_VAL_LAST))) {
            __atomic_store_n(PRO_MOV_FPS_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_RECORD_MODE], 0u, __ATOMIC_RELEASE);
        }
        if (item_val >= PRO_MOV_PIX_VAL_BASE && item_val < PRO_MOV_PIX_VAL_LAST) {
            /* 4:3: store the tail byte and return 2u, so the trampoline
             * commits stock value 0, UHD 16:9. Value 1 is 17:9 (0x01194D74). */
            __atomic_store_n(PRO_MOV_PIX_MODE_PTR, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 2u;
        } else if (item_val > FUJI_MOV_PIX_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            __atomic_store_n(PRO_MOV_PIX_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_OPEN_GATE_43], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_MOVIE_FPS) {
        if (item_val >= PRO_MOV_FPS_VAL_BASE && item_val <= PRO_MOV_FPS_VAL_LAST) {
            __atomic_store_n(PRO_MOV_FPS_MODE_PTR, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(PRO_MOV_PIX_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_OPEN_GATE_43], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_RECORD_MODE],
                             (uint8_t)((item_val == PRO_MOV_FPS_VAL_BASE) ? 6u : 10u), __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[PRO_MENU_PRO_RECORD_MODE >> 5],
                              (1u << (PRO_MENU_PRO_RECORD_MODE & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_MOV_FPS_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            uint8_t fmt_v = __atomic_load_n(PRO_MOV_FMT_MODE_PTR, __ATOMIC_ACQUIRE);
            if (!gate_row_on()) __atomic_store_n(PRO_MOV_PIX_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(PRO_MOV_FPS_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_RECORD_MODE],
                             (uint8_t)((fmt_v == PRO_MOV_FMT_VAL_BASE) ? 7u :
                                       (fmt_v == PRO_MOV_FMT_VAL_LAST) ? 8u : 0u),
                             __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_MOVIE_BITRATE) {
        if (item_val >= PRO_MOV_BR_VAL_BASE && item_val <= PRO_MOV_BR_VAL_LAST) {
            /* 100% RAM-only 500 / 600 / 720 Mbps native slot selection (ZERO BKUP writes!) */
            __atomic_store_n(PRO_VID_BR_MODE_PTR, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_VID_BITRATE],
                             (uint8_t)((item_val - PRO_MOV_BR_VAL_BASE) + 1u), __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[PRO_MENU_PRO_VID_BITRATE >> 5],
                              (1u << (PRO_MENU_PRO_VID_BITRATE & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_MOV_BR_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            /* Stock 400/200/100/50 Mbps selected: clear Pro bitrate override & pass through */
            __atomic_store_n(PRO_VID_BR_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_VID_BITRATE], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_MOVIE_FMT) {
        if (item_val >= PRO_MOV_FMT_VAL_BASE && item_val <= PRO_MOV_FMT_VAL_LAST) {
            __atomic_store_n(PRO_MOV_FMT_MODE_PTR, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_RECORD_MODE],
                             (uint8_t)((item_val == PRO_MOV_FMT_VAL_BASE) ? 7u : 8u), __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[PRO_MENU_PRO_RECORD_MODE >> 5],
                              (1u << (PRO_MENU_PRO_RECORD_MODE & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_MOV_FMT_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            uint8_t fps_v = __atomic_load_n(PRO_MOV_FPS_MODE_PTR, __ATOMIC_ACQUIRE);
            __atomic_store_n(PRO_MOV_FMT_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_RECORD_MODE],
                             (uint8_t)((fps_v == PRO_MOV_FPS_VAL_BASE) ? 6u :
                                       (fps_v == PRO_MOV_FPS_VAL_LAST) ? 10u : 0u),
                             __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    }

    if (pro_bank_store) pro_bank_store(is_film_sim_group(disp_grp) && handled >= 2u);
    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_MENU);
    if (pro_bank_rest && (disp_grp == PRO_DGRP_BASE + PRO_MENU_CUSTOM_3D_LUT || disp_grp == PRO_DGRP_BASE + PRO_MENU_FLOG2_GAMUT))
        pro_bank_rest();
    if (look_now() != look || pro_card_applying()) refresh_live_view();   /* the stock film below may stay the same, and so may the row when a new file is in use */
    return handled;
}

/* =========================================================================
 * ARMv7 Naked Hook Trampolines (Direct Patch Targets for Firmware 2.13)
 * ========================================================================= */

#if defined(__arm__)
__attribute__((naked)) void gfx_pro_tramp_menu_pred(void) {
    __asm__ volatile (
        "push   {r0-r3, r12, lr}\n"
        "sub    sp, sp, #8\n"
        "uxth   r0, r0\n"
        "mov    r2, sp\n"
        "bl     gfx_pro_hook_menu_pred\n"
        "cmp    r0, #0\n"
        "bne    1f\n"
        "add    sp, sp, #8\n"
        "pop    {r0-r3, r12, lr}\n"
        ".word  0xe92d4ff0\n"
        ".word  0xe28db020\n"
        ".word  0xe24ddf53\n"
        ".word  0xe1a06000\n"
        "ldr    pc, [pc, #-4]\n"
        ".word  0x02170f54\n"
        "1:\n"
        "ldr    r0, [sp, #0]\n"
        "add    sp, sp, #12\n"
        "pop    {r1-r3, r12, pc}\n"
    );
}

/* The two pickers share one XP4 override but have independent stock bases.
 * Reuse the normal stock fallback to sample the requested group even when
 * the menu getter would return an active Pro item. */
__attribute__((naked, used, noinline)) static uint32_t stock_menu_get(uint32_t group) {
    __asm__ volatile (
        ".word  0xe92d4ff0\n"
        ".word  0xe28db020\n"
        ".word  0xe24dd09c\n"
        ".word  0xe1a04000\n"
        "ldr    pc, [pc, #-4]\n"
        ".word  0x021697f4\n"
    );
}

__attribute__((naked)) void gfx_pro_tramp_menu_get(void) {
    __asm__ volatile (
        "push   {r0-r3, r12, lr}\n"
        "sub    sp, sp, #8\n"
        "uxth   r0, r0\n"
        "mov    r1, sp\n"
        "bl     gfx_pro_hook_menu_get\n"
        "cmp    r0, #0\n"
        "bne    1f\n"
        "add    sp, sp, #8\n"
        "pop    {r0-r3, r12, lr}\n"
        "b      stock_menu_get\n"
        "1:\n"
        "ldr    r0, [sp, #0]\n"
        "add    sp, sp, #12\n"
        "pop    {r1-r3, r12, pc}\n"
    );
}

__attribute__((naked)) void gfx_pro_tramp_menu_gate(void) {
    __asm__ volatile (
        "push   {r0-r3, r12, lr}\n"
        "sub    sp, sp, #8\n"
        "uxth   r1, r1\n"
        "mov    r3, sp\n"
        "bl     gfx_pro_hook_menu_gate\n"
        "cmp    r0, #0\n"
        "bne    1f\n"
        "add    sp, sp, #8\n"
        "pop    {r0-r3, r12, lr}\n"
        ".word  0xe92d4830\n"
        ".word  0xe28db00c\n"
        ".word  0xe1a04001\n"
        ".word  0xe1a01002\n"
        "ldr    pc, [pc, #-4]\n"
        ".word  0x0215b660\n"
        "1:\n"
        "ldr    r0, [sp, #0]\n"
        "add    sp, sp, #12\n"
        "pop    {r1-r3, r12, pc}\n"
    );
}

__attribute__((used, noinline)) static uint32_t live_menu_commit(uint16_t group, uint32_t value) {
    if (is_pro_fsim_val(group, value) && !unsupported_row(group, value) && !(pro_bank_based && pro_bank_based())) {
        uint32_t stock = stock_menu_get(group);
        if (stock <= FUJI_FSIM_STOCK_VAL_MAX)
            __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, stock != 0u, __ATOMIC_RELEASE);
    }
    return gfx_pro_hook_menu_commit(group, value);
}

__attribute__((naked)) void gfx_pro_tramp_menu_commit(void) {
    __asm__ volatile (
        "push   {r0-r3, r12, lr}\n"
        "uxth   r0, r0\n"
        "bl     live_menu_commit\n"
        "cmp    r0, #1\n"
        "beq    1f\n"
        "subs   r0, r0, #2\n"             /* 2 + n: continue in stock with value n */
        "strge  r0, [sp, #4]\n"
        "pop    {r0-r3, r12, lr}\n"
        ".word  0xe92d4ff0\n"
        ".word  0xe28db020\n"
        ".word  0xe24dd024\n"
        ".word  0xe1a04000\n"
        "ldr    pc, [pc, #-4]\n"
        ".word  0x0215decc\n"
        "1:\n"
        "pop    {r0-r3, r12, pc}\n"
    );
}

/* MOVIE MODE shows the size of the chosen row under its lists. Stock puts it in the
 * message word of that element, where a text pointer has no width and draws nothing.
 * Our sizes are text, so they take the text word and the element type of the
 * recording time beside it. */
enum { EL_MESSAGE = 0x0D, EL_TEXT = 0x11 };

__attribute__((used, noinline)) void pro_movie_size_line(uint32_t column, uint32_t step, uint32_t word,
                                                         uint32_t *element) {
    uint32_t v = ((uint32_t (*)(uint32_t, uint32_t, uint32_t))(uintptr_t)0x03C54A18u)(column, step, word);
    uint32_t text = v >= 0x10000u && v < 0xFF000000u;
    element[1] = text ? 0u : v;
    element[2] = text ? v : 0u;
    element[3] = text ? EL_TEXT : EL_MESSAGE;
}

/* The call at 0x03DD3818 and the store after it, replaced by a far jump. Stock has
 * the element in r7 and goes on at 0x03DD3820. */
__attribute__((naked)) void gfx_pro_tramp_movie_size(void) {
    __asm__ volatile ("mov r3, r7\n\t" "bl pro_movie_size_line\n\t"
                      "ldr pc, [pc, #-4]\n\t" ".word 0x03DD3820\n\t");
}

uint32_t gfx_pro_native_menus_get_hooks(ProMenuHookDesc *out_hooks, uint32_t max_hooks) {
    if (out_hooks == NULL || max_hooks < 4u) {
        return 0u;
    }

    out_hooks[0].hook_addr            = FUJI_HOOK_MENU_PRED_ADDR;
    out_hooks[0].resume_addr          = FUJI_HOOK_MENU_PRED_ADDR + 0x10u;
    out_hooks[0].tramp_addr           = (uint32_t)(uintptr_t)&gfx_pro_tramp_menu_pred;
    out_hooks[0].expected_prologue[0] = 0xE92D4FF0u;
    out_hooks[0].expected_prologue[1] = 0xE28DB020u;
    out_hooks[0].expected_prologue[2] = 0xE24DDF53u;
    out_hooks[0].expected_prologue[3] = 0xE1A06000u;

    out_hooks[1].hook_addr            = FUJI_HOOK_MENU_GET_ADDR;
    out_hooks[1].resume_addr          = FUJI_HOOK_MENU_GET_ADDR + 0x10u;
    out_hooks[1].tramp_addr           = (uint32_t)(uintptr_t)&gfx_pro_tramp_menu_get;
    out_hooks[1].expected_prologue[0] = 0xE92D4FF0u;
    out_hooks[1].expected_prologue[1] = 0xE28DB020u;
    out_hooks[1].expected_prologue[2] = 0xE24DD09Cu;
    out_hooks[1].expected_prologue[3] = 0xE1A04000u;

    out_hooks[2].hook_addr            = FUJI_HOOK_MENU_GATE_ADDR;
    out_hooks[2].resume_addr          = FUJI_HOOK_MENU_GATE_ADDR + 0x10u;
    out_hooks[2].tramp_addr           = (uint32_t)(uintptr_t)&gfx_pro_tramp_menu_gate;
    out_hooks[2].expected_prologue[0] = 0xE92D4830u;
    out_hooks[2].expected_prologue[1] = 0xE28DB00Cu;
    out_hooks[2].expected_prologue[2] = 0xE1A04001u;
    out_hooks[2].expected_prologue[3] = 0xE1A01002u;

    out_hooks[3].hook_addr            = FUJI_HOOK_MENU_COMMIT_ADDR;
    out_hooks[3].resume_addr          = FUJI_HOOK_MENU_COMMIT_ADDR + 0x10u;
    out_hooks[3].tramp_addr           = (uint32_t)(uintptr_t)&gfx_pro_tramp_menu_commit;
    out_hooks[3].expected_prologue[0] = 0xE92D4FF0u;
    out_hooks[3].expected_prologue[1] = 0xE28DB020u;
    out_hooks[3].expected_prologue[2] = 0xE24DD024u;
    out_hooks[3].expected_prologue[3] = 0xE1A04000u;

    return 4u;
}
#endif

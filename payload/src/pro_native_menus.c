/*
 * GFX100S 2.13 Native Menu & NVRAM-Safe Hook Engine (v0.3 — 22 Native Tables)
 *
 * Strictly freestanding ARMv7 C (`-mfpu=vfpv4-d16` / `-mfpu=vfpv3-d16 -Os`,
 * ZERO NEON 0xF2/F3/F4, ZERO D16..D31 registers, ZERO libc, ZERO 64-bit EABI
 * division, ZERO writes to stock BKUP NVRAM flash!).
 *
 * Architecture:
 *   1. Extends ALL 22 verified stock GFX100S 2.13 MenuTables in RAM:
 *        - DRIVE             (tbl=3,   0x015012C8, kind=13, dgrp=0x608):  8 stock +  2 Pro = 10
 *        - PIXEL SHIFT       (tbl=117, 0x015012A8, kind=13, dgrp=0x60F):  5 stock +  2 Pro =  7
 *        - I.Q.              (tbl=93,  0x0153BA48, kind=0,  dgrp=0x009): 24 stock +  9 Pro = 33
 *        - AF/MF             (tbl=94,  0x01537B58, kind=0,  dgrp=0x009): 18 stock +  4 Pro = 22
 *        - SHOOTING          (tbl=95,  0x015537B8, kind=0,  dgrp=0x009): 15 stock +  9 Pro = 24
 *        - FLASH SETTING     (tbl=96,  0x015373B0, kind=0,  dgrp=0x009):  6 stock +  1 Pro =  7
 *        - MOVIE             (tbl=100, 0x0151A098, kind=0,  dgrp=0x009): 21 stock +  7 Pro = 28
 *        - AUDIO SETTING     (tbl=103, 0x01517B28, kind=0,  dgrp=0x009):  7 stock +  1 Pro =  8
 *        - PLAY BACK MENU    (tbl=108, 0x01526030, kind=0,  dgrp=0x009): 18 stock +  3 Pro = 21
 *        - SCREEN SET-UP     (tbl=425, 0x017DFA9C, kind=8,  dgrp=0x009): 26 stock + 11 Pro = 37
 *        - BUTTON/DIAL       (tbl=426, 0x017DCDCC, kind=8,  dgrp=0x009): 18 stock +  2 Pro = 20
 *        - CONNECTION SETTING(tbl=429, 0x017DCFAC, kind=8,  dgrp=0x1DF):  7 stock +  2 Pro =  9
 *        - POWER MANAGEMENT  (tbl=427, 0x017DF20C, kind=8,  dgrp=0x12D):  5 stock +  4 Pro =  9
 *        - FILM SIM SETTINGS (tbl=363, 0x0153A8C8, kind=3,  dgrp=0x451): 13 stock +  4 Pro = 17
 *        - FILM SIM MYMENU   (tbl=232, 0x0153A8E8, kind=3,  dgrp=0x451): shares 0x0153A8C8 pool!
 *        - FILM SIM FN/QUICK (tbl=20,  0x0150F970, kind=3,  dgrp=0x451): 13 stock +  4 Pro = 17
 *        - FILM SIM Q-MENU   (tbl=146, 0x0152A138, kind=2,  dgrp=0x451): 19 stock +  4 Pro = 23
 *        - FACE/EYE SETTINGS (tbl=392, 0x01533060, kind=8,  dgrp=0x3FA):  2 stock +  5 Pro =  7
 *        - FACE/EYE MYMENU   (tbl=261, 0x01533080, kind=8,  dgrp=0x3FA): shares 0x01533060 pool!
 *        - FACE/EYE FN/QUICK (tbl=32,  0x0150DE68, kind=3,  dgrp=0x3FA):  2 stock +  5 Pro =  7
 *        - DRIVE MAIN-MENU   (tbl=451, 0x014FB668, kind=13, dgrp=0x608):  8 stock +  2 Pro = 10
 *        - PIXEL SHIFT ALT   (tbl=708, 0x014FB648, kind=13, dgrp=0x60F): shares 0x015012A8 pool!
 *      All 17 custom 4-bit AA monochrome icons (`0xFF000CD9..0xFF000CE9`) from
 *      `pro_ui_font_icons.c` are wired into DRIVE, LIVE ND (7 opts <= 7),
 *      LIVE GND (6 opts <= 7), and PIXEL SHIFT (7 opts <= 7).
 *   2. Real-Hardware UX Fixes:
 *        - DRIVE SCROLL FIX: Stock DRIVE (dgrp=0x608) live-commits on UP/DOWN hover
 *          (all 8 stock modes 0x00..0x0E return mode1=1, mode2=0, mode3=0 from
 *          menu_gate @ 0x0215B650). Returning leaf_ok_ret (mode1=1, mode2=0, mode3=0)
 *          for Pro DRIVE values 0x20..0x21 (and preserving pro_drive_mode when LIVE
 *          ND/GND sub-option is OFF while still on that DRIVE row) fixes UP/DOWN
 *          scrolling across ALL 10 DRIVE items cleanly!
 *        - NATIVE LOOK FOLD-IN: OPEN REAL (0x20), CHROMA PRO (0x21),
 *          WARM NEG+ (0x22), USER .CUBE LUT (0x23) appended natively to ALL 4
 *          disp_grp=0x451 tables (100% RAM-only, zero BKUP writes, safe stock fallback,
 *          clears override on any stock 0x451/0x452/0x453 selection); standalone
 *          "FILM SIM PRO" row removed from I.Q.
 *        - CONSOLIDATED I.Q. JPEG/HDR: Merged "JPEG ULTRA (Q99)" + "ULTRA HDR / HIF"
 *          into one clean "PRO JPEG / HDR" submenu (6 options).
 *        - CLEAR SOFTWARE DGO: Renamed/expanded SHOOTING "DUAL GAIN / SW DGO" with
 *          AUTO / LCG BASE / HCG LOW-NOISE / SW DGO HDR + clarified I.Q. AI NR option.
 *   3. Hooks ONLY the 4 verified native menu dispatchers (all RAM-only):
 *        - menu_pred   @ 0x02170F44  (0 = enabled, 1 = grayed, 3 = hidden)
 *        - menu_get    @ 0x021697E4  (returns RAM value for 0x7D5..0x80B, 0x451, 0x608, 0x60F)
 *        - menu_gate   @ 0x0215B650  (container rows -> 0 on modes 1/2/3; leaf options &
 *                                     live-commit DRIVE/FSIM rows -> mode1=1, mode2=0, mode3=0)
 *        - menu_commit @ 0x0215DEBC  (stores RAM-only state & syncs orthogonal Glass/Starlight
 *                                     themes immediately — NEVER touches stock BKUP!)
 */

#include <stddef.h>
#include <stdint.h>
#include "pro_native_menus.h"
#include "pro_ab_slots.h"
#include "pro_mem_guard.h"
#include "pro_ui_font_icons.h"

extern void gfx_pro_soft_sleep_set_enabled(uint8_t enabled) __attribute__((weak));
extern uint32_t pro_format_vid_ee_sync(void) __attribute__((weak));
extern uint32_t gfx_pro_lnd_dgo_arm_live_nd(uint32_t target_frames_pow2) __attribute__((weak));
extern uint32_t gfx_pro_lnd_dgo_arm_live_gnd(uint32_t gnd_opt) __attribute__((weak));
extern uint32_t gfx_pro_lnd_dgo_arm_sw_dgo(uint32_t ev_gain_q8, uint32_t ob_level) __attribute__((weak));
extern void gfx_pro_lnd_dgo_disarm(void) __attribute__((weak));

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
#define FUJI_MSG_HDR_FILM_SIM       0x000002BEu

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
    PARENT_COUNT            = 53
} ProParentIdx;

typedef struct {
    const char *short_label;
    const char *long_label;
} ProOptDesc;

typedef struct {
    uint8_t  parent_idx;     /* PARENT_* */
    uint8_t  opt_count;      /* number of options in child table */
    uint8_t  default_val;    /* default option index (0 = OFF / stock) */
    uint8_t  parent_val;     /* 0x20..0x21 DRIVE, 0x20..0x21 CONN, 0x20..0x23 POWER, else 0 */
    uint16_t opt_offset;     /* start index into k_pro_opts[] */
    uint16_t disp_grp;       /* 0x7D5..0x80B */
    uint32_t icon_id;        /* Custom 0xFF000CD9..CE9 icon for DRIVE left-column */
    uint32_t child_icon_base;/* Custom 0xFF000CD9..CE9 icon base for DRIVE child bar */
    const char *row_label;   /* label in parent menu */
    const char *title_label; /* title / header inside child menu */
} ProMenuDesc;

/* Native Film Simulation Pro descriptor (appended to all 4 disp_grp=0x451 tables) */
typedef struct {
    const char *short_label; /* I.Q. right-column short text */
    const char *row_label;   /* Film Simulation list row name */
    const char *long_label;  /* Film Simulation subtitle / guide line */
    const char *qmenu_title; /* Q-Menu title bar text (w[0]) */
    uint32_t rail_icon;      /* Custom 150x42 monochrome AA right-rail badge (w[1]) */
    uint32_t badge36_icon;   /* Valid 36x36 stock film sim badge (w[4]) */
    uint32_t small36_icon;   /* Valid 36x36 stock small badge (w[6]) */
    uint32_t preview160_icon;/* Valid 160x160 stock guide preview (w[8]) */
    uint32_t badge60_icon;   /* Valid 60x30 stock film badge (w[9]) */
    uint32_t qmenu80_icon;   /* Valid 80x48 stock Q-Menu tile icon (w[4]) */
} ProFilmSimDesc;

static const ProFilmSimDesc k_pro_fsim_opts[PRO_FSIM_VAL_COUNT] = {
    { "OPEN REAL",  "OPEN REAL",      "TRUE-TO-LIFE COLOR (PRO)",
      "LOOK: OPEN REAL",
      PRO_ICON_FS_REALA,
      PRO_ICON_FS_REALA, PRO_ICON_FS_REALA, 0xFF00084Bu, 0xFF000194u, 0xFF000912u },
    { "CHROMA PRO", "CHROMA PRO",     "HIGH-SAT COLOR (PRO)",
      "LOOK: CHROMA PRO",
      PRO_ICON_FS_FORTE,
      PRO_ICON_FS_FORTE, PRO_ICON_FS_FORTE, 0xFF000857u, 0xFF00019Au, 0xFF000918u },
    { "WARM NEG+",  "WARM NEG+",      "WARM AMBER NEGATIVE (PRO)",
      "LOOK: WARM NEG+",
      PRO_ICON_FS_NOSTP,
      PRO_ICON_FS_NOSTP, PRO_ICON_FS_NOSTP, 0xFF000859u, 0xFF00019Bu, 0xFF000919u },
    { "USER .CUBE", "USER .CUBE LUT", "SD 3D .CUBE LUT (PRO)",
      "LOOK: USER .CUBE LUT",
      PRO_ICON_FS_CUBE,
      PRO_ICON_FS_CUBE,  PRO_ICON_FS_CUBE,  0xFF00085Bu, 0xFF00019Cu, 0xFF00091Au }
};

/* Native Subject Detection Pro descriptors (appended to 0x01533060 / 0x01533080 dgrp=0x03FA) */
typedef struct {
    uint32_t item_val;       /* PRO_SUBJ_VAL_* (item_val - 0x20 == ai_subject_af 1..5) */
    const char *short_label; /* AF/MF right-column value (w[1]) */
    const char *row_label;   /* SUBJECT DETECTION SETTING list row label (w[2]) */
} ProSubjectAfDesc;

static const ProSubjectAfDesc k_pro_subj_opts[PRO_SUBJ_VAL_COUNT] = {
    { PRO_SUBJ_VAL_HUMAN_EYE, "HUMAN",  "HUMAN+EYE (PRO)" },
    { PRO_SUBJ_VAL_ANIMAL,    "ANIMAL", "ANIMAL (PRO AI)" },
    { PRO_SUBJ_VAL_BIRD,      "BIRD",   "BIRD (PRO AI)" },
    { PRO_SUBJ_VAL_VEHICLE,   "VEHICL", "VEHICLE (PRO AI)" },
    { PRO_SUBJ_VAL_AUTO_AI,   "AUTOAI", "AUTO AI SUBJECT" }
};

/* Folded MF GREEN+PDAF options appended to Still (0x0154ED08/28) & Movie (0x0154E790/B0) MF ASSIST */
static const ProOptDesc k_pro_mfa_opts[PRO_MFA_VAL_COUNT] = {
    { "ALL LENS",   "GREEN FOCUS CONFIRM ALL MF" },
    { "EYE ONLY",   "MF EYE-LOCK GREEN CONFIRM" },
    { "PDAF METER", "PDAF FOCUS METER" }
};

/* Compact option catalog across all 54 submenus (226 options total) */
static const ProOptDesc k_pro_opts[] = {
    /* 0: PRO_MENU_LIVE_ND (7 opts <= 7 cap!: 0..6) */
    { "OFF",        "LIVE ND OFF" },
    { "ND2 (1EV)",  "LIVE ND2  2-FRAME (1 STOP)" },
    { "ND4 (2EV)",  "LIVE ND4  4-FRAME (2 STOPS)" },
    { "ND8 (3EV)",  "LIVE ND8  8-FRAME (3 STOPS)" },
    { "ND16 (4EV)", "LIVE ND16 16-FRAME (4 STOPS)" },
    { "ND32 (5EV)", "LIVE ND32 32-FRAME (5 STOPS)" },
    { "ND64 (6EV)", "LIVE ND64 64-FRAME (6 STOPS)" },

    /* 7: PRO_MENU_LIVE_GND (6 opts <= 7 cap!: 7..12) */
    { "OFF",        "LIVE GND OFF" },
    { "GND2 SOFT",  "LIVE GND2 1-STOP SOFT EDGE" },
    { "GND4 SOFT",  "LIVE GND4 2-STOP SOFT EDGE" },
    { "GND8 SOFT",  "LIVE GND8 3-STOP SOFT EDGE" },
    { "GND4 HARD",  "LIVE GND4 2-STOP HARD EDGE" },
    { "GND8 HARD",  "LIVE GND8 3-STOP HARD EDGE" },

    /* 13: PRO_MENU_PRO_JPEG_HDR (6 opts: 13..18 — consolidated JPEG Quality + Ultra HDR / HIF!) */
    { "STOCK",      "STOCK 4:2:2 FINE/NORMAL JPEG" },
    { "ULTRA Q98",  "HW 4:2:2 Q=98 ULTRA JPEG" },
    { "MAX Q99",    "HW 4:2:2 Q=99 MAX 35MB JPEG" },
    { "ULTRA HDR",  "ISO 21496-1 GAIN MAP JPEG" },
    { "HLG HIF 10B","10-BIT HLG HEIF OUTPUT" },
    { "Q99+HDR+HIF","Q=99 ULTRA HDR + 10-BIT HIF" },

    /* 19: PRO_MENU_FAST_COMPACT_RAW (3 opts: 19..21) */
    { "STOCK 14B",  "STOCK 14-BIT LOSSLESS RAW" },
    { "12B FAST",   "12-BIT HW LSRAW (~56MB 8.7FPS)" },
    { "COMPACT 45", "14-BIT COMPACT LSRAW (~45MB)" },

    /* 22: PRO_MENU_CUSTOM_3D_LUT (4 opts: 22..25) */
    { "OFF",        "STOCK XP4 3D LUT ROUTING" },
    { "MONITOR",    "LIVE MONITOR ONLY /LUTS/ 3D" },
    { "BAKE+MON",   "BAKE /LUTS/ 3D TO STILLS+LV" },
    { "SPLIT VIEW", "HALF-FRAME LIVE 3D LUT SPLIT" },

    /* 26: PRO_MENU_CUSTOM_RECIPES (4 opts: 26..29) */
    { "STOCK C1-6", "STOCK 6 CUSTOM BANKS ONLY" },
    { "PRO C1-12",  "SD /RECIPES/ 12 CUSTOM BANKS" },
    { "LOAD SD",    "IMPORT /RECIPES/ JSON TO RAM" },
    { "SAVE SD",    "EXPORT CURRENT BANK TO SD" },

    /* 30: PRO_MENU_DR800_EXTENDED (3 opts: 30..32) */
    { "OFF",        "STOCK DR100-DR400" },
    { "DR800 +3EV", "EXTENDED DR800 AT ISO 800+" },
    { "DR800 AUTO", "AUTO DR800 HIGHLIGHT PROTECT" },

    /* 33: PRO_MENU_AREA_OPTIMAL_DR (4 opts: 33..36) */
    { "OFF",        "AREA OPTIMAL D-RANGE OFF" },
    { "AUTO",       "PRO AI LOCAL D-RANGE AUTO" },
    { "STRONG",     "PRO AI LOCAL D-RANGE STRONG" },
    { "NIGHT MODE", "PRO AI AREA D-RANGE NIGHT SHADOW" },

    /* 37: PRO_MENU_ASYNC_CLARITY (3 opts: 37..39) */
    { "STOCK",      "STOCK BLOCKING CLARITY PIPELINE" },
    { "ASYNC ON",   "ZERO-FREEZE ASYNC CLARITY" },
    { "ASYNC+ELID", "ASYNC CLARITY + RESZ ELISION" },

    /* 40: PRO_MENU_HIGH_ISO_AI_NR (3 opts: 40..42) */
    { "OFF",        "HIGH-ISO AI NR OFF" },
    { "4F AI NR",   "4-FRAME HANDHELD AI DENOISE" },
    { "SW DGO HDR", "SOFTWARE DGO DUAL-ISO HDR MERGE" },

    /* 43: PRO_MENU_SMOOTH_SKIN_PRO (4 opts: 43..46) */
    { "OFF",        "PRO SMOOTH SKIN OFF" },
    { "NATURAL",    "PORTRAIT SKIN FREQ-SEP NATURAL" },
    { "STUDIO",     "STUDIO SKIN + CATCHLIGHT BOOST" },
    { "BEAUTY+",    "PRO BEAUTY+ EYE & SKIN DETAIL" },

    /* 47: PRO_MENU_MF_GREEN_PDAF (4 opts: 47..50; AI SUBJECT AF folded into 0x01533060!) */
    { "OFF",        "MF GREEN BOX + PDAF OFF" },
    { "ALL LENS",   "GREEN FOCUS CONFIRM ALL MF" },
    { "EYE ONLY",   "MF EYE-LOCK GREEN CONFIRM" },
    { "PDAF METER", "PDAF FOCUS METER" },

    /* 51: PRO_MENU_CANON_MF_GUIDE (3 opts: 51..53) */
    { "OFF",        "3-ARROW MF GUIDE OFF" },
    { "3-ARROW",    "3-ARROW MF GUIDE" },
    { "3-ARR+EYE",  "3-ARROW MF ANCHORED ON EYE" },

    /* 54: PRO_MENU_SNAP_FOCUS (8 opts: 54..61) */
    { "OFF",        "SNAP FOCUS OFF" },
    { "1.0M",       "SNAP FOCUS 1.0M STREET" },
    { "1.5M",       "SNAP FOCUS 1.5M STREET" },
    { "2.0M",       "SNAP FOCUS 2.0M STANDARD" },
    { "2.5M",       "SNAP FOCUS 2.5M STANDARD" },
    { "3.0M",       "SNAP FOCUS 3.0M ZONE" },
    { "5.0M",       "SNAP FOCUS 5.0M LANDSCAPE" },
    { "HYPERFOCAL", "AUTO HYPERFOCAL DISTANCE" },

    /* 68: PRO_MENU_DUAL_GAIN_SW_DGO (4 opts: 68..71 — clearly exposes Software DGO!) */
    { "AUTO",       "STOCK IMX461 DUAL GAIN AUTO" },
    { "LCG BASE",   "LOW CONVERSION GAIN (<=1600)" },
    { "HCG LO-NS",  "HIGH CONVERSION GAIN (>=400)" },
    { "SW DGO HDR", "DUAL-ISO SOFTWARE DGO +2EV HDR" },

    /* 72: PRO_MENU_EXT_SHUTTER (4 opts: 72..75) */
    { "OFF",        "STOCK SHUTTER SPEED LIMITS" },
    { "SLOW 60M",   "UNLOCK A/P/ES SLOW TO 60 MIN" },
    { "ES 1/32000", "UNLOCK 12B ES 1/20K-1/32K S" },
    { "BOTH 60+32K","60M SLOW + 1/32K ES (BOTH)" },

    /* 76: PRO_MENU_BULB_TIMER (7 opts: 76..82) */
    { "OFF",        "PROGRAMMABLE BULB TIMER OFF" },
    { "30 SEC",     "30S AUTO-DIM BULB EXPOSURE" },
    { "60 SEC",     "60S AUTO-DIM BULB EXPOSURE" },
    { "2 MIN",      "2 MIN AUTO-DIM BULB EXPOSURE" },
    { "5 MIN",      "5 MIN AUTO-DIM BULB EXPOSURE" },
    { "15 MIN",     "15 MIN AUTO-DIM BULB EXPOSURE" },
    { "CUSTOM",     "CUSTOM 1S-999M BULB TIMER" },

    /* 83: PRO_MENU_ES_FAST_PRESHOT (4 opts: 83..86) */
    { "STOCK 14B",  "STOCK 14-BIT ES READOUT" },
    { "12B 8.7FPS", "12-BIT 102MP FULL 8.7 FPS" },
    { "12B 11.9FP", "12-BIT 75MP 16:9 11.9 FPS" },
    { "PRESHOT 30", "PRE-SHOT 30 FPS RING BUFFER" },

    /* 87: PRO_MENU_PS_BKT_COMBO (5 opts: 87..91) */
    { "OFF",        "PS+BKT / DRIZZLE COMBO OFF" },
    { "PS4 IN-CAM", "4-SHOT IN-CAMERA PIXEL SHIFT" },
    { "PS4+FOC+AE", "4-SHOT PIXEL SHIFT + FOCUS + AE" },
    { "16F+FOCUS",  "16-SHOT PIXEL SHIFT + FOCUS BKT" },
    { "HH DRIZZLE", "HANDHELD 16F SUPER-RES DRIZZLE" },

    /* 92: PRO_MENU_FOCUS_STACK (3 opts: 92..94) */
    { "OFF",        "IN-CAMERA FOCUS STACK OFF" },
    { "LIVE PREV",  "FOCUS STACK WITH LIVE PREVIEW" },
    { "PRO STACK",  "IN-CAMERA FULL FOCUS STACK" },

    /* 95: PRO_MENU_STAR_TRAILS (3 opts: 95..97) */
    { "OFF",        "STAR TRAILS OFF" },
    { "MAX+DARK",   "LIVE COMPOSITE MAX + DARK FRAME" },
    { "COMET TAIL", "STAR TRAILS FADE COMET TAIL" },

    /* 98: PRO_MENU_IBIS_HORIZON (4 opts: 98..101) */
    { "OFF",        "IBIS AUTO-HORIZON OFF" },
    { "+/-1.0 DEG", "AUTO-LEVEL SENSOR +/-1.0 DEG" },
    { "+/-1.5 DEG", "AUTO-LEVEL SENSOR +/-1.5 DEG" },
    { "+/-2.0 DEG", "AUTO-LEVEL SENSOR +/-2.0 DEG" },

    /* 102: PRO_MENU_ADAPTED_LENSES (4 opts: 102..105) */
    { "OFF",        "STOCK MOUNT ADAPTER TABLE" },
    { "PROFILE 1",  "SD /LENSES/ SLOT 1 + IBIS FL" },
    { "PROFILE 2",  "SD /LENSES/ SLOT 2 + SHADE LUT" },
    { "AUTO EXIF",  "INJECT LENS EXIF + DIST LUT" },

    /* 106: PRO_MENU_PRO_FLASH_ES (4 opts: 106..109) */
    { "STOCK",      "STOCK TTL / FLASH TIMING" },
    { "FAST TTL",   "SUPPRESS DELAY + FAST TTL" },
    { "ES 1/15S",   "ELECTRONIC SHUTTER SLOW-SYNC" },
    { "PC-SYNC",    "MANUAL PC-SYNC ZERO-WAIT FIRE" },

    /* 110: PRO_MENU_PRO_RECORD_MODE (11 opts: 110..120) */
    { "STOCK",      "STOCK VIDEO MODES" },
    { "4K30 10B",   "4K 30P H.265 10-BIT 4:2:0" },
    { "4K30 ALL-I", "4K 30P H.265 10-BIT ALL-I" },
    { "4K 4:3 OG",  "3840x2880 4:3 OPEN GATE 30P" },
    { "2.9K 4:3",   "2880x2160 SAFE 4:3 OPEN GATE" },
    { "4K30 35MM",  "4K 30P 35MM CROP LOW ROLLING" },
    { "1080P 75",   "1080P 75FPS HIGH SPEED SLOT" },
    { "MJPEG 422",  "HW JPEG-CODEC 4:2:2 ALL-I" },
    { "4K RAW DNG", "INTERNAL 12-BIT 4K RAW DNG" },
    { "3.9K RAW",   "SLOT 8 3920x2912 12-BIT RAW" },
    { "720P 120",   "720P 120FPS HIGH SPEED SLOT" },

    /* 121: PRO_MENU_PRO_VID_BITRATE (4 opts: 121..124) */
    { "STOCK",      "STOCK 100/200/400 MBPS" },
    { "500 MBPS",   "UNLOCKED 500 MBPS H.265/ALL-I" },
    { "600 MBPS",   "UNLOCKED 600 MBPS ALL-I (V90)" },
    { "720 MBPS",   "MAX 720 MBPS ALL-I (V90 ONLY)" },

    /* 125: PRO_MENU_OPEN_GATE_43 (4 opts: 125..128) */
    { "OFF (16:9)", "STOCK 16:9 VIDEO CROP" },
    { "4K 4:3 OG",  "3840x2880 FULL 4:3 OPEN GATE" },
    { "2.9K SAFE",  "2880x2160 SAFE 4:3 OPEN GATE" },
    { "4K 1:1 CROP","3840x2160 1:1 CROP <=30P" },

    /* 129: PRO_MENU_FLOG2_GAMUT (4 opts: 129..132) */
    { "OFF",        "OPENLOG / ACESCCT OFF" },
    { "ACESCCT",    "10-BIT ACESCCT LOG" },
    { "OPENLOG-14", "10-BIT OPENLOG-14 WIDE GAMUT" },
    { "OPENLOG-15", "10-BIT OPENLOG-15 / HLG BT.2020" },

    /* 133: PRO_MENU_SHUTTER_ANGLE (8 opts: 133..140) */
    { "OFF (SEC)",  "SHUTTER SPEED IN SECONDS" },
    { "45.0 DEG",   "45.0 DEG CRISP ACTION SHUTTER" },
    { "90.0 DEG",   "90.0 DEG TIGHT MOTION SHUTTER" },
    { "144.0 DEG",  "144.0 DEG 50/60HZ ANTI-FLICKER" },
    { "172.8 DEG",  "172.8 DEG 24P 50HZ FLICKER-FREE" },
    { "180.0 DEG",  "180.0 DEG CINEMA STANDARD" },
    { "270.0 DEG",  "270.0 DEG SMOOTH LOW-LIGHT" },
    { "360.0 DEG",  "360.0 DEG MAX EXPOSURE SHUTTER" },

    /* 141: PRO_MENU_SYNCHRO_SCAN (6 opts: 141..146) */
    { "OFF",        "SYNCHRO SCAN OFF" },
    { "50.0 HZ",    "50.0 HZ PAL MAINS LOCK" },
    { "60.0 HZ",    "60.0 HZ NTSC MAINS LOCK" },
    { "100.0 HZ",   "100.0 HZ LED / BALLAST LOCK" },
    { "120.0 HZ",   "120.0 HZ LED / PWM LOCK" },
    { "FINE STEP",  "0.1 HZ FINE SYNCHRO SCAN" },

    /* 147: PRO_MENU_ANAMORPHIC_DESQ (5 opts: 147..151) */
    { "OFF",        "ANAMORPHIC DESQUEEZE OFF" },
    { "1.33X",      "1.33X ANAMORPHIC EVF/LCD" },
    { "1.50X",      "1.50X ANAMORPHIC EVF/LCD" },
    { "1.80X",      "1.80X ANAMORPHIC EVF/LCD" },
    { "2.00X",      "2.00X ANAMORPHIC EVF/LCD" },

    /* 152: PRO_MENU_AUDIO_PRO_DSP (4 opts: 152..155) */
    { "STOCK",      "STOCK WM8962 AUDIO PATH" },
    { "HPF 80HZ",   "24B/48K 80HZ WIND-CUT HPF" },
    { "LIM -1DB",   "24B/48K TRUE-PEAK -1DB LIMITER" },
    { "HPF+LIM+EQ", "FULL PRO VOICE HPF+LIM+EQ" },

    /* 156: PRO_MENU_PB_FOCUS_POINT (3 opts: 156..158) */
    { "OFF",        "PLAYBACK FOCUS POINT BOX OFF" },
    { "ON (BOX)",   "SHOW ACTIVE AF POINT ON PLAY" },
    { "ON+EYE 1:1", "SHOW AF BOX + 1:1 EYE ZOOM" },

    /* 159: PRO_MENU_PB_FAST_CACHE (3 opts: 159..161) */
    { "OFF",        "STOCK PLAYBACK THUMB DECODE" },
    { "FAST 8F",    "8-FRAME SDRAM LOOKAHEAD CACHE" },
    { "FAST 16F",   "16-FRAME SDRAM + HASH INDEX" },

    /* 162: PRO_MENU_FAST_RAW_PREV (3 opts: 162..164) */
    { "STOCK",      "STOCK IN-CAMERA RAW CONV" },
    { "BAYER CACHE","CACHED BAYER FAST RAW PREVIEW" },
    { "ULTRA FAST", "SKIP FULL RE-DECODE ON TWEAK" },

    /* 159: PRO_MENU_GLASS_EFFECT (2 opts: 159..160) */
    { "OFF",         "STOCK MENU PALETTE" },
    { "SMOKED SLATE","DARK SLATE MENU PALETTE" },

    /* 161: PRO_MENU_STARLIGHT_MODE (2 opts: 161..162) */
    { "OFF",        "OFF" },
    { "ON",         "ON" },

    /* 163: PRO_MENU_REAR_LCD_REFRESH (3 opts: 163..165 — matches ProLcdHzMode 1:1) */
    { "STOCK 50HZ", "STOCK 50.00 HZ REAR LCD" },
    { "60.00 HZ",   "LOCKED 60.00 HZ REAR LCD" },
    { "59.94 HZ",   "NTSC 59.94 HZ REAR LCD" },

    /* 166: PRO_MENU_DISPLAY_PROFILE (6 opts: 166..171 — matches ProDisplayColorProfile 1:1) */
    { "STOCK LCD",   "STOCK CAMERA LCD PROFILE" },
    { "NEUTRAL D65", "NEUTRAL D65 / STUDIO SRGB" },
    { "VIVID SUN",   "VIVID / SUNLIGHT OUTDOOR BOOST" },
    { "WARM 5500K",  "WARM 5500K WHITE-POINT TRIM" },
    { "COOL 7500K",  "COOL 7500K SHADE TRIM" },
    { "SOFT ROLL",   "FILMIC HIGHLIGHT SOFT ROLL-OFF" },

    /* 176: PRO_MENU_TOP_LCD_PRO_HUD (4 opts: 176..179) */
    { "OFF",        "STOCK TOP SUB-LCD DISPLAY" },
    { "BATT+TEMP",  "TOP LCD BATT % + PWB/BAT TEMP" },
    { "MINI LEVEL", "TOP LCD 3-AXIS MINI LEVEL" },
    { "FULL PRO",   "BATT% + TEMP + RECIPE + LEVEL" },

    /* 180: PRO_MENU_LEVEL_TELEM_HUD (4 opts: 180..183) */
    { "OFF",        "STOCK LIVE-VIEW LEVEL & HUD" },
    { "BATT+TEMP",  "LIVE BATT % + PWB/BAT C HUD" },
    { "3-AXIS LVL", "ROLL + PITCH + GYRO YAW LEVEL" },
    { "FULL HUD",   "3-AXIS LEVEL + BATT % + TEMP" },

    /* 184: PRO_MENU_SURROUND_VIEW (9 opts: 184..192) */
    { "OFF",        "SURROUND VIEW OFF" },
    { "XPAN 65:24", "65:24 XPAN SURROUND MASK" },
    { "17:6 PANO",  "17:6 PANORAMA SURROUND MASK" },
    { "3:4 VERT",   "3:4 VERTICAL SURROUND MASK" },
    { "7:6 MEDIUM", "7:6 MEDIUM FORMAT MASK" },
    { "5:4 LAND",   "5:4 LANDSCAPE SURROUND MASK" },
    { "1:1 SQUARE", "1:1 SQUARE SURROUND MASK" },
    { "2.39 SCOPE", "2.39:1 CINEMASCOPE MASK" },
    { "BRIGHTLINE", "BRIGHTLINE FRAMELINE" },

    /* 189: PRO_MENU_CINEMA_SCOPES (6 opts: 189..194) */
    { "OFF",        "CINEMA SCOPES OFF" },
    { "WAVEFORM",   "LUMA WAVEFORM MONITOR" },
    { "VECTORSCP",  "CHROMA VECTORSCOPE" },
    { "EL ZONE",    "EL ZONE (-6..+6 EV)" },
    { "FALSE CLR",  "IRE FALSE COLOR + ETTR GUARD" },
    { "ALL SCOPES", "WAVEFORM + VECTOR + EL ZONE" },

    /* 195: PRO_MENU_DIRECTORS_PIP (4 opts: 195..198) */
    { "OFF",        "DIRECTORS VIEW PIP OFF" },
    { "1.4X TELE",  "1.4X DIGITAL TELE PIP" },
    { "2.0X TELE",  "2.0X DIGITAL TELE PIP" },
    { "35/50/80MM", "MULTI-LENS FRAMELINE PIP" },

    /* 199: PRO_MENU_LEICA_KEYSTONE (3 opts: 199..201) */
    { "OFF",        "KEYSTONE GUIDE OFF" },
    { "TRAPEZOID",  "LIVE PITCH TRAPEZOID GUIDE" },
    { "RECTIFY",    "KEYSTONE LIVE RECTIFY PREVIEW" },

    /* 202: PRO_MENU_STABILITY_TARGET (3 opts: 202..204) */
    { "OFF",        "IBIS STABILITY TARGET OFF" },
    { "CROSSHAIR",  "STABILITY CROSSHAIR" },
    { "AUTO-FIRE",  "ZERO-SHAKE AUTO SHUTTER READY" },

    /* 209: PRO_MENU_TOUCH_IN_MENUS (3 opts: 209..211) */
    { "OFF",        "STOCK BUTTON-ONLY MENUS" },
    { "TAP+DRAG",   "TOUCH TAP + SCROLL IN MENUS" },
    { "TAP ONLY",   "TOUCH TAP SELECTION IN MENUS" },

    /* 212: PRO_MENU_PRO_FN_SHORTCUTS (3 opts: 212..214) */
    { "STOCK",      "STOCK FN BUTTON BINDINGS" },
    { "PRO FN (9)", "ENABLE 9 PRO FN SHORTCUTS" },
    { "CINEMA FN",  "CINEMA QUICK-TOGGLE FN MAP" },

    /* 215: PRO_MENU_WIFI_3X_TURBO (3 opts: 215..217) */
    { "STOCK",      "STOCK BCM43438 SDIO WIFI" },
    { "3X ZERO-CP", "3X SDIO ZERO-COPY + BURST" },
    { "3X + FAST",  "3X WIFI + FAST KASAGO TX" },

    /* 218: PRO_MENU_USBC_TETHER_UVC (4 opts: 218..221) */
    { "STOCK",      "STOCK USB-C TETHER / WEBCAM" },
    { "MTP PP 3.0", "PING-PONG DWC3 USB 3.0 TETHER" },
    { "UVC 1.5 4K", "USB-C UVC 1.5 4K MJPEG WEBCAM" },
    { "MTP+UVC",    "DWC3 TUNED TETHER + UVC 1.5" },

    /* 222: PRO_MENU_SYSTEM_TURBO (3 opts: 222..224) */
    { "ON (ALL)",   "UI + MATH + AF-C + CAPTURE TURBO" },
    { "UI+MATH",    "UI/FDL + MATH ACCEL ONLY" },
    { "STOCK",      "DISABLE TURBO ACCELERATORS" },

    /* 225: PRO_MENU_FAST_WAKE_CACHE (2 opts: 225..226) */
    { "ON (CRC32)", "CACHE LENS CATALOG ON WAKE" },
    { "OFF",        "FULL SPI0 LENS RELOAD ON WAKE" },

    /* 227: PRO_MENU_SAFE_PWR_CLEAN (3 opts: 227..229) */
    { "STOCK",      "STOCK POWER-OFF & SENSOR CLEAN" },
    { "FAST SAFE",  "FAST SAFE POWER-OFF (SD SAFE)" },
    { "2X CLEAN",   "2X DEEP PIEZO SENSOR CLEAN" },

    /* 226: PRO_MENU_RUNTIME_GUARD (2 opts: 226..227) */
    { "ACTIVE",     "FB + BKUP + STACK GUARD ACTIVE" },
    { "STRICT",     "STRICT GUARD + TELEMETRY LOG" },

    /* 228: PRO_MENU_SOFT_SLEEP (2 opts: 228..229, default ON!) */
    { "OFF",        "STOCK COLD AUTO POWER OFF" },
    { "ON",         "DRAM-PRESERVING SOFT SLEEP" },

    /* 230: PRO_MENU_PRO_VID_BITRATE (6 opts: 230..235) */
    { "STOCK",      "STOCK 100/200/400 MBPS" },
    { "500 MBPS",   "UNLOCKED 500 MBPS H.265/ALL-I" },
    { "600 MBPS",   "UNLOCKED 600 MBPS ALL-I (V90)" },
    { "720 MBPS",   "MAX 720 MBPS ALL-I (V90 ONLY)" },
    { "50 MBPS",    "LOW 50 MBPS 4K H.265" },
    { "75 MBPS",    "LOW 75 MBPS 4K H.265" }
};

#define PRO_TOTAL_CHILD_OPTS (sizeof(k_pro_opts) / sizeof(k_pro_opts[0]))
_Static_assert(PRO_TOTAL_CHILD_OPTS == 236u, "k_pro_opts count mismatch");

/* 54 Pro Native Menu descriptors (exact 1:1 with disp_grp 0x7D5..0x80A) */
static const ProMenuDesc k_pro_menus[PRO_DGRP_COUNT] = {
    /* 1. DRIVE (tbl=3, 8 stock + 2 Pro = 10; child bars <= 7 with custom 4-bit AA icons!) */
    { PARENT_DRIVE, 7, 0, 0x20,   0, 0x7D5, PRO_ICON_DRIVE_ND,  PRO_ICON_ND_OFF,
      "LIVE ND",             "LIVE ND (ND2-ND64)" },
    { PARENT_DRIVE, 6, 0, 0x21,   7, 0x7D6, PRO_ICON_DRIVE_GND, PRO_ICON_GND_OFF,
      "LIVE GND",            "LIVE GND (GND2/4/8)" },

    /* 2. I.Q. (tbl=93) — 9 streamlined Pro submenus */
    { PARENT_IQ,    4, 0, 0x00,  13, 0x7D7, 0u, 0u, "PRO JPEG / HDR",     "Q98-99 ULTRA JPEG / ULTRA HDR" },
    { PARENT_IQ,    3, 0, 0x00,  19, 0x7D8, 0u, 0u, "RAW 12B / COMPACT",  "12-BIT FAST / 45MB LSRAW" },
    { PARENT_IQ,    4, 0, 0x00,  22, 0x7D9, 0u, 0u, "CUSTOM 3D LUT",      "XP4 HW 16x16x16 /LUTS/ 3D" },
    { PARENT_IQ,    4, 0, 0x00,  26, 0x7DA, 0u, 0u, "CUSTOM RECIPES",     "SD /RECIPES/ BANKS C1-C12" },
    { PARENT_IQ,    3, 0, 0x00,  30, 0x7DB, 0u, 0u, "DR800 EXTENDED",     "EXTENDED DR800 (+3 EV)" },
    { PARENT_IQ,    4, 0, 0x00,  33, 0x7DC, 0u, 0u, "AREA OPTIMAL DR",    "PRO AI AREA OPTIMAL D-RANGE" },
    { PARENT_IQ,    3, 0, 0x00,  37, 0x7DD, 0u, 0u, "ASYNC CLARITY",      "ZERO-FREEZE ASYNC CLARITY" },
    { PARENT_IQ,    3, 0, 0x00,  40, 0x7DE, 0u, 0u, "HIGH-ISO AI NR",     "HANDHELD AI NR / SW DGO HDR" },
    { PARENT_IQ,    4, 0, 0x00,  43, 0x7DF, 0u, 0u, "PRO SMOOTH SKIN",    "PRO SMOOTH SKIN EFFECT" },

    /* 3. AF/MF (tbl=94) — 3 Pro submenus (AI SUBJECT AF folded into SUBJECT DETECTION SETTING!) */
    { PARENT_AFMF,  4, 0, 0x00,  47, 0x7E0, 0u, 0u, "MF GREEN+PDAF",      "MF GREEN BOX & PDAF METER" },
    { PARENT_AFMF,  3, 0, 0x00,  51, 0x7E1, 0u, 0u, "MF 3-ARROW GUIDE",   "3-ARROW CONVERGING MF GUIDE" },
    { PARENT_AFMF,  8, 0, 0x00,  54, 0x7E2, 0u, 0u, "SNAP FOCUS",         "SNAP FOCUS" },

    /* 4. SHOOTING (tbl=95) — 9 Pro submenus */
    { PARENT_SHOOTING, 4, 0, 0x00,  62, 0x7E3, 0u, 0u, "DUAL GAIN / SW DGO","IMX461 DUAL GAIN / SW DGO HDR" },
    { PARENT_SHOOTING, 4, 0, 0x00,  66, 0x7E4, 0u, 0u, "EXTENDED SHUTTER",  "EXTENDED SLOW 60M / ES 1/32K" },
    { PARENT_SHOOTING, 7, 0, 0x00,  70, 0x7E5, 0u, 0u, "BULB TIMER",        "BULB TIMER 1S-999M" },
    { PARENT_SHOOTING, 4, 0, 0x00,  77, 0x7E6, 0u, 0u, "ES FAST / PRESHOT", "12B ES FAST / 30FPS PRESHOT" },
    { PARENT_SHOOTING, 5, 0, 0x00,  81, 0x7E7, 0u, 0u, "PS+BKT COMBO",      "PIXEL SHIFT + BRACKET / DRIZZLE" },
    { PARENT_SHOOTING, 3, 0, 0x00,  86, 0x7E8, 0u, 0u, "FOCUS STACK PRO",   "IN-CAMERA FOCUS STACK" },
    { PARENT_SHOOTING, 3, 0, 0x00,  89, 0x7E9, 0u, 0u, "STAR TRAILS",       "STAR TRAILS COMPOSITE" },
    { PARENT_SHOOTING, 4, 0, 0x00,  92, 0x7EA, 0u, 0u, "IBIS AUTO-LEVEL",   "IBIS AUTO-HORIZON LEVEL" },
    { PARENT_SHOOTING, 4, 0, 0x00,  96, 0x7EB, 0u, 0u, "ADAPTED LENSES",    "SD /LENSES/ PROFILES + IBIS" },

    /* 5. FLASH SETTING (tbl=96) — 1 Pro submenu */
    { PARENT_FLASH,    4, 0, 0x00, 100, 0x7EC, 0u, 0u, "PRO FLASH / ES",    "FAST TTL & ES SLOW-SYNC" },

    /* 6. MOVIE (tbl=100) — 7 Pro submenus */
    { PARENT_MOVIE,   11, 0, 0x00, 104, 0x7ED, 0u, 0u, "PRO RECORD MODE",   "ALL 10 FEASIBLE VIDEO MODES" },
    { PARENT_MOVIE,    6, 0, 0x00, 230, 0x7EE, 0u, 0u, "PRO VIDEO BITRATE", "50-75 / 500-720 MBPS VENC" },
    { PARENT_MOVIE,    4, 0, 0x00, 119, 0x7EF, 0u, 0u, "OPEN GATE 4:3",     "FULL SENSOR 4:3 OPEN GATE" },
    { PARENT_MOVIE,    4, 0, 0x00, 123, 0x7F0, 0u, 0u, "OPEN LOG / HLG",    "ACESCCT / OPENLOG / HLG BT.2020" },
    { PARENT_MOVIE,    8, 0, 0x00, 127, 0x7F1, 0u, 0u, "SHUTTER ANGLE",     "CINEMA SHUTTER ANGLE (DEG)" },
    { PARENT_MOVIE,    6, 0, 0x00, 135, 0x7F2, 0u, 0u, "SYNCHRO SCAN",      "ANTI-FLICKER SYNCHRO SCAN" },
    { PARENT_MOVIE,    5, 0, 0x00, 141, 0x7F3, 0u, 0u, "ANAMORPHIC DESQ",   "ANAMORPHIC DESQUEEZE" },

    /* 7. AUDIO SETTING (tbl=103) — 1 Pro submenu */
    { PARENT_AUDIO,    4, 0, 0x00, 146, 0x7F4, 0u, 0u, "AUDIO PRO DSP",     "WM8962 24B/48K HPF+LIMITER" },

    /* 8. PLAY BACK MENU (tbl=108) — 3 Pro submenus */
    { PARENT_PLAYBACK, 3, 0, 0x00, 150, 0x7F5, 0u, 0u, "FOCUS POINT DISP",  "SHOW ACTIVE AF BOX IN PLAY" },
    { PARENT_PLAYBACK, 3, 0, 0x00, 153, 0x7F6, 0u, 0u, "FAST PLAY CACHE",   "ZERO-LAG SDRAM THUMB CACHE" },
    { PARENT_PLAYBACK, 3, 0, 0x00, 156, 0x7F7, 0u, 0u, "FAST RAW PREVIEW",  "CACHED BAYER RAW CONV PREVIEW" },

    /* 9. SCREEN SET-UP (tbl=425) — 11 Pro submenus */
    { PARENT_SCREEN_SETUP, 2, 0, 0x00, 159, 0x7F8, 0u, 0u, "SMOKED SLATE THEME",  "DARK SLATE MENU PALETTE" },
    { PARENT_SCREEN_SETUP, 2, 0, 0x00, 161, 0x7F9, 0u, 0u, "STARLIGHT MODE",      "DARKROOM RED NIGHT THEME" },
    { PARENT_SCREEN_SETUP, 3, 0, 0x00, 163, 0x7FA, 0u, 0u, "REAR LCD REFRESH",    "REAR LCD 60HZ / ECO REFRESH" },
    { PARENT_SCREEN_SETUP, 6, 0, 0x00, 166, 0x7FB, 0u, 0u, "DISPLAY PROFILE",     "LCD COLOR & NIGHT PROFILE" },
    { PARENT_SCREEN_SETUP, 4, 0, 0x00, 172, 0x7FC, 0u, 0u, "TOP LCD PRO HUD",     "304x230 TOP SUB-LCD PRO HUD" },
    { PARENT_SCREEN_SETUP, 4, 0, 0x00, 176, 0x7FD, 0u, 0u, "3-AXIS LEVEL / TELEM","3-AXIS LEVEL + BATT% + TEMP" },
    { PARENT_SCREEN_SETUP, 9, 0, 0x00, 180, 0x7FE, 0u, 0u, "SURROUND VIEW",       "SURROUND VIEW" },
    { PARENT_SCREEN_SETUP, 6, 0, 0x00, 189, 0x7FF, 0u, 0u, "CINEMA SCOPES",       "WAVEFORM / VECTOR / EL ZONE" },
    { PARENT_SCREEN_SETUP, 4, 0, 0x00, 195, 0x800, 0u, 0u, "DIRECTORS PIP",       "DIRECTORS VIEW TELE PIP" },
    { PARENT_SCREEN_SETUP, 3, 0, 0x00, 199, 0x801, 0u, 0u, "KEYSTONE GUIDE",      "KEYSTONE GUIDE" },
    { PARENT_SCREEN_SETUP, 3, 0, 0x00, 202, 0x802, 0u, 0u, "IBIS STABILITY",      "IBIS STABILITY TARGET" },

    /* 10. BUTTON/DIAL (tbl=426) — TOUCH IN MENUS folded into TOUCH SCREEN SETTING (0x01582A28), default ON! */
    { PARENT_BUTTON_DIAL, 3, 1, 0x00, 205, 0x803, 0u, 0u, "TOUCH IN MENUS",   "TOUCH TAP & SCROLL IN MENUS" },
    { PARENT_BUTTON_DIAL, 3, 0, 0x00, 208, 0x804, 0u, 0u, "PRO FN SHORTCUTS", "9 CUSTOM PRO FN BINDINGS" },

    /* 11. CONNECTION SETTING (tbl=429, dgrp=0x1DF, parent_val=0x20..0x21) */
    { PARENT_CONNECTION,  3, 0, 0x20, 211, 0x805, 0u, 0u, "WIFI 3X TURBO",     "BCM43438 3X SDIO ZERO-COPY" },
    { PARENT_CONNECTION,  4, 0, 0x21, 214, 0x806, 0u, 0u, "USB-C TETHER / UVC","DWC3 MTP PING-PONG & UVC 1.5" },

    /* 12. POWER MANAGEMENT (tbl=427, dgrp=0x12D, parent_val=0x20..0x23) */
    { PARENT_POWER_MGMT,  3, 0, 0x20, 218, 0x807, 0u, 0u, "SYSTEM TURBO",      "STOCK UI/MATH/AF/CAPTURE TURBO" },
    { PARENT_POWER_MGMT,  2, 0, 0x21, 221, 0x808, 0u, 0u, "FAST WAKE CACHE",   "LENS CATALOG CRC WAKE CACHE" },
    { PARENT_POWER_MGMT,  3, 0, 0x22, 223, 0x809, 0u, 0u, "SAFE POWER / CLEAN","FAST SAFE OFF & 2X CLEAN" },
    { PARENT_POWER_MGMT,  2, 0, 0x23, 226, 0x80A, 0u, 0u, "RUNTIME MEM GUARD", "REAL-TIME MEMORY & BKUP GUARD" },
    { PARENT_POWER_MGMT,  2, 1, 0x24, 228, 0x80B, 0u, 0u, "SOFT SLEEP",        "DRAM-PRESERVING SOFT SLEEP" }
};

static const ProOptDesc k_pro_dr_opts[PRO_DR_VAL_COUNT] = {
    { "DR800",      "EXTENDED DR800 (+3 EV)" },
    { "DR800 AUTO", "AUTO DR800 HIGHLIGHT PROTECT" }
};
static const ProOptDesc k_pro_drp_opts[PRO_DRP_VAL_COUNT] = {
    { "AREA OPT",   "AREA OPTIMAL D-RANGE" },
    { "AREA STR",   "AREA OPTIMAL STRONG" }
};
static const ProOptDesc k_pro_skin_opts[PRO_SKIN_VAL_COUNT] = {
    { "AI",         "AI SKIN PRO" }
};
static const ProOptDesc k_pro_raw_rec_opts[PRO_RAW_REC_VAL_COUNT] = {
    { "COMPACT 45", "COMPACT 45MB LSRAW" },
    { "12B FAST",   "12-BIT FAST 56MB" }
};
static const ProOptDesc k_pro_raw_bit_opts[PRO_RAW_BIT_VAL_COUNT] = {
    { "16BIT(DGO)", "16-BIT (DGO)" },
    { "12B FAST",   "12-BIT FAST (~56MB)" },
    { "COMPACT",    "COMPACT (~45-56MB)" }
};
static const ProOptDesc k_pro_mov_pix_opts[PRO_MOV_PIX_VAL_COUNT] = {
    { "4K 4:3 OG",   "3840x2880" },
    { "2.9K 4:3",    "2880x2160" },
    { "4K 1:1 CROP", "3840x2160" }
};
static const ProOptDesc k_pro_mov_fps_opts[PRO_MOV_FPS_VAL_COUNT] = {
    { "75P",        "75P (FHD)" },
    { "120P",       "120P (720P)" }
};
static const ProOptDesc k_pro_mov_br_opts[PRO_MOV_BR_VAL_COUNT] = {
    { "500Mbps",    "500Mbps" },
    { "600Mbps",    "600Mbps" },
    { "720Mbps",    "720Mbps" },
    { "50Mbps",     "50Mbps" },
    { "75Mbps",     "75Mbps" }
};

/* Returns 0 ONLY for the 19 standalone live-wired items visible in parent tabs
 * for v12.0 (zero placebo rows!). Folded live-wired items (3, 11, 24, 25, 26)
 * remain accessible inside their native stock menus; all 31 remaining unhooked/staged
 * items remain hidden with ABI-stable enums/getters intact. */
static uint32_t is_menu_hidden_in_parent(uint32_t m) {
    switch (m) {
        case PRO_MENU_LIVE_ND:
        case PRO_MENU_LIVE_GND:
        case PRO_MENU_PRO_JPEG_HDR:
        case PRO_MENU_ASYNC_CLARITY:
        case PRO_MENU_DUAL_GAIN_SW_DGO:
        case PRO_MENU_FLOG2_GAMUT:
        case PRO_MENU_AUDIO_PRO_DSP:
        case PRO_MENU_PB_FOCUS_POINT:
        case PRO_MENU_GLASS_EFFECT:
        case PRO_MENU_STARLIGHT_MODE:
        case PRO_MENU_REAR_LCD_REFRESH:
        case PRO_MENU_DISPLAY_PROFILE:
        case PRO_MENU_TOP_LCD_PRO_HUD:
        case PRO_MENU_LEVEL_TELEM_HUD:
        case PRO_MENU_SURROUND_VIEW:
        case PRO_MENU_TOUCH_IN_MENUS:
        case PRO_MENU_PRO_FN_SHORTCUTS:
        case PRO_MENU_FAST_WAKE_CACHE:
        case PRO_MENU_SOFT_SLEEP:
            return 0u;
        default:
            return 1u;
    }
}

/* 2 Pro modes appended directly to PIXEL SHIFT (tbl=117, 5 stock + 2 Pro = 7 <= 7 icon cap!) */
static const ProOptDesc k_pro_ps_opts[PRO_PS_VAL_COUNT] = {
    { "PS4",    "4-SHOT IN-CAMERA PIXEL SHIFT" },
    { "PS+BKT", "4-SHOT PIXEL SHIFT + FOCUS + AE" }
};

/* =========================================================================
 * Static RAM Pools (.pro_menu_tables — Pinned VMA @ 0x00897000..0x0089F000!)
 * ========================================================================= */

#define CAP_DRIVE        13u /*  8 stock +  4 Pro + 1 sentinel */
#define CAP_PIXEL_SHIFT   8u /*  5 stock +  2 Pro + 1 sentinel (7 <= 7 icon cap!) */
#define CAP_IQ           34u /* 24 stock +  9 Pro + 1 sentinel */
#define CAP_AFMF         22u /* 18 stock +  3 Pro + 1 sentinel */
#define CAP_SHOOTING     25u /* 15 stock +  9 Pro + 1 sentinel */
#define CAP_FLASH         8u /*  6 stock +  1 Pro + 1 sentinel */
#define CAP_MOVIE        29u /* 21 stock +  7 Pro + 1 sentinel */
#define CAP_AUDIO         9u /*  7 stock +  1 Pro + 1 sentinel */
#define CAP_PLAYBACK     22u /* 18 stock +  3 Pro + 1 sentinel */
#define CAP_SCREEN_SETUP 38u /* 26 stock + 11 Pro + 1 sentinel */
#define CAP_BUTTON_DIAL  21u /* 18 stock +  2 Pro + 1 sentinel */
#define CAP_CONNECTION   10u /*  7 stock +  2 Pro + 1 sentinel */
#define CAP_POWER_MGMT   11u /*  5 stock +  5 Pro + 1 sentinel */
#define CAP_FS_SETTINGS  18u /* 13 stock +  4 Pro + 1 sentinel (shared by 0x0153A8C8 & 0x0153A8E8!) */
#define CAP_FS_FN_QUICK  18u /* 13 stock +  4 Pro + 1 sentinel (0x0150F970) */
#define CAP_FS_QMENU     24u /* 19 stock +  4 Pro + 1 sentinel (0x0152A138) */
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

#define PARENT_POOL_CAP  (CAP_DRIVE + CAP_PIXEL_SHIFT + CAP_IQ + CAP_AFMF + \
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
                          CAP_MOV_FPS + CAP_MOV_FPS_Q + CAP_MOV_FMT)

#define CHILD_POOL_CAP   (PRO_TOTAL_CHILD_OPTS + PRO_DGRP_COUNT)

/*
 * Permanent .pro_menu_tables (0x00860000..0x0087FFFF, 128 KiB cap — shared across A/B swaps!):
 *   - g_parent_entries, g_parent_props (pointed to by ALL 37 ROM MenuTables!)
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

static FujiMenuEntry     g_parent_entries[PARENT_POOL_CAP]    PRO_MENU_TABLES_SEC;
static FujiMenuItemProps g_parent_props[PARENT_POOL_CAP]      PRO_MENU_TABLES_SEC;
static FujiMenuTable     g_child_tables[PRO_DGRP_COUNT]       PRO_MENU_TABLES_SEC;
static FujiMenuEntry     g_child_entries[CHILD_POOL_CAP]      PRO_MENU_TABLES_SEC;
static FujiMenuItemProps g_child_props[CHILD_POOL_CAP]        PRO_MENU_TABLES_SEC;
static ProParentBackup   g_parent_backups[PARENT_COUNT]       PRO_MENU_TABLES_SEC;
static char              g_menu_str_pool[PRO_MENU_STR_POOL_CAP] PRO_MENU_TABLES_SEC;
static uint32_t          g_menu_str_used                      PRO_MENU_TABLES_SEC;

_Static_assert(sizeof(g_parent_entries) + sizeof(g_parent_props) +
               sizeof(g_child_tables) + sizeof(g_child_entries) +
               sizeof(g_child_props) + sizeof(g_parent_backups) +
               sizeof(g_menu_str_pool) + sizeof(g_menu_str_used) <= PRO_MENU_ARENA_CAP,
               ".pro_menu_tables must fit strictly inside 128 KiB (0x00860000..0x0087FFFF)");

/* Global RAM-only Pro menu state in NOLOAD .pro_shared_state (survives A/B swaps!) */
ProNativeMenuState g_pro_menu_state PRO_SHARED_STATE;
static uint32_t    g_pro_menu_state_lock PRO_SHARED_STATE;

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
        for (uint32_t m = 0u; m < PRO_DGRP_COUNT; m++) {
            g_pro_menu_state.values[m] = k_pro_menus[m].default_val;
        }
        if (g_parent_backups[0].table_addr != 0u) {
            g_pro_menu_state.installed = 1u;
        }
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
 * Parent Table Descriptor Metadata (All 17 Native Tables)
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
      152u, 11u, FUJI_DGRP_MOVIE_FMT }
};

/* =========================================================================
 * Build Child MenuTables & Extend Stock Parent Tables in RAM
 * ========================================================================= */

static void build_child_tables(void) {
    uint32_t cursor = 0u;

    for (uint32_t m = 0; m < PRO_DGRP_COUNT; m++) {
        const ProMenuDesc *md = &k_pro_menus[m];
        const ProParentSpec *ps = &k_parent_specs[md->parent_idx];
        FujiMenuTable *ct = &g_child_tables[m];

        FujiMenuEntry *ent = &g_child_entries[cursor];
        FujiMenuItemProps *prp = &g_child_props[cursor];

        ct->root_tbl_id    = ps->expected_root; /* Always < 432! */
        ct->menu_type      = ps->expected_kind; /* Matches parent (0, 8, or 13) */
        ct->disp_grp       = md->disp_grp;      /* 0x7D5..0x80B (< 2192, > 0x7D1) */
        ct->pad06          = 0u;
        ct->items_per_page = (ps->expected_kind == 13u) ? 7u : 8u;
        ct->flags          = 0u;
        ct->parent         = (const FujiMenuTable *)(uintptr_t)ps->table_addr;
        ct->entries        = ent;
        ct->props48        = prp;
        ct->tbl_id         = PRO_CHILD_TID_BASE + m;

        for (uint32_t k = 0; k < md->opt_count; k++) {
            const ProOptDesc *od = &k_pro_opts[md->opt_offset + k];
            ent[k].item_val = k;
            ent[k].sub_tbl  = NULL;

            pro_zero_u32(prp[k].w, 12u);
            if (ps->expected_kind == 13u) {
                /* DRIVE submenu convention: custom 4-bit AA icon + ASCII title/sub */
                prp[k].w[1] = md->child_icon_base + k;
                prp[k].w[3] = menu_intern_u32(md->title_label);
                prp[k].w[4] = menu_intern_u32(od->long_label);
            } else if (ps->expected_kind == 8u) {
                /* SET UP child popup fits ~20 chars cleanly: show short_label (<=11 chars, zero clipping!) */
                uint32_t sl = menu_intern_u32(od->short_label);
                prp[k].w[1] = sl;
                prp[k].w[2] = sl;
            } else {
                /* Standard leaf convention: w[1] = short label, w[2] = long label */
                prp[k].w[1] = menu_intern_u32(od->short_label);
                prp[k].w[2] = menu_intern_u32(od->long_label);
            }
        }

        ent[md->opt_count].item_val = FUJI_MENU_SENTINEL_VAL;
        ent[md->opt_count].sub_tbl  = NULL;
        pro_fill_props_sentinel(&prp[md->opt_count]);

        cursor += (uint32_t)md->opt_count + 1u;
    }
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

    /* v0.1.0 zero-placebo: leave MOVIE FILE FORMAT (0x40D) 100% stock until
     * continuous movie frame-tap R&D lands for v0.2. */
    if (p_idx == PARENT_MOV_FMT || p_idx == PARENT_MOV_FMT_MYMENU) {
        bk->table_addr   = ps->table_addr;
        bk->orig_entries = src_ent;
        bk->orig_props48 = src_prp;
        bk->orig_count   = 3u;
        bk->new_count    = 3u;
        bk->orig_ipp     = (uint8_t)tbl->items_per_page;
        bk->pad          = 0u;
        return 1u;
    }

    /* Shared twin tables:
     *   - 0x0153A8E8 -> 0x0153A8C8 (same ROM pointers)
     *   - 0x01533080 -> 0x01533060 (same ROM pointers)
     *   - 0x014FB648 -> 0x015012A8 (byte-identical entries & props48)
     * Re-use the already-built extended pool with zero duplicate RAM! */
    if (p_idx == PARENT_FS_MYMENU || p_idx == PARENT_FACE_EYE_MYMENU || p_idx == PARENT_PS_ALT ||
        p_idx == PARENT_DRANGE_MYMENU || p_idx == PARENT_DRP_MYMENU || p_idx == PARENT_SKIN_MYMENU ||
        p_idx == PARENT_MOV_FACE_EYE_MYMENU || p_idx == PARENT_MF_ASSIST_MYMENU ||
        p_idx == PARENT_MOV_MF_ASSIST_MYMENU || p_idx == PARENT_MOV_FMT_MYMENU) {
        const ProParentBackup *base_bk = &g_parent_backups[
            (p_idx == PARENT_FS_MYMENU) ? PARENT_FS_SETTINGS :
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
        dst_prp[8].w[1] = menu_intern_u32("SUBJECT DETECTION SETTING");
    } else if (p_idx == PARENT_MOV_AFMF && stock_n > 4u && dst_ent[4].item_val == 0x001Du) {
        dst_prp[4].w[1] = menu_intern_u32("SUBJECT DETECTION SETTING");
    }

    uint32_t n = stock_n;

    if (p_idx == PARENT_PIXEL_SHIFT) {
        for (uint32_t k = 0; k < PRO_PS_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }
            dst_ent[n].item_val = PRO_PS_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[1] = PRO_ICON_PS4 + k;
            dst_prp[n].w[3] = menu_intern_u32("PRO PIXEL SHIFT");
            dst_prp[n].w[4] = menu_intern_u32(k_pro_ps_opts[k].long_label);
            n++;
        }
    } else if (p_idx == PARENT_FS_SETTINGS || p_idx == PARENT_FS_FN_QUICK) {
        /* Append 4 Pro Film Sims natively into kind=3 Film Simulation tables */
        for (uint32_t k = 0; k < PRO_FSIM_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }
            const ProFilmSimDesc *fs = &k_pro_fsim_opts[k];
            dst_ent[n].item_val = PRO_FSIM_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[0]  = FUJI_MSG_HDR_FILM_SIM;
            dst_prp[n].w[1]  = (p_idx == PARENT_FS_SETTINGS)
                                 ? fs->rail_icon
                                 : 0u;
            dst_prp[n].w[2]  = menu_intern_u32(fs->row_label);
            dst_prp[n].w[3]  = menu_intern_u32(fs->long_label);
            dst_prp[n].w[4]  = fs->badge36_icon;
            dst_prp[n].w[6]  = fs->small36_icon;
            /* Match stock FS[12] (B&W) layout: keep w[7..11] = 0 so Film Sim picker
             * renders the clean unclipped full-height green-topped w[2]/w[3] card instead
             * of the stock Q-INFO preview card whose switch(item_val) lacks 0x20..0x23. */
            n++;
        }
    } else if (p_idx == PARENT_FS_QMENU) {
        /* Append 4 Pro Film Sims natively into kind=2 Q-Menu Film Simulation table */
        for (uint32_t k = 0; k < PRO_FSIM_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }
            const ProFilmSimDesc *fs = &k_pro_fsim_opts[k];
            dst_ent[n].item_val = PRO_FSIM_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[0] = menu_intern_u32(fs->qmenu_title);
            dst_prp[n].w[4] = fs->qmenu80_icon;
            n++;
        }
    } else if (p_idx == PARENT_FACE_EYE || p_idx == PARENT_FACE_EYE_FN ||
               p_idx == PARENT_MOV_FACE_EYE || p_idx == PARENT_MOV_FACE_EYE_FN) {
        /* XP5/6-style SUBJECT DETECTION SETTING (Still 0x01533060/80/DE68 dgrp=0x3FA
         * AND Movie 0x01533020/40/DE48 dgrp=0x3FB):
         * Update header title w[0] on stock rows 0..1 of settings/mymenu (leave Fn props untouched),
         * then append 5 RAM-only Pro Subject Detection modes (val 0x21..0x25)! */
        uint32_t subj_hdr = menu_intern_u32("SUBJECT DETECTION SETTING");
        if (p_idx == PARENT_FACE_EYE || p_idx == PARENT_MOV_FACE_EYE) {
            for (uint32_t i = 0; i < stock_n; i++) {
                dst_prp[i].w[0] = subj_hdr;
            }
        }
        for (uint32_t k = 0; k < PRO_SUBJ_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }
            const ProSubjectAfDesc *sd = &k_pro_subj_opts[k];
            dst_ent[n].item_val = sd->item_val;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[0] = subj_hdr;
            dst_prp[n].w[1] = menu_intern_u32(sd->short_label);
            dst_prp[n].w[2] = menu_intern_u32(sd->row_label);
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
    } else if (p_idx == PARENT_RAW_BIT) {
        for (uint32_t k = 0; k < PRO_RAW_BIT_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_RAW_BIT_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            dst_prp[n].w[0] = 0xB95u;
            dst_prp[n].w[1] = menu_intern_u32(k_pro_raw_bit_opts[k].short_label);
            dst_prp[n].w[2] = menu_intern_u32(k_pro_raw_bit_opts[k].long_label);
            n++;
        }
    } else if (p_idx == PARENT_TOUCH_SET) {
        if (n + 1u >= ps->pool_cap) return 0u;
        dst_ent[n].item_val = PRO_TOUCH_SET_VAL;
        dst_ent[n].sub_tbl  = &g_child_tables[PRO_MENU_TOUCH_IN_MENUS];
        pro_zero_u32(dst_prp[n].w, 12u);
        dst_prp[n].w[0] = 0x933u;
        dst_prp[n].w[2] = menu_intern_u32("TOUCH IN MENUS");
        n++;
    } else if (p_idx == PARENT_MOV_PIXEL || p_idx == PARENT_MOV_PIXEL_Q) {
        for (uint32_t k = 0; k < PRO_MOV_PIX_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_MOV_PIX_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            if (p_idx == PARENT_MOV_PIXEL_Q) {
                dst_prp[n].w[0] = menu_intern_u32(k_pro_mov_pix_opts[k].short_label);
                dst_prp[n].w[4] = 0xFF00097Eu;
            } else {
                dst_prp[n].w[0] = 0x981u;
                dst_prp[n].w[2] = menu_intern_u32(k_pro_mov_pix_opts[k].short_label);
                dst_prp[n].w[3] = menu_intern_u32(k_pro_mov_pix_opts[k].long_label);
            }
            n++;
        }
    } else if (p_idx == PARENT_MOV_FPS || p_idx == PARENT_MOV_FPS_Q) {
        for (uint32_t k = 0; k < PRO_MOV_FPS_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_MOV_FPS_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            if (p_idx == PARENT_MOV_FPS_Q) {
                dst_prp[n].w[0] = menu_intern_u32(k_pro_mov_fps_opts[k].short_label);
                dst_prp[n].w[4] = 0xFF000981u;
            } else {
                dst_prp[n].w[0] = 0x981u;
                dst_prp[n].w[2] = menu_intern_u32(k_pro_mov_fps_opts[k].short_label);
                dst_prp[n].w[3] = menu_intern_u32(k_pro_mov_fps_opts[k].long_label);
            }
            n++;
        }
    } else if (p_idx == PARENT_MOV_BITRATE || p_idx == PARENT_MOV_BITRATE_Q) {
        /* Append 500Mbps (0x20), 600Mbps (0x21), 720Mbps (0x22) natively into
         * stock MOVIE BITRATE (0x0154F150) & Q-Menu BITRATE (0x0152C348)! */
        for (uint32_t k = 0; k < PRO_MOV_BR_VAL_COUNT; k++) {
            if (n + 1u >= ps->pool_cap) return 0u;
            dst_ent[n].item_val = PRO_MOV_BR_VAL_BASE + k;
            dst_ent[n].sub_tbl  = NULL;
            pro_zero_u32(dst_prp[n].w, 12u);
            if (p_idx == PARENT_MOV_BITRATE_Q) {
                dst_prp[n].w[0] = menu_intern_u32(k_pro_mov_br_opts[k].short_label);
                dst_prp[n].w[4] = 0xFF000987u; /* Valid stock 400M Q-Menu tile icon */
            } else {
                uint32_t lbl = menu_intern_u32(k_pro_mov_br_opts[k].long_label);
                dst_prp[n].w[0] = 0x981u;      /* Stock MOVIE MODE header MSG ID */
                dst_prp[n].w[2] = lbl;
                dst_prp[n].w[3] = lbl;
            }
            n++;
        }
    } else if (p_idx == PARENT_MOV_FMT) {
        /* Unreachable (v0.1.0 keeps FILE FORMAT 100% stock); retained for clarity. */
        return 1u;
    } else {
        for (uint32_t m = 0; m < PRO_DGRP_COUNT; m++) {
            const ProMenuDesc *md = &k_pro_menus[m];
            if (md->parent_idx != p_idx &&
                !(p_idx == PARENT_DRIVE_ALT && md->parent_idx == PARENT_DRIVE)) {
                continue;
            }
            if (is_menu_hidden_in_parent(m)) {
                continue;
            }
            if (n + 1u >= ps->pool_cap) {
                return 0u;
            }

            if (p_idx == PARENT_DRIVE || p_idx == PARENT_DRIVE_ALT) {
                dst_ent[n].item_val = md->parent_val;
                dst_ent[n].sub_tbl  = &g_child_tables[m];
                pro_zero_u32(dst_prp[n].w, 12u);
                dst_prp[n].w[1] = md->icon_id;
            } else if (ps->expected_kind == 8u) {
                /* SET UP submenus (SCREEN / BUTTON_DIAL / CONNECTION / POWER_MGMT): w[0]=hdr, w[2]=label */
                dst_ent[n].item_val = (p_idx == PARENT_POWER_MGMT || p_idx == PARENT_CONNECTION)
                                        ? (uint32_t)md->parent_val
                                        : (PRO_ITEM_VAL_BASE + m);
                dst_ent[n].sub_tbl  = &g_child_tables[m];
                pro_zero_u32(dst_prp[n].w, 12u);
                dst_prp[n].w[0] = ps->header_msg_id;
                dst_prp[n].w[2] = menu_intern_u32(md->row_label);
            } else {
                /* Standard tabs (I.Q. / AF_MF / SHOOTING / FLASH / MOVIE / AUDIO / PLAYBACK): w[0]=hdr, w[1]=label */
                dst_ent[n].item_val = PRO_ITEM_VAL_BASE + m;
                dst_ent[n].sub_tbl  = &g_child_tables[m];
                pro_zero_u32(dst_prp[n].w, 12u);
                dst_prp[n].w[0] = ps->header_msg_id;
                dst_prp[n].w[1] = menu_intern_u32(md->row_label);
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
    if (p_idx == PARENT_DRIVE || p_idx == PARENT_DRIVE_ALT) {
        tbl->items_per_page = (n <= 10u) ? n : 10u;
    }
    tbl->entries = dst_ent;
    tbl->props48 = dst_prp;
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
    for (uint32_t m = 0; m < PRO_DGRP_COUNT; m++) {
        g_pro_menu_state.values[m] = k_pro_menus[m].default_val;
    }
    gfx_pro_ui_theme_init();

    build_child_tables();
    pro_clean_dcache_range((uintptr_t)g_child_tables, (uint32_t)sizeof(g_child_tables));
    pro_clean_dcache_range((uintptr_t)g_child_entries, (uint32_t)sizeof(g_child_entries));
    pro_clean_dcache_range((uintptr_t)g_child_props, (uint32_t)sizeof(g_child_props));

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

uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id) {
    if (menu_id >= PRO_DGRP_COUNT) {
        return 0u;
    }
    pro_menu_ensure_state_init();
    uint32_t val = (uint32_t)__atomic_load_n(&g_pro_menu_state.values[menu_id], __ATOMIC_ACQUIRE);
    if (val >= (uint32_t)k_pro_menus[menu_id].opt_count) {
        gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, val, menu_id);
        return 0u;
    }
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
    return (v <= PRO_SUBJ_VAL_COUNT) ? v : 0u;
}

uint32_t gfx_pro_native_menus_get_dual_gain(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_DUAL_GAIN_SW_DGO);
}

uint32_t gfx_pro_native_menus_get_sw_dgo(void) {
    if (gfx_pro_native_menus_get_val(PRO_MENU_DUAL_GAIN_SW_DGO) == 3u) {
        return 1u;
    }
    if (gfx_pro_native_menus_get_val(PRO_MENU_HIGH_ISO_AI_NR) == 2u) {
        return 1u;
    }
    return 0u;
}

uint32_t gfx_pro_native_menus_get_jpeg_hdr(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_PRO_JPEG_HDR);
}

uint32_t gfx_pro_native_menus_get_film_sim_pro(void) {
    pro_menu_ensure_state_init();
    uint32_t fs = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE);
    if (fs >= PRO_FSIM_VAL_BASE && fs <= PRO_FSIM_VAL_LAST) {
        return (fs - PRO_FSIM_VAL_BASE) + 1u; /* 1=OPEN REAL, 2=CHROMA PRO, 3=WARM NEG+, 4=USER .CUBE */
    }
    return 0u;
}

uint32_t gfx_pro_native_menus_get_soft_sleep(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_SOFT_SLEEP);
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

static inline uint32_t is_pro_parent_item(uint16_t disp_grp, uint32_t item_val) {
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
    return (disp_grp == FUJI_DGRP_FILM_SIM &&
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
    if (disp_grp == FUJI_DGRP_RAW_BIT)     return (item_val >= PRO_RAW_BIT_VAL_BASE && item_val <= PRO_RAW_BIT_VAL_LAST) ? 1u : 0u;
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

/* Fast zero-barrier filters: return 0 immediately for 100% of unhandled stock calls
 * so stock firmware never pays 6x dmb ish + 3x ldrex/strex on ProGuardTelem! */
static inline uint32_t is_pro_interesting_get_dgrp(uint16_t disp_grp) {
    if (is_pro_dgrp(disp_grp)) return 1u;
    if (disp_grp == FUJI_DGRP_DRV_MENU) return g_pro_menu_state.pro_drive_mode != 0u;
    if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT) return g_pro_menu_state.pro_ps_mode >= PRO_PS_VAL_BASE;
    if (disp_grp == FUJI_DGRP_FILM_SIM) return g_pro_menu_state.pro_film_sim_mode != 0u;
    if (disp_grp == FUJI_DGRP_FACE_EYE || disp_grp == FUJI_DGRP_MOV_FACE_EYE) return g_pro_menu_state.pro_subject_af != 0u;
    if (disp_grp == FUJI_DGRP_MF_ASSIST || disp_grp == FUJI_DGRP_MOV_MF_ASSIST) {
        return g_pro_menu_state.values[PRO_MENU_MF_GREEN_PDAF] != 0u;
    }
    if (disp_grp == FUJI_DGRP_DRANGE) return g_pro_menu_state.pro_dr_mode != 0u;
    if (disp_grp == FUJI_DGRP_DRP) return g_pro_menu_state.pro_drp_mode != 0u;
    if (disp_grp == FUJI_DGRP_SMOOTH_SKIN) return g_pro_menu_state.pro_skin_mode != 0u;
    if (disp_grp == FUJI_DGRP_RAW_REC) return g_pro_menu_state.pro_raw_rec_mode != 0u;
    if (disp_grp == FUJI_DGRP_RAW_BIT) return g_pro_menu_state.pro_raw_bit_mode != 0u;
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
    if (is_pro_dgrp(disp_grp)) return 1u;
    if (is_pro_parent_item(disp_grp, item_val)) return 1u;
    if (disp_grp == FUJI_DGRP_DRV_MENU && item_val >= PRO_DRV_VAL_BASE && item_val <= PRO_DRV_VAL_LAST) return 1u;
    if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT && item_val >= PRO_PS_VAL_BASE && item_val <= PRO_PS_VAL_LAST) return 1u;
    if (is_pro_fsim_val(disp_grp, item_val) || is_pro_subj_val(disp_grp, item_val) ||
        is_pro_folded_iq_val(disp_grp, item_val)) return 1u;
    return 0u;
}

/* Hook 1: menu_pred @ 0x02170F44 — 0 = enabled, 1 = grayed, 3 = hidden. */
uint32_t gfx_pro_hook_menu_pred(uint16_t disp_grp, uint32_t item_val, uint32_t *out_ret) {
    if (!is_pro_interesting_pred_pair(disp_grp, item_val)) {
        return 0u;
    }
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u;

    if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE);
        if (out_ret != NULL) {
            *out_ret = (item_val < (uint32_t)k_pro_menus[idx].opt_count) ? 0u : 3u;
        }
        handled = 1u;
    } else if (is_pro_parent_item(disp_grp, item_val)) {
        if (out_ret != NULL) {
            *out_ret = 0u;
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
            *out_ret = 0u;
        }
        handled = 1u;
    }

    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_MENU);
    return handled;
}

/* Hook 2: menu_get @ 0x021697E4 — u32(u16 disp_grp) */
uint32_t gfx_pro_hook_menu_get(uint16_t disp_grp, uint32_t *out_ret) {
    if (!is_pro_interesting_get_dgrp(disp_grp)) {
        return 0u;
    }
    pro_menu_ensure_state_init();
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u;

    if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE);
        uint32_t val = (uint32_t)__atomic_load_n(&g_pro_menu_state.values[idx], __ATOMIC_ACQUIRE);
        if (val >= (uint32_t)k_pro_menus[idx].opt_count) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, val, (uint32_t)disp_grp);
            val = 0u;
        }
        if (out_ret != NULL) {
            *out_ret = val;
        }
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_MENU) {
        uint32_t drv = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_drive_mode, __ATOMIC_ACQUIRE);
        if (drv != 0u) {
            if (drv != FUJI_DRV_VAL_PIXEL_SHIFT &&
                (drv < PRO_DRV_VAL_BASE || drv > PRO_DRV_VAL_LAST)) {
                gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, drv, (uint32_t)disp_grp);
            } else {
                if (out_ret != NULL) {
                    *out_ret = drv;
                }
                handled = 1u;
            }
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
    } else if (disp_grp == FUJI_DGRP_FILM_SIM) {
        uint32_t fs = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE);
        if (fs != 0u) {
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
        if (sj != 0u) {
            if (sj > PRO_SUBJ_VAL_COUNT) {
                gfx_pro_guard_record_fault(PRO_GUARD_ERR_MENU_CLAMPED, sj, (uint32_t)disp_grp);
            } else {
                if (out_ret != NULL) {
                    *out_ret = 0x0020u + sj; /* 0x21..0x25 */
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
        if (v >= PRO_DR_VAL_BASE && v <= PRO_DR_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_DRP) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_drp_mode, __ATOMIC_ACQUIRE);
        if (v >= PRO_DRP_VAL_BASE && v <= PRO_DRP_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_SMOOTH_SKIN) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_skin_mode, __ATOMIC_ACQUIRE);
        if (v >= PRO_SKIN_VAL_BASE && v <= PRO_SKIN_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_RAW_REC) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_raw_rec_mode, __ATOMIC_ACQUIRE);
        if (v >= PRO_RAW_REC_VAL_BASE && v <= PRO_RAW_REC_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_RAW_BIT) {
        uint32_t v = (uint32_t)__atomic_load_n(&g_pro_menu_state.pro_raw_bit_mode, __ATOMIC_ACQUIRE);
        if (v >= PRO_RAW_BIT_VAL_BASE && v <= PRO_RAW_BIT_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_MOVIE_PIXEL) {
        uint32_t v = (uint32_t)__atomic_load_n(PRO_MOV_PIX_MODE_PTR, __ATOMIC_ACQUIRE);
        if (v >= PRO_MOV_PIX_VAL_BASE && v <= PRO_MOV_PIX_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
    } else if (disp_grp == FUJI_DGRP_MOVIE_FPS) {
        uint32_t v = (uint32_t)__atomic_load_n(PRO_MOV_FPS_MODE_PTR, __ATOMIC_ACQUIRE);
        if (v >= PRO_MOV_FPS_VAL_BASE && v <= PRO_MOV_FPS_VAL_LAST) { if (out_ret) *out_ret = v; handled = 1u; }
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
 *   - Live-commit DRIVE left-column items (0x608, 0x20..0x21):
 *       MUST match stock 0x608 (mode1=1, mode2=0, mode3=0 = leaf_ok_ret) so scrolling
 *       UP/DOWN live-commits pro_drive_mode (RAM-only) and 0x01f3d040(POP)->0x01f3cc54
 *       ->0x02186214(0x608) restores the exact LIVE ND (idx 8) / LIVE GND (idx 9) cursor!
 *   - Leaf options (is_pro_dgrp 0x7D5..0x80B, PIXEL SHIFT 5..6, Film Sim Pro 0x20..0x23):
 *       mode == 1: return 1 so 0x0206ca7c dispatches 0x02137bf8 -> menu_commit!
 *       mode == 2: return 0 for synchronous immediate close (ZERO async BKUP wait!).
 *       mode == 3: return 0 (unlocked / allowed). */
uint32_t gfx_pro_hook_menu_gate(uint32_t mode, uint16_t disp_grp, uint32_t item_val, uint32_t *out_ret) {
    if (!is_pro_interesting_pred_pair(disp_grp, item_val)) {
        return 0u;
    }
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u;
    uint32_t leaf_ok_ret = (mode == 1u) ? 1u : 0u;

    if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE);
        uint32_t valid = (item_val < (uint32_t)k_pro_menus[idx].opt_count) ? 1u : 0u;
        if (out_ret != NULL) {
            /* Out-of-range Pro option: return 0 on ALL modes (1/2/3) so 0x0206C9B8
             * never commits it and 0x01F83848 never enters infinite async BKUP wait! */
            *out_ret = valid ? leaf_ok_ret : 0u;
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
        /* Synchronous RAM-only commit (mode1=1, mode2=0, mode3=0; zero BKUP!) */
        if (out_ret != NULL) {
            *out_ret = leaf_ok_ret;
        }
        handled = 1u;
    }

    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_MENU);
    return handled;
}

/* Hook 4: menu_commit @ 0x0215DEBC — void(u16 disp_grp, u32 item_val)
 * STRICTLY RAM-ONLY: never touches stock BKUP! Syncs orthogonal Glass/Starlight themes live! */
uint32_t gfx_pro_hook_menu_commit(uint16_t disp_grp, uint32_t item_val) {
    pro_menu_ensure_state_init();
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_MENU);
    uint32_t handled = 0u;

    if (is_pro_dgrp(disp_grp)) {
        uint32_t idx = (uint32_t)(disp_grp - PRO_DGRP_BASE);
        if (item_val < (uint32_t)k_pro_menus[idx].opt_count) {
            __atomic_store_n(&g_pro_menu_state.values[idx], (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[idx >> 5],
                              (1u << (idx & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);

            /* Live orthogonal UI theme updates (zero reboot needed!) */
            if (idx == PRO_MENU_GLASS_EFFECT) {
                gfx_pro_ui_set_glass((uint8_t)(item_val != 0u));
            } else if (idx == PRO_MENU_STARLIGHT_MODE) {
                gfx_pro_ui_set_starlight((uint8_t)(item_val != 0u));
            } else if (idx == PRO_MENU_SOFT_SLEEP) {
                if (gfx_pro_soft_sleep_set_enabled != (void (*)(uint8_t))0) {
                    gfx_pro_soft_sleep_set_enabled((uint8_t)(item_val != 0u));
                }
            } else if (idx == PRO_MENU_PRO_VID_BITRATE || idx == PRO_MENU_FLOG2_GAMUT) {
                if (idx == PRO_MENU_PRO_VID_BITRATE) {
                    uint8_t br_code = (item_val == 0u) ? 0u : (uint8_t)(PRO_MOV_BR_VAL_BASE + (item_val - 1u));
                    __atomic_store_n(PRO_VID_BR_MODE_PTR, br_code, __ATOMIC_RELEASE);
                }
                if (pro_format_vid_ee_sync != (uint32_t (*)(void))0) {
                    (void)pro_format_vid_ee_sync();
                }
            } else if (idx == PRO_MENU_LIVE_ND) {
                static const uint8_t k_nd_frames[7] = { 0u, 2u, 4u, 8u, 16u, 32u, 64u };
                if (item_val == 0u) {
                    if (gfx_pro_lnd_dgo_disarm != (void (*)(void))0) {
                        gfx_pro_lnd_dgo_disarm();
                    }
                } else if (item_val < 7u &&
                           gfx_pro_lnd_dgo_arm_live_nd != (uint32_t (*)(uint32_t))0) {
                    (void)gfx_pro_lnd_dgo_arm_live_nd((uint32_t)k_nd_frames[item_val]);
                }
            } else if (idx == PRO_MENU_LIVE_GND) {
                if (item_val == 0u) {
                    if (gfx_pro_lnd_dgo_disarm != (void (*)(void))0) {
                        gfx_pro_lnd_dgo_disarm();
                    }
                } else if (item_val <= 5u &&
                           gfx_pro_lnd_dgo_arm_live_gnd != (uint32_t (*)(uint32_t))0) {
                    (void)gfx_pro_lnd_dgo_arm_live_gnd(item_val);
                }
            } else if (idx == PRO_MENU_DUAL_GAIN_SW_DGO) {
                if (item_val == 3u) {
                    if (gfx_pro_lnd_dgo_arm_sw_dgo != (uint32_t (*)(uint32_t, uint32_t))0) {
                        (void)gfx_pro_lnd_dgo_arm_sw_dgo(1024u, 1024u);
                    }
                } else if (gfx_pro_lnd_dgo_disarm != (void (*)(void))0) {
                    gfx_pro_lnd_dgo_disarm();
                }
            } else if (idx == PRO_MENU_PS_BKT_COMBO) {
                /* Keep active DRIVE -> PIXEL SHIFT Pro mode in sync without hijacking DRIVE */
                uint8_t cur_ps = __atomic_load_n(&g_pro_menu_state.pro_ps_mode, __ATOMIC_ACQUIRE);
                if (item_val == 1u || item_val == 2u) {
                    if (cur_ps != 0u) {
                        __atomic_store_n(&g_pro_menu_state.pro_ps_mode,
                                         (uint8_t)(PRO_PS_VAL_BASE + (item_val - 1u)),
                                         __ATOMIC_RELEASE);
                    }
                } else {
                    __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
                }
            }

            /* Keep DRIVE (0x608) cursor anchored on LIVE ND / LIVE GND while editing its sub-bar.
             * Do NOT clear pro_drive_mode when sub-option == 0 (OFF) so scrolling UP/DOWN from
             * LIVE ND / LIVE GND keeps exact cursor index; scrolling to any stock DRIVE row
             * clears pro_drive_mode cleanly below! */
            if (k_pro_menus[idx].parent_idx == PARENT_DRIVE) {
                __atomic_store_n(&g_pro_menu_state.pro_drive_mode, k_pro_menus[idx].parent_val, __ATOMIC_RELEASE);
                __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
            }
            pro_menu_dmb_sy();
        } else {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
        }
        handled = 1u;
    } else if (is_pro_parent_item(disp_grp, item_val)) {
        handled = 1u;
    } else if (disp_grp == FUJI_DGRP_DRV_MENU) {
        if (item_val >= PRO_DRV_VAL_BASE && item_val <= PRO_DRV_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_drive_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
            if (item_val == 0x22u) {
                __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_ES_FAST_PRESHOT], 3u, __ATOMIC_RELEASE);
            } else if (item_val == 0x23u) {
                __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_HIGH_ISO_AI_NR], 1u, __ATOMIC_RELEASE);
            }
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_DRV_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            __atomic_store_n(&g_pro_menu_state.pro_drive_mode, 0u, __ATOMIC_RELEASE);
            if (item_val != FUJI_DRV_VAL_PIXEL_SHIFT) {
                __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
            }
            if (gfx_pro_lnd_dgo_disarm != (void (*)(void))0) {
                gfx_pro_lnd_dgo_disarm();
            }
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (is_stock_drive_child_dgrp(disp_grp)) {
        /* Stock DRIVE child committed (STILL/CH/CL/AE/ISO/FS/WB BKT): clear Pro DRIVE mode */
        __atomic_store_n(&g_pro_menu_state.pro_drive_mode, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
        if (gfx_pro_lnd_dgo_disarm != (void (*)(void))0) {
            gfx_pro_lnd_dgo_disarm();
        }
        pro_menu_dmb_sy();
        handled = 0u;
    } else if (disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT) {
        if (item_val >= PRO_PS_VAL_BASE && item_val <= PRO_PS_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_ps_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_drive_mode, FUJI_DRV_VAL_PIXEL_SHIFT, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PS_BKT_COMBO],
                             (uint8_t)(item_val - PRO_PS_VAL_BASE + 1u), __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[PRO_MENU_PS_BKT_COMBO >> 5],
                              (1u << (PRO_MENU_PS_BKT_COMBO & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > PRO_PS_VAL_LAST) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            __atomic_store_n(&g_pro_menu_state.pro_ps_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_drive_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PS_BKT_COMBO], 0u, __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[PRO_MENU_PS_BKT_COMBO >> 5],
                              (1u << (PRO_MENU_PS_BKT_COMBO & 31u)), __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_FILM_SIM) {
        if (item_val >= PRO_FSIM_VAL_BASE && item_val <= PRO_FSIM_VAL_LAST) {
            /* 100% RAM-only Pro Look override: alternate stock commit r1 between
             * base slot 0x00 <-> 0x01 (0x02 unused on target!)
             * so EVERY transition (stock->Pro and Pro->Pro) differs from the previous stock
             * value, forcing stock to reset color matrix (never stuck B&W!) and re-run
             * 0x0219907C (live XP4 HW 3D LUT ping-pong rebuild). */
            uint32_t prev_base = (uint32_t)__atomic_load_n(PRO_FSIM_LAST_BASE_PTR, __ATOMIC_ACQUIRE);
            uint32_t next_base = (prev_base == 0u) ? 1u : 0u;
            __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, (uint8_t)next_base, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = (next_base == 0u) ? 2u : 3u;
        } else if (item_val > FUJI_FSIM_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            /* Stock Film Simulation selected -> clear Pro override & pass through to stock */
            __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, (uint8_t)(item_val == 0u ? 0u : 1u), __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_FILM_SIM_ACROS || disp_grp == FUJI_DGRP_FILM_SIM_MONO) {
        /* Selecting B&W sub-filter clears any active Pro Look override */
        __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pro_menu_state.pro_film_sim_mode, 0u, __ATOMIC_RELEASE);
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
        if (item_val >= PRO_DR_VAL_BASE && item_val <= PRO_DR_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_dr_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_DR800_EXTENDED], (uint8_t)(item_val - PRO_DR_VAL_BASE + 1u), __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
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
            handled = 1u;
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
            handled = 1u;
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
    } else if (disp_grp == FUJI_DGRP_RAW_BIT) {
        if (item_val >= PRO_RAW_BIT_VAL_BASE && item_val <= PRO_RAW_BIT_VAL_LAST) {
            __atomic_store_n(&g_pro_menu_state.pro_raw_bit_mode, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_raw_rec_mode, 0u, __ATOMIC_RELEASE);
            if (item_val == 0x21u) {
                __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_FAST_COMPACT_RAW], 1u, __ATOMIC_RELEASE);
            } else if (item_val == 0x22u) {
                __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_FAST_COMPACT_RAW], 2u, __ATOMIC_RELEASE);
            } else {
                /* 0x20 = 16-BIT (DGO): mutually exclusive with compact/fast RAW */
                __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_FAST_COMPACT_RAW], 0u, __ATOMIC_RELEASE);
            }
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_RAW_BIT_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            /* Stock 14-BIT / 16-BIT clears Pro RAW bit & compact/fast overrides */
            __atomic_store_n(&g_pro_menu_state.pro_raw_bit_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.pro_raw_rec_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_FAST_COMPACT_RAW], 0u, __ATOMIC_RELEASE);
            pro_menu_dmb_sy();
            handled = 0u;
        }
    } else if (disp_grp == FUJI_DGRP_MOVIE_PIXEL) {
        if (item_val >= PRO_MOV_PIX_VAL_BASE && item_val <= PRO_MOV_PIX_VAL_LAST) {
            /* Open Gate 4K/2.9K 4:3: store tail byte & mirror PRO_MENU_OPEN_GATE_43=1/2,
             * clear High-FPS override, and return 3u so trampoline rewrites r1=1 (stock 4K 16:9)
             * putting camera into 4K (res=8) cleanly even from FHD! */
            __atomic_store_n(PRO_MOV_PIX_MODE_PTR, (uint8_t)item_val, __ATOMIC_RELEASE);
            __atomic_store_n(PRO_MOV_FPS_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_OPEN_GATE_43],
                             (uint8_t)((item_val - PRO_MOV_PIX_VAL_BASE) + 1u), __ATOMIC_RELEASE);
            __atomic_or_fetch(&g_pro_menu_state.dirty_mask[PRO_MENU_OPEN_GATE_43 >> 5],
                              (1u << (PRO_MENU_OPEN_GATE_43 & 31u)), __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
            pro_menu_dmb_sy();
            handled = 3u;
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
            if (pro_format_vid_ee_sync != (uint32_t (*)(void))0) {
                (void)pro_format_vid_ee_sync();
            }
            pro_menu_dmb_sy();
            handled = 1u;
        } else if (item_val > FUJI_MOV_BR_STOCK_VAL_MAX) {
            gfx_pro_guard_record_fault(PRO_GUARD_ERR_BKUP_BLOCKED, item_val, (uint32_t)disp_grp);
            handled = 1u;
        } else {
            /* Stock 400/200/100/50 Mbps selected: clear Pro bitrate override & pass through */
            __atomic_store_n(PRO_VID_BR_MODE_PTR, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_menu_state.values[PRO_MENU_PRO_VID_BITRATE], 0u, __ATOMIC_RELEASE);
            if (pro_format_vid_ee_sync != (uint32_t (*)(void))0) {
                (void)pro_format_vid_ee_sync();
            }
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

    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_MENU);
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
        ".word  0xe92d4ff0\n"
        ".word  0xe28db020\n"
        ".word  0xe24dd09c\n"
        ".word  0xe1a04000\n"
        "ldr    pc, [pc, #-4]\n"
        ".word  0x021697f4\n"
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

__attribute__((naked)) void gfx_pro_tramp_menu_commit(void) {
    __asm__ volatile (
        "push   {r0-r3, r12, lr}\n"
        "uxth   r0, r0\n"
        "bl     gfx_pro_hook_menu_commit\n"
        "cmp    r0, #1\n"
        "beq    1f\n"
        "cmp    r0, #2\n"
        "moveq  r0, #0\n"
        "streq  r0, [sp, #4]\n"
        "cmp    r0, #3\n"
        "moveq  r0, #1\n"
        "streq  r0, [sp, #4]\n"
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

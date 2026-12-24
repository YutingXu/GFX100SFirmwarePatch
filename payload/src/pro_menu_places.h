/* SPDX-License-Identifier: GPL-2.0-only
 * Where each added row stands: the stock row it comes after. Included by pro_native_menus.c, and read by the packer.
 * Rows with the same stock row above them follow each other as in k_pro_order. A row without a line here goes last.
 * The numbers are the item values of the stock lists. The autofocus options have theirs in packer/menu_builder.py. */
#define PLACE_TOP 0xFFFEu       /* before the first stock row */
#define PLACE_END 0xFFFFu
typedef struct { uint16_t menu, after; } ProPlace;

static const ProPlace k_pro_place[] __attribute__((used)) = {
    /* DRIVE, on the button and in the menu */
    { PRO_MENU_LIVE_ND,             0x00Au },   /* MULTI EXPOSURE */
    /* IMAGE QUALITY */
    { PRO_MENU_PRO_JPEG_HDR,        0x066u },   /* IMAGE QUALITY */
    { PRO_MENU_COLOUR_PIPELINE,     0x024u },   /* FILM SIMULATION */
    { PRO_MENU_CUSTOM_3D_LUT,       0x024u },
    { PRO_MENU_ASYNC_CLARITY,       0x039u },   /* CLARITY */
    { PRO_MENU_CUSTOM_RECIPES,      0x08Au },   /* AUTO UPDATE CUSTOM SETTING */
    { PRO_MENU_ADAPTED_LENSES,      0x011u },   /* MOUNT ADAPTOR SETTING */
    /* AF/MF */
    { PRO_MENU_CANON_MF_GUIDE,      0x0ABu },   /* MF ASSIST */
    { PRO_MENU_SNAP_FOCUS,          0x123u },   /* DEPTH-OF-FIELD SCALE */
    /* SHOOTING */
    { PRO_MENU_ES_FAST_PRESHOT,     PLACE_TOP },
    { PRO_MENU_BULB_TIMER,          0x0B8u },   /* INTERVAL TIMER SHOOTING EXPOSURE SMOOTHING */
    { PRO_MENU_PIXEL_SHIFT_SETTLE,  0x126u },   /* FOCUS BKT SETTING */
    { PRO_MENU_FOCUS_STACK,         0x126u },
    { PRO_MENU_DUAL_GAIN_ISO,       0x001u },   /* ISO */
    { PRO_MENU_LIVE_GND,            0x001u },
    { PRO_MENU_IBIS_HORIZON,        0x061u },   /* IS MODE */
    /* MOVIE, AUDIO, TIME CODE */
    { PRO_MENU_ANAMORPHIC_DESQ,     0x1DEu },   /* FIX MOVIE CROP MAGNIFICATION */
    { PRO_MENU_FLOG2_GAMUT,         0x00Du },   /* F-Log/HLG/RAW RECORDING */
    { PRO_MENU_SHUTTER_ANGLE,       0x022u },   /* PHOTOMETRY */
    { PRO_MENU_SYNCHRO_SCAN,        0x022u },
    { PRO_MENU_AUDIO_PRO_DSP,       0x0C5u },   /* LOW CUT FILTER */
    { PRO_MENU_TIMECODE,            0x0CBu },   /* HDMI TIME CODE OUTPUT */
    /* PLAYBACK */
    { PRO_MENU_FAST_RAW_PREV,       0x0EBu },   /* RAW CONVERSION */
    { PRO_MENU_HDR_HEIF,            0x0EBu },
    /* SCREEN SET-UP */
    { PRO_MENU_DISPLAY_PROFILE,     0x13Du },   /* LCD COLOR ADJUSTMENT */
    { PRO_MENU_REAR_LCD_REFRESH,    0x13Du },
    { PRO_MENU_CINEMA_SCOPES,       0x1DDu },   /* F-Log VIEW ASSIST */
    { PRO_MENU_LEVEL_TELEM_HUD,     0x1DDu },
    { PRO_MENU_STABILITY_TARGET,    0x1DDu },
    { PRO_MENU_SURROUND_VIEW,       0x143u },   /* FRAMING GUIDELINE */
    { PRO_MENU_LEICA_KEYSTONE,      0x143u },
    { PRO_MENU_PB_FOCUS_POINT,      0x140u },   /* PLAYBACK MAGNIFICATION */
    { PRO_MENU_DIRECTORS_PIP,       0x148u },   /* DUAL DISPLAY SETTING */
    { PRO_MENU_GLASS_EFFECT,        0x14Fu },   /* INFORMATION CONTRAST ADJ. */
    { PRO_MENU_TOP_LCD_PRO_HUD,     0x1D8u },   /* SUB MONITOR SETTING */
    /* USER SETTING, BUTTON/DIAL, CONNECTION */
    { PRO_MENU_SAFE_PWR_CLEAN,      0x0E6u },   /* SENSOR CLEANING */
    { PRO_MENU_PRO_FN_SHORTCUTS,    0x1F6u },   /* Fn1 BUTTON SETTING */
    { PRO_MENU_USBC_TETHER_UVC,     0x007u },   /* CONNECTION MODE */
#ifdef PRO_USB_DIAGNOSTICS
    { PRO_MENU_USB_DIAG,            0x008u },
#endif
};

/* Row number for a new row in dst, which holds n rows. src has the stock_n stock rows. n + 1 when the stock row is missing. */
static uint32_t place_row(uint32_t menu, const FujiMenuEntry *dst, uint32_t n, const FujiMenuEntry *src, uint32_t stock_n) {
    uint32_t after = PLACE_END, at = 0u;
    for (uint32_t i = 0; i < sizeof(k_pro_place) / sizeof(k_pro_place[0]); i++)
        if (k_pro_place[i].menu == menu) after = k_pro_place[i].after;
    if (after == PLACE_END) return n;
    if (after != PLACE_TOP) {
        while (at < n && dst[at].item_val != after) at++;
        if (at++ == n) return n + 1u;
    }
    for (; at < n; at++) {                      /* past our rows that are already there */
        uint32_t i = 0u;
        while (i < stock_n && src[i].item_val != dst[at].item_val) i++;
        if (i < stock_n) break;
    }
    return at;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Host preview of the same coverage and metrics used by the ARM payload. */
#include <stdio.h>
#include "pro_ui_font_icons.h"

/* This tool draws icons only. */
const u8 font_widths[95];

int main(void) {
    static u32 pixels[PRO_ICON_MAX_W * PRO_ICON_MAX_DIM];
    printf("%u %u %u\n", PRO_UI_ADVANCE, PRO_UI_LINE_STEP, GFX_UI_ASCII_MAX_LEN);
    for (u32 i = 0; i < PRO_ICON_COUNT; ++i) {
        u32 id = i < PRO_ALIAS_COUNT ? PRO_ICON_ID_BASE + i : PRO_Q_FILM + (i - PRO_ALIAS_COUNT);
        u32 w = gfx_pro_hook_icon_width(id), h = gfx_pro_hook_icon_height(id);
        if (!w || w > PRO_ICON_MAX_W || !h || h > PRO_ICON_MAX_DIM ||
            !gfx_pro_raster_icon_abgr(id, pixels, w, h, 255, 255, 255, 255)) return 1;
        printf("0x%x %u %u ", id, w, h);
        for (u32 n = 0; n < w*h; ++n) putchar("0123456789abcdef"[(pixels[n] & 255) / 17]);
        putchar('\n');
    }
    return 0;
}

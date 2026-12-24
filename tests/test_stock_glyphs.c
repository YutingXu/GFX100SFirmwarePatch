/* SPDX-License-Identifier: GPL-2.0-only
 * cc -DPRO_UI_HOST_TEST -Ipayload/src tests/test_stock_glyphs.c payload/src/pro_ui_font_icons.c -o /tmp/test_stock_glyphs
 */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "pro_ui_font_icons.h"

const u8 font_widths[95] = {10, [1 ... 94] = 25};

int main(void) {
    char menu[66] = "REALA ACE";
    u16 ring[66], copy[66], wh[2];
    gfx_pro_ui_host_set_env((uintptr_t)menu, (uintptr_t)(menu+sizeof menu), (uintptr_t)ring, 0, 0);
    /* Our labels keep their code points, the face stock message text uses. */
    assert(gfx_pro_hook_ascii_to_u16(menu, ring+1) == 9);
    assert(ring[1] == 'R' && ring[6] == ' ' && !ring[10]);
    /* Everyone else's ASCII still goes to the fixed face. */
    static const char stock[] = "1/4";
    assert(gfx_pro_hook_ascii_to_u16(stock, copy) == 3 && copy[0] == 0xe131 && copy[1] == 0xe12f);
    assert(!gfx_pro_hook_measure_text(stock, wh));
    u16 x, y;
    assert(gfx_pro_hook_measure_text(menu, wh) && wh[0] == 8*25 + 10 && wh[1] == 48);
    gfx_pro_hook_text_scale(menu, 100, &x, &y);
    assert(x == 100 && y == 100);
    strcpy(menu, "ABCDEFGHIJKLMNOP"); /* 400 units: the limit is not condensed */
    gfx_pro_hook_text_scale(menu, 100, &x, &y);
    assert(x == 100 && y == 100);
    strcpy(menu, "ABCDEFGHIJKLMNOPQRST"); /* 500 units */
    gfx_pro_hook_text_scale(menu, 100, &x, &y);
    assert(x == 80 && y == 100);
    assert(gfx_pro_hook_measure_text(menu, wh) && wh[0] == 400);
    gfx_pro_hook_text_scale(stock, 100, &x, &y);
    assert(x == 100 && y == 100);
    gfx_pro_hook_text_scale(0, 0, &x, &y);
    assert(!x && !y);
    strcpy(menu, "1234\n567");
    assert(gfx_pro_hook_measure_text(menu, wh) && wh[0] == 100 && wh[1] == 96);
    strcpy(menu, "\n\n\n\n\n\n");
    assert(gfx_pro_hook_measure_text(menu, wh) && !wh[0] && wh[1] == 240);
    for (u32 i = 1; i <= 255; ++i) {
        menu[0] = (char)i;
        menu[1] = 0;
        assert(gfx_pro_hook_ascii_to_u16(menu, copy) == 1);
        assert(copy[0] == (i >= 32 && i < 127 ? i : 0xe100 + i));
        ring[1] = i;
        ring[2] = 0x4e2d;
        ring[3] = 0;
        assert(gfx_pro_hook_u16_copy(ring+1, copy) == 2);
        assert(copy[0] == 0xe100 + i && copy[1] == 0x4e2d && !copy[2]);
    }
    memset(menu, 'A', sizeof menu);
    copy[65] = 0xaaaa;
    assert(gfx_pro_hook_ascii_to_u16(menu, copy) == 64);
    assert(!copy[64] && copy[65] == 0xaaaa);
    assert(PRO_ICON_DGO == PRO_ICON_ID_BASE + 15 && PRO_ICON_DGO_ES == PRO_ICON_ID_BASE + 16);
    u32 icon[72*72+1], es[72*72+1];
    const unsigned sizes[] = {36, 58, 72};
    for (unsigned i=0; i<3; ++i) {
        unsigned w = sizes[i];
        icon[w*w] = es[w*w] = 0xabcd;
        assert(gfx_pro_raster_icon_abgr(PRO_ICON_DGO, icon, w, w, 255, 255, 255, 255));
        assert(gfx_pro_raster_icon_abgr(PRO_ICON_DGO_ES, es, w, w, 255, 255, 255, 255));
        assert(icon[w*w] == 0xabcd && es[w*w] == 0xabcd);
        assert(!memcmp(icon, es, w*(w/3)*sizeof(u32)));
        assert(memcmp(icon, es, w*w*sizeof(u32)));
    }
    assert(!gfx_pro_hook_icon_desc(PRO_Q_FILM - 1));
    assert(!gfx_pro_hook_icon_desc(PRO_ICON_ID_MAX + 1));
    assert(!gfx_pro_hook_icon_width(PRO_ICON_ID_MAX + 1));
    static u32 buf[160*128+1];
    u32 checksums[PRO_ICON_COUNT] = {0};
    for (u32 id = PRO_Q_FILM; id <= PRO_ICON_ID_MAX; ++id) {
        const ProIconDesc *desc = gfx_pro_hook_icon_desc(id);
        assert(desc && desc->magic == PRO_ICON_DESC_MAGIC && desc->icon_id == id);
        u32 w = gfx_pro_hook_icon_width(id), h = gfx_pro_hook_icon_height(id);
        assert(w == (id < PRO_FS_SMALL ? 80 : id < PRO_RAIL_PIXEL ? 36 : id < PRO_FPS_SMALL ? 150 :
                     id < PRO_FILM_RAIL ? 66 : id < PRO_FILM_SMALL ? 150 : id < PRO_FILM_TILE || id >= PRO_ICON_TRAILS_2 ? 36 : 80));
        assert(h == (id < PRO_FS_SMALL ? 48 : id < PRO_RAIL_PIXEL ? 36 : id < PRO_FPS_SMALL ? 42 :
                     id < PRO_FILM_RAIL ? 32 : id < PRO_FILM_SMALL ? 42 : id < PRO_FILM_TILE || id >= PRO_ICON_TRAILS_2 ? 36 : 48));
        buf[w*h] = 0xdeadbeef;
        unsigned char req[96] = {0};
        memcpy(req+GFX_OSD_REQ_OFF_DATA_PTR, &desc, sizeof desc);
        req[GFX_OSD_REQ_OFF_FG_R] = 255;
        req[GFX_OSD_REQ_OFF_FG_A] = 160;
        assert(gfx_pro_custom_icon_raster(req, buf) == buf);
        assert(buf[w*h] == 0xdeadbeef);
        u32 hash = 0;
        for (u32 i = 0; i < w*h; ++i) {
            if (buf[i]) assert((buf[i] >> 8) == 0xff0000 && (buf[i] & 255) <= 160);
            hash = hash * 31 + (buf[i] & 255);
        }
        assert(hash);
        for (u32 j = 0; j < id - PRO_Q_FILM; ++j) assert(hash != checksums[j]);
        checksums[id-PRO_Q_FILM] = hash;
#if defined(PRO_GATE_ROWS) || defined(PRO_RATE_75P)
        /* MOVIE SETTING lays size and rate on top of each other: the size left of 55, the rate from 58 on, as stock's. */
        if (id >= PRO_RAIL_PIXEL && id < PRO_FPS_SMALL) for (u32 i = 0; i < w*h; ++i)
            assert(!buf[i] || (id < PRO_RAIL_FPS ? i % w < 55 : i % w >= 58));
#endif
        for (u32 size = 1; size <= 80; size += 3) {
            buf[size*size] = 0xdeadbeef;
            assert(gfx_pro_raster_icon_abgr(id, buf, size, size, 255, 255, 255, 255));
            assert(buf[size*size] == 0xdeadbeef);
        }
    }
    return 0;
}

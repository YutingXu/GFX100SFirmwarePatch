/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_LSRAW_PLAN_H
#define PRO_LSRAW_PLAN_H
#include <stdint.h>

/* Request 91 movie control. The four low bits mirror setup failures
 * observed in 2.13 replay. The upper bits report source geometry.
 * LSRAW_PITCH flags a coded extent past the input pitch. It does not
 * predict rejection or a read past the row. A successful stock still
 * used 11,808 active lanes, 11,808 pitch and 12,288 coded columns.
 * The recorded base was 16-byte aligned. Offsets are relative to it.
 * No address or descriptor here confers ownership of a movie buffer. */
enum {
    LSRAW_WIDTH = 1, LSRAW_ROWS = 2, LSRAW_ALIGN = 4, LSRAW_MODE = 8,
    LSRAW_ACTIVE = 16, LSRAW_PITCH = 32, LSRAW_PHASE = 64
};
typedef struct { uint16_t width, height, x, y; } ProLsrawWindow;

static inline void pro_lsraw_plan(const ProLsrawWindow *window, uint8_t mode,
                                  uint8_t lossy, uint32_t d[8]) {
    uint32_t w = window->width, h = window->height, x = window->x, y = window->y;
    uint32_t blocks = (w+767)/768, coded = blocks*768;
    uint32_t offset = y*8192 + 2*x;
    uint32_t flags = 0;
    if (!w || w%24) flags |= LSRAW_WIDTH;
    if (!h || h%6) flags |= LSRAW_ROWS;
    if (offset&15) flags |= LSRAW_ALIGN;
    if (mode > 2 || lossy > 1) flags |= LSRAW_MODE;
    if (x+w > 3887 || y+h > 2208) flags |= LSRAW_ACTIVE;
    if (x+coded > 4096) flags |= LSRAW_PITCH;
    if ((x|y)&1) flags |= LSRAW_PHASE;
    d[0] = w | (h<<16);
    d[1] = x | (y<<16);
    d[2] = (coded&65535u) | (4096u<<16);
    d[3] = offset;
    d[4] = flags;
    d[5] = (flags & 15) ? (uint32_t)-30 : 0;
    /* Request 91 selected mode 2. Values 0 and 1 are explicit probes of
     * the lower-level setup only. A lossy budget is per block, per side. */
    d[6] = flags & LSRAW_MODE ? 0 :
           mode | (lossy ? ((2304u + mode*384u)<<16) : 0x100u);
    d[7] = blocks | ((h/6)<<16);
}

static inline int pro_lsraw_sites(uint32_t builder, uint32_t driver, uint32_t setup) {
    return builder == 0xebfffd86u && driver == 0xebfcb87cu && setup == 0xebffff89u;
}
#endif

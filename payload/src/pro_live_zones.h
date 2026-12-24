/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_LIVE_ZONES_H
#define PRO_LIVE_ZONES_H
#include <stdint.h>

/* CINEMA SCOPES menu values served by the map. */
enum { PRO_SCOPE_FALSE = 6, PRO_SCOPE_EV = 7 };
enum { PRO_ZONE_MAP_W = 256, PRO_ZONE_MAP_H = 192, PRO_EV_SPAN = 6 };

/* Readable over the HIL link by symbol. Written by the vglib task only. Whole
 * words, so the compiler has no neighbouring bytes to join into one store that
 * is off a word address. */
typedef struct {
    uint32_t frames, sum, builds, mode;
    uint32_t known;                 /* 1: stops could be worked out */
    uint32_t floor, grey, top;      /* picture levels, 0..255 */
    uint32_t curve;                 /* 0 film, 1 F-Log, 2 HLG */
    uint32_t grey_in;               /* sensor level of middle grey, 8192 is full */
    uint32_t ready;                 /* 1: the tables fit `mode` and can be used */
    uint32_t block;                 /* our block in stock's heap, 0 for none */
} ProZoneState;
extern ProZoneState g_pro_zones;

/* All of these are for the vglib task. open: 1 the block is there, 2 it is new and empty, 0 no memory. It never
 * waits. close gives it back. Neither is called once stock leaves Live View, goes to sleep or switches off. */
int      gfx_pro_zones_open(void);
void     gfx_pro_zones_close(void);
/* Brings the tables up to date while more() is true, asked before every short step. 1: they are. */
int      gfx_pro_zones_update(uint32_t mode, int (*more)(void));
/* Colours rows from `row` on while more() is true. Returns the next row to do. */
uint32_t gfx_pro_zones_draw(uint32_t src, uint32_t pitch, uint32_t w, uint32_t h, uint32_t row, int (*more)(void));
uint32_t gfx_pro_zones_map(void);              /* 0 without a block */
uint32_t gfx_pro_zones_rgb(uint32_t level);     /* 0xRRGGBB shown for a picture level */
uint32_t gfx_pro_zones_ev_rgb(int stop);        /* 0xRRGGBB of one EV zone, -6..+6 */
#endif

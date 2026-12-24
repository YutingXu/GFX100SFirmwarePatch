/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ES SHORT LAG: a 25 ms frame in place of a full one before a single photo with the electronic shutter.
 *
 * Read in stock 2.13, replayed with the settings of one camera:
 *   - A photo with ES exposes at the end of one sensor frame and is read out in the next. The first frame is as long
 *     as a readout: 8900 lines, 364.4 ms at 16 bit and 167.1 ms at 14 bit. That wait is the shutter lag of ES.
 *   - Stock can start with a shorter frame. 0x024E305C sets the flag 0x0337A6BC while a single photo is set up, and
 *     0x0250D630 then uses the longer of the exposure and a minimum from the settings 0x3258 to 0x325F. The minimum
 *     is 8900, so nothing is gained. Why it is 8900 is not known.
 *   - At the start of the frame stock clears the flag, writes the full length and sets up the readout by itself.
 * This lowers that minimum to stock's own 25 ms frames, 610 and 1332 lines. Nothing else changes.
 *   - From 1/4000 (value 1200) stock uses other sensor requests, 8 and 28 in place of 9 and 29. There the shutter line
 *     is worked out in another place, and at 1/16000 the sensor gets a full frame whatever the minimum is. Left as stock.
 *   - The aperture: stock orders it on the half press (0x023CD330) and again for the photo if the lens reports another
 *     one (0x024E6828), and waits for the lens. The long frame would also hide an aperture that is still moving, so the
 *     short one is only used when the lens reports the aperture of the photo and no order is running.
 * Not known: that a new length waits for the next frame, and that the sensor gives the same picture. On a camera in 16-bit it
 * took 45 ms instead of 385 ms, two photos each; the check of the pictures is still open.
 */
#ifndef GFX100S_PRO_ES_SHORT_H
#define GFX100S_PRO_ES_SHORT_H
#include <stdint.h>

#define PRO_ES_SEQ_A       0x02AB1318u /* the record of single photos */
#define PRO_ES_STOCK_FIRST 0x024E305Cu /* void(uint32_t on, uint32_t which) */
#define PRO_ES_STOCK_READ  0x024E7C74u /* void(uint32_t) sets up the readout */
#define PRO_ES_STOCK_LAST  0x013312ECu /* a call in the start of every series, 0x024F542C */
#define PRO_ES_STOCK_AV       0x0135D508u /* uint32_t(void) aperture the lens reported */
#define PRO_ES_STOCK_AV_RAW   0x0135D518u /* the same, for apertures stock keeps beyond the limit */
#define PRO_ES_STOCK_AV_LIMIT 0x0132D3A0u /* uint32_t(void) */
#define PRO_ES_AV_MOVING      0x01A3C25Au /* 1 from the order to the lens's answer */
#define PRO_ES_FULL_LINES  8900u
#define PRO_ES_LINES_16    610u        /* entries 1 and 8 of stock's table 0x0283D778, 25.0 ms */
#define PRO_ES_LINES_14    1332u
#define PRO_ES_TV_FIRST    580         /* 1/56, so that both 1/60 (591) and 1/64 (600) are in. 100 per stop */
#define PRO_ES_TV_LAST     1199        /* just under 1/4000 */

extern uint32_t g_pro_es_short;        /* 1 from the set-up of such a photo to its readout */

uint32_t pro_es_short_fits(const uint8_t *seq);
uint32_t pro_es_short_lens(const uint8_t *seq);
void pro_es_short_first(uint32_t on, uint32_t which);        /* 0x024E3EF0 */
void pro_es_short_read(uint32_t step);                       /* 0x024EDB20 */
uint32_t pro_es_short_begin(uint32_t a, uint32_t b);         /* 0x024F5540 */
uint32_t pro_es_short_16(uint32_t lines);                    /* 0x0250D70C, 0x0250D72C */
uint32_t pro_es_short_14(uint32_t lines);                    /* 0x0250D754, 0x0250D774 */
#endif

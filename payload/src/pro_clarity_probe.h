/* SPDX-License-Identifier: GPL-2.0-only
 * What does stock's last Clarity step do to a pixel? Test twins only (--clarity-probe). See pro_clarity_probe.c. */
#ifndef GFX100S_PRO_CLARITY_PROBE_H
#define GFX100S_PRO_CLARITY_PROBE_H
#include <stdint.h>

#define PRO_CLP_MAGIC 0x32594C43u   /* "CLY2" */
#define PRO_CLP_ARM 0x4F474C43u     /* "CLGO", written by the Mac */
enum { PRO_CLP_LINE = 0x6000, PRO_CLP_LINES = 9216, PRO_CLP_PIECES = 32, PRO_CLP_WORDS = 256 };
enum { PRO_CLP_IDLE, PRO_CLP_DONE, PRO_CLP_SIZE, PRO_CLP_MAP, PRO_CLP_PLACE = 5, PRO_CLP_RUNNING };

typedef struct { uint16_t line, word; } ProClpPiece;    /* where to read, chosen by the Mac */
typedef struct {
    uint32_t magic, bytes, arm, state, photos, us, clarity;
    uint32_t pa[8], size[3];                            /* photo, blur, result, table. stride, width, lines */
    uint32_t sp, us_before, us_after;                   /* our stack pointer. Our own time around stock's step */
    uint8_t table[256];
    ProClpPiece piece[PRO_CLP_PIECES];
    uint32_t out[PRO_CLP_PIECES][3][PRO_CLP_WORDS];     /* photo, blur, result at each piece */
} ProClarityProbe;
extern ProClarityProbe g_pro_clarity_probe;
#endif

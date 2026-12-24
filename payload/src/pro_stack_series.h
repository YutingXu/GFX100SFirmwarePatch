/* SPDX-License-Identifier: GPL-2.0-only
 * LIVE ND, STAR TRAILS, FOCUS STACK and the two-shot merge from saved RAFs.
 * The owner opens the first photo of a series in Playback and starts RAW CONVERSION.
 * Before stock's first step, the plane that stock has loaded gets the merged picture.
 * Stock then develops and saves it like any other conversion. */
#ifndef PRO_STACK_SERIES_H
#define PRO_STACK_SERIES_H
#include <stdint.h>
#include "pro_stack_merge.h"

/* Groups of their own: series_hdr (MERGE) and series_focus (FOCUS STACK). Without them the mode cannot be chosen. */
#ifndef PRO_SERIES_ND
#define PRO_SERIES_ND 0
#endif
#ifndef PRO_SERIES_TRAILS
#define PRO_SERIES_TRAILS 0
#endif
#ifndef PRO_SERIES_HDR
#define PRO_SERIES_HDR 0
#endif
#ifndef PRO_SERIES_FOCUS
#define PRO_SERIES_FOCUS 0
#endif

/* The numbers of enum ProMfMode, so the menu needs one table only. */
enum { PRO_SER_OFF = 0, PRO_SER_ND = 1, PRO_SER_PAIR = 2, PRO_SER_TRAILS = 4, PRO_SER_FOCUS = 5 };
#define PRO_SER_OFFERED(mode) (((mode) != PRO_SER_ND || PRO_SERIES_ND) && ((mode) != PRO_SER_TRAILS || PRO_SERIES_TRAILS) && \
                               ((mode) != PRO_SER_PAIR || PRO_SERIES_HDR) && ((mode) != PRO_SER_FOCUS || PRO_SERIES_FOCUS))
enum { PRO_SER_MOST = 4 };              /* option 1 .. 4: 2, 4, 8, 16 photos. More when the card speed is known */

uint32_t pro_ser_select(uint32_t mode, uint32_t option);   /* 0: not possible */
uint32_t pro_ser_mode(void);
uint32_t pro_ser_option(uint32_t mode);
/* Why the last conversion was not merged, 0 for no reason to say anything. The photo was then
 * converted as usual, unless its RAW has changed already. Set before stock's first step, cleared when the next conversion starts. */
enum { PRO_SER_SAY_PACKED = 1, PRO_SER_SAY_NO_MATCH, PRO_SER_SAY_MISSING, PRO_SER_SAY_CARD, PRO_SER_SAY_BUSY,
       PRO_SER_SAY_MEMORY, PRO_SER_SAY_NO_PAIR, PRO_SER_SAY_NO_FOCUS,
       PRO_SER_SAY_RESTART,             /* the card gave no answer: no merge before a restart */
       PRO_SER_SAY_LIGHT };             /* MERGE: one photo cannot be matched to the other, PRO_STK_RATIO */
uint32_t pro_ser_notice(void);
/* In place of stock's call at 0x02306E44. 3: stock reports an error and saves nothing. */
uint32_t pro_ser_step(uint32_t *task, uint32_t second);

/* The last conversion with a mode on, or of a RAW that a merge has changed. Read it only between equal, even sequence numbers. */
typedef struct {
    uint32_t sequence, mode, count;
    uint32_t result;                    /* enum StkResult, or one of these */
    int32_t code;                       /* the mode's own reason, see pro_stk_modes.h */
    uint32_t touched, reads, frame;     /* frame: the last file asked for */
    uint32_t start, stop;               /* 10 ms steps */
    uint32_t longest;                   /* longest wait for one card answer, 10 ms steps */
    uint32_t kbytes;                    /* read from the card */
    uint32_t unseen;                    /* longest time between two looks at the keys, 10 ms steps */
} ProSerTrace;
enum { PRO_SER_AGAIN = 32,              /* the plane already holds this merge */
       PRO_SER_BUSY, PRO_SER_NAME, PRO_SER_SHAPE,
       PRO_SER_CHANGED };               /* the plane holds a merge that was not finished, or another one */
extern ProSerTrace g_pro_ser_trace;

#ifdef PRO_CAPTURE_MERGE
/* The same merge during a capture, for pro_capture.c. first: name of the first photo. swap: for a pair, the second one first.
 * plane: a RAW place that gets the first photo and then the result, on the scale of the files. */
uint32_t pro_ser_capture(const char *first, uint32_t chosen, uint32_t swap, uint16_t *plane, void *work, uint32_t bytes,
                         StkInfo *info, uint32_t *code);
void pro_ser_watch(void);               /* from now on: */
uint32_t pro_ser_leaving(void);         /* 1 when a key was pressed, or the camera leaves the shooting view. Stays 1 */
uint32_t pro_ser_reason(uint32_t result, uint32_t mode, int32_t code);      /* PRO_SER_SAY_ */
#endif
#endif

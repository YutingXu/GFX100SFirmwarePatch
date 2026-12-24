/* SPDX-License-Identifier: GPL-2.0-only
 * FOCUS STACK and the two-shot exposure merge for pro_stack_merge.h. */
#ifndef PRO_STK_MODES_H
#define PRO_STK_MODES_H
#include "pro_stack_merge.h"

extern const StkMode pro_stk_pair, pro_stk_focus;

/* Why a mode gave up. It has written nothing to the opened photo then. */
enum { PRO_STK_BAD_INPUT = -1,           /* size, depth or black level not as expected */
       PRO_STK_NO_TAGS = -2,             /* exposure missing in a file */
       PRO_STK_NOT_DARKEST = -3,         /* open the darker photo instead */
       PRO_STK_NO_PAIR = -4,             /* no second shot between 0.2 and 4 EV brighter */
       PRO_STK_RATIO = -5,               /* picture and tags disagree on the exposure, or too much moved */
       PRO_STK_NO_FOCUS = -6 };          /* nowhere is one frame clearly sharper */

/* Every ctx starts with this. */
typedef struct {
    int32_t code;                        /* 0, or why the mode gave up */
    uint32_t used;                       /* pair: the frame merged with frame 0. focus: frames that got a cell */
    uint32_t cells, moved;               /* pair: cells merged, cells kept from frame 0 alone */
    uint32_t clear;                      /* focus: cells with a clear sharpest frame */
    uint32_t nominal_q12, gain_q12;      /* pair: exposure ratio by the tags, and as measured */
    uint32_t noise_q8[2];                /* pair: noise against the first guess, 256 = as guessed */
    int32_t breath_q4, drift_q4;         /* focus: growth at the left and right picture edge and sideways drift
                                          * from first to last frame, 1/16 pixel. Told, not corrected */
    uint32_t steps;                      /* focus: frame steps in which both could be measured */
} StkReport;

static inline int32_t pro_stk_refuse(void *ctx, int32_t code) { ((StkReport *)ctx)->code = code; return code; }

/* log2 in Q8 with a straight line between powers of two. 0 for 0. */
static inline uint32_t pro_stk_log2_q8(uint64_t v) {
    uint32_t hi = (uint32_t)(v >> 32), e = 0, x = (uint32_t)v;
    if (!v) return 0;
    if (hi) { e = 32u - (uint32_t)__builtin_clz(hi); x = (uint32_t)(v >> e); }
    uint32_t top = 31u - (uint32_t)__builtin_clz(x);
    return ((e + top) << 8) + (top >= 8u ? x >> (top - 8u) & 255u : x << (8u - top) & 255u);
}
#endif

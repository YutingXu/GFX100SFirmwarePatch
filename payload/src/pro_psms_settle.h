/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S Pro — PIXEL SHIFT WAIT
 *
 * Read in stock 2.13:
 *   - When the stabiliser reports a finished Pixel Shift move (event 0x15BE),
 *     0x024E6BC4 or 0x024F0810 calls 0x024F4654. That reads key 0x22CC3 (10 ms
 *     units), starts a timer through 0x0132A248 and returns. No task waits.
 *   - That timer REPEATS until its callback cancels it (0x01296FE4 puts it back
 *     in the list before the callback runs). The callbacks at 0x024E6BEC and
 *     0x024F0838 run in the stock "timer" task. They call 0x024F46A0 (set flag
 *     0x80 at +0x3E3, cancel, clear the handle at +0x404), then 0x024F50FC.
 *   - 0x024F50FC starts the next frame only when all flags at +0x3E3 are there.
 *     It has no time limit. The user's own Pixel Shift interval is one of them.
 *   - The six bytes at 0x01C66B48 are the sensor position: X and Y as signed
 *     12-bit numbers and a rotation byte (0x02381C84). They are not a gyro. The
 *     refresh interval is a camera setting of at most 255 ms (0x012360D8).
 *
 * So GYRO never sleeps. It lets the stock timer fire every 50 ms and only passes
 * the call at 0x024E6C00 / 0x024F084C on to stock when the sensor is steady or
 * the limit is reached. Until then the settled flag stays clear.
 */

#ifndef GFX100S_PRO_PSMS_SETTLE_H
#define GFX100S_PRO_PSMS_SETTLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PRO_PSMS_HOOK_SETTLE_EEP_CALL  0x024F466Cu /* bl 0x0129D568 inside 0x024F4654 */
#define PRO_PSMS_HOOK_SETTLE_EXP_ORIG  0xEBB6A3BDu
#define PRO_PSMS_STOCK_EEP_GET_U8      0x0129D568u
#define PRO_PSMS_STOCK_SETTLED         0x024F46A0u /* flag, cancel, clear handle */
#define PRO_PSMS_STOCK_TIMER_CANCEL    0x0132A2F8u
#define PRO_PSMS_STOCK_SEQ_INIT        0x024F542Cu
#define PRO_PSMS_STOCK_LOCK            0x01328EE4u /* stock takes lock 0x33 around the flags */
#define PRO_PSMS_STOCK_UNLOCK          0x01328F1Cu
#define PRO_PSMS_STOCK_FLAGS_LOCK      0x33u
#define PRO_PSMS_STOCK_SEQ_A           0x02AB1318u
#define PRO_PSMS_STOCK_SEQ_B           0x02AB1920u
#define PRO_PSMS_STOCK_POSITION        0x01C66B48u /* X, Y, rotation */
#define PRO_PSMS_EEP_SETTLE_KEY        0x00022CC3u

/* Offsets in a stock shot sequence */
#define PRO_PSMS_SEQ_DRIVE    0x10Du /* 0x12 is Pixel Shift */
#define PRO_PSMS_SEQ_FRAMES   0x214u /* frames started, 0 when a sequence starts */
#define PRO_PSMS_SEQ_TIME     0x2BCu /* time of the first frame of the sequence */
#define PRO_PSMS_SEQ_FLAGS    0x3E3u
#define PRO_PSMS_SEQ_TIMER    0x404u
#define PRO_PSMS_DRIVE_SHIFT  0x12u
#define PRO_PSMS_FLAG_SETTLED 0x80u

#define PRO_PSMS_MAX_TICKS_10MS   250u /* Cap extensions only. Stock can hold 255. */
#define PRO_PSMS_STEP_TICKS       5u   /* 50 ms between looks */
#define PRO_PSMS_STEADY_MAX_TICKS 150u /* at most 1.5 s in all, stock's part included */
#define PRO_PSMS_QUIET_STEPS      6u   /* 300 ms without a jump, longer than one refresh */
#define PRO_PSMS_STEADY_THRESH    4u   /* |dX| + |dY| + |dR|. A guess until measured. */

typedef enum {
    PRO_PSMS_SETTLE_AUTO       = 0u, /* Follow the menu */
    PRO_PSMS_SETTLE_STOCK      = 1u,
    PRO_PSMS_SETTLE_DAMP_150MS = 2u,
    PRO_PSMS_SETTLE_DAMP_300MS = 3u,
    PRO_PSMS_SETTLE_DAMP_500MS = 4u,
    PRO_PSMS_SETTLE_STEADY     = 5u  /* +150 ms, then until steady, up to 1.5 s */
} ProPsmsSettleMode;

typedef enum {
    PRO_PSMS_RELEASE = 0u, /* let stock finish the wait */
    PRO_PSMS_HOLD    = 1u, /* leave the timer running */
    PRO_PSMS_DROP    = 2u  /* another sequence has started: stop the timer only */
} ProPsmsVerdict;

typedef struct {
    uint32_t magic;          /* 0x50534D53 'PSMS' once touched */
    uint32_t override_mode;  /* ProPsmsSettleMode. AUTO follows the menu. */
    /* The wait now running. Written before stock starts its timer. */
    uint32_t wait_on;
    uint32_t wait_min, wait_max, wait_fires, wait_last_jump;
    uint32_t seq_time, seq_frames;
    uint32_t used;           /* a GYRO wait began since the last sequence start */
    int32_t  pos[3];
    /* Counters */
    uint32_t hook_calls;
    uint32_t stock_ticks_last;
    uint32_t final_ticks_last;
    uint32_t active_mode_last;
    uint32_t steady_hits;
    uint32_t steady_unmoved; /* of those, no change at all was seen */
    uint32_t timeouts;
    uint32_t drops;
    uint32_t last_fires;     /* length of the last wait in 50 ms steps */
    uint32_t last_delta, peak_delta;
} ProPsmsSettleState;

typedef struct {
    uint32_t (*eeprom_get_u8)(uint32_t eep_id, void *ctx);
    void     (*read_position)(int16_t raw[3], void *ctx);
    uint32_t (*get_menu_settle)(void *ctx);
    void     (*stop_leftover)(void *ctx); /* cancel a timer an earlier wait left */
    void     *ctx;
} ProPsmsSettleOps;

/* What the timer callback sees in the stock sequence */
typedef struct {
    uint32_t drive, flags, frames, time;
} ProPsmsSequence;

extern ProPsmsSettleState g_pro_psms_settle_state;

/* Timer length in 10 ms units for the settle key. */
uint32_t gfx_pro_psms_settle_eval(uint32_t eep_id, ProPsmsSettleState *st,
                                  const ProPsmsSettleOps *ops);

/* One firing of the timer. */
ProPsmsVerdict gfx_pro_psms_settle_fire(ProPsmsSettleState *st, const ProPsmsSettleOps *ops,
                                        const ProPsmsSequence *seq);

/* A new sequence begins. Returns 1 if the settled flag may be an old one. */
uint32_t gfx_pro_psms_settle_begin(ProPsmsSettleState *st, const ProPsmsSettleOps *ops);

uint32_t gfx_pro_psms_settle_eep_hook(uint32_t eep_id); /* 0x024F466C */
void gfx_pro_psms_settled_hook(uint8_t *seq);           /* 0x024E6C00, 0x024F084C */
void gfx_pro_psms_begin_hook(uint8_t *seq);             /* 0x024E6A18, 0x024F06F4 */

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_PSMS_SETTLE_H */

/* SPDX-License-Identifier: GPL-2.0-only */
/* Shutter-button features on GFX100S 2.13: snap focus, held bulb, release
 * when level, stock pre-shoot and the 12-bit still request.
 *
 * Everything here runs after the owner presses the shutter button and goes
 * through a stock request. With every row OFF no event is changed. */
#ifndef PRO_SHOOT_GATE_H
#define PRO_SHOOT_GATE_H
#include <stdint.h>

enum { SG_S1 = 7u, SG_S2 = 8u, SG_REL = 0x800u, SG_MOD = 0xC00u };
/* Private UI events. Ids above 0x6000 carry no modifier bits and are turned
 * into event 0 before stock code sees them. */
enum { SG_EV_TIMER = 0xAFF0u, SG_EV_KEY = 0xAFF1u, SG_EV_DONE = 0x8029u };
enum { SG_T_HOLD = 1u, SG_T_BULB = 2u, SG_T_CHECK = 3u, SG_T_LEVEL = 4u,
#ifdef PRO_CAPTURE_MERGE
       SG_T_SERIES = 5u,
#endif
       SG_TIMERS };
enum { SG_K_LEVEL = 0x10000u, SG_K_FINAL = 0x20000u, SG_K_AUTO = 0x40000u /* with a ticket in bits 24 to 31 */,
       SG_K_BACK = 0x80000u /* the owner's own press, on its way back to stock */ };
#define SG_SNAP_ID 0x02077EA1u
#define SG_FAR 0xFFFFu

typedef struct {
    uint8_t phase;   /* 0 idle, 1 lens moving, 2 waiting for level */
    uint8_t queued;  /* keys held back, oldest first */
    uint8_t replay;  /* own key events still in the stock queue */
    uint8_t bulb;    /* 0 off, 1 button down, 2 released and held by us */
    uint8_t rel;     /* releases held back: bit 0 S1, bit 1 S2 */
    uint8_t pre;     /* last pre-shoot state asked for, plus one */
    uint8_t ticks;
    uint8_t gen[SG_TIMERS];
    uint32_t key[8];
    uint32_t timer[SG_TIMERS];
    volatile uint32_t bulb_ms, bulb_from; /* for the display only: length and start of the running bulb timer */
#ifdef PRO_CAPTURE_MERGE
    uint8_t series;         /* 0 off, 1 pressed, 2 being taken, 3 the last photo is in work */
    uint8_t held;           /* 1: stock has S1 and gets its release from us */
    uint8_t frame, frames;  /* presses so far, and in all */
    uint8_t eat;            /* keys that are down for the owner and up for stock: bit 0 S1, bit 1 S2 */
    uint8_t mute;           /* a press has ended a series: no key goes to stock until S1 is let go */
    uint8_t due;            /* our full press is in the queue, and only the one with this ticket counts */
    uint8_t ticket;
    uint8_t down;           /* stock has S2 from us or for us */
    uint8_t off;            /* a power, Playback or card event: no series starts before S1 is let go */
    uint32_t polls;
#endif
} ShootGate;
extern ShootGate g_shoot_gate;

/* Distance (cm) to focus pulse with the stock lens table: 101 ascending
 * distances, descending pulses. Clamped to the ends. Returns 0 if invalid. */
uint32_t pro_shoot_pulse(const uint16_t *dist, const int16_t *pulse,
                         uint32_t cm, int32_t *out);
/* Hyperfocal distance from the stock depth-of-field limits. 0 if unknown. */
uint32_t pro_shoot_hyperfocal(uint32_t a, uint32_t b);
uint32_t pro_shoot_bulb_ms(uint32_t ext_row, uint32_t bulb_row);
/* Seconds to show: what is left of ms after ticks of 10 ms, rounded up. */
uint32_t pro_shoot_bulb_left(uint32_t ms, uint32_t ticks);
uint32_t pro_shoot_off_level(int32_t roll); /* 0.1 degree, any orientation */

void gfx_pro_shoot_gate(volatile uint32_t *ev);
void gfx_pro_shoot_ui_event(void);
void gfx_pro_shoot_preshoot_set(uint32_t value);
uint32_t gfx_pro_shoot_request(uint32_t request, uint32_t special, uint8_t *flag);
void gfx_pro_tramp_shoot_request(void);
#endif

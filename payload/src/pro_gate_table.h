/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX_PRO_GATE_TABLE_H
#define GFX_PRO_GATE_TABLE_H
#include <stdint.h>

/* The group gate_rows opens 2880 x 2160 and 3840 x 2880, rate_75p opens Full HD 75p. Without them the rows are hidden, no
 * table loads for them, and a value left in memory counts as stock's own size and rate. 2880 x 2160 clips still play. */
#ifdef PRO_GATE_ROWS
#define PRO_GATE_43_CLOSED 0
#else
#define PRO_GATE_43_CLOSED 1
#endif
#if PRO_GATE_43_CLOSED
#undef PRO_OPEN_GATE
#undef PRO_OPEN_GATE_FULL
#endif
#ifndef PRO_RATE_75P
#undef PRO_FHD75
#endif

/* Movie rows that replace stock table words while they are selected and standby
 * is open: 2880 x 2160 at 23.98 to 29.97p, 3840 x 2880 at 23.98 and 24p, and
 * 1920 x 1080 at 75p. The words are stock at all other times. */
enum { PRO_GATE_TABLE_STOCK, PRO_GATE_TABLE_43, PRO_GATE_TABLE_HFR75, PRO_GATE_TABLE_FULL, PRO_GATE_TABLE_SETS,
       PRO_GATE_TABLE_MIXED = 255 };
enum { PRO_GATE_UI_BLOCK = 0x01c97eb8, PRO_GATE_BLOCK = 0x02d64ec0 };

/* Frame rate of a stock settings block, as the item value of the rate list: 0 to 5 are 23.98, 24, 25, 29.97,
 * 50 and 59.94p. Both blocks hold that value + 1 (stored at 0x0115C0A0). 0 and anything above 6 is no rate:
 * 0xFF, larger than any item. */
static inline uint32_t pro_movie_rate(const volatile uint8_t *block) {
    uint32_t rate = block[0x6e] - 1u;
    return rate < 6u ? rate : 0xFFu;
}
/* Last rate item each 4:3 size is offered at. The menu closes the later ones, and no table loads for them. */
enum { PRO_GATE_43_LAST = 3, PRO_GATE_FULL_LAST = 1 };

/* Read over USB. forced: restarts asked for. refused: record starts refused.
 * last: loaded | wanted << 8 of the latest refusal. */
typedef struct {
    uint32_t version, loads, restores, failures, forced, refused, last;
} ProGateTable;
extern ProGateTable g_pro_gate_table;

uint32_t pro_gate_selected(const uint8_t *block);
uint32_t pro_gate_for_pool(uint32_t mode);
uint32_t pro_gate_table_loaded(void);
uint32_t pro_gate_table_set(uint32_t on);
uint32_t pro_gate_pools_closed(uint32_t mode);
uint32_t pro_gate_params(const uint8_t *before, const uint8_t *after, uint32_t id, void *work);
uint32_t pro_gate_rule(const uint8_t *before, const uint8_t *after);
uint32_t pro_gate_rec_start(void);
uint32_t pro_gate_rec_send(const void *request);
#endif

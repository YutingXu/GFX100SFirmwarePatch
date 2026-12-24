/* SPDX-License-Identifier: GPL-2.0-only
 * Files the user picks in the menu: a LUT, a log curve, a recipe, a lens profile. The menu never waits for the card.
 *
 * The UI task leaves a request and goes on. Stock's load-test task (146, priority 13, stack 3072) does the
 * reading. Stock creates it at every start and never gives it work, and every camera task runs before it.
 * The row says LOADING and the old choice stays. A finished file only sets a mark. No task is called and no event is
 * sent: the UI task sees the mark the next time stock asks it for a menu value, which stock does after every key and
 * when the menu closes, and repeats the choice, this time with the file in memory. While a list is open that BACK
 * can still cancel, it waits. So a new file never replaces the old one before the list has been left. */
#ifndef PRO_CARD_LOAD_H
#define PRO_CARD_LOAD_H
#include <stdint.h>

enum { PRO_CARD_LUT, PRO_CARD_RECIPE, PRO_CARD_LENS, PRO_CARD_LOG, PRO_CARD_KINDS };
enum { PRO_CARD_TEXT = 512 };

/* What a row says. The numbers are PRO_REFUSED + n in pro_native_menus.c. */
enum { PRO_CARD_NONE, PRO_CARD_NO_CARD, PRO_CARD_NO_FILE, PRO_CARD_BAD_SIZE, PRO_CARD_BAD_FILE,
       PRO_CARD_CUT_OFF, PRO_CARD_IO_ERROR, PRO_CARD_BUSY, PRO_CARD_LOADING };

/* All of these run in the UI task only. */
/* 1: the file is here, use it now. 0: it is being read, keep the old choice. `path` has no drive, and no path
 * means the LUT or the .flog file. group and value are the menu choice to repeat. */
uint32_t pro_card_use(uint32_t kind, uint32_t group, uint32_t value, const char *path);
const char *pro_card_text(uint32_t kind, uint32_t *len);
void pro_card_bad(uint32_t kind);       /* the text makes no sense */
void pro_card_drop(uint32_t kind);      /* the user picked something else */
void pro_card_asked(uint32_t *number);  /* one number for each kind: what is on its way now */
void pro_card_back(const uint32_t *number); /* BACK: as it was then */
uint32_t pro_card_applying(void);       /* not 0 while a finished file repeats its choice */
uint32_t pro_card_recent(uint32_t kind); /* the file was chosen a moment ago: the row may still name what was wrong */
uint32_t pro_card_row(uint32_t kind);   /* PRO_CARD_NONE to PRO_CARD_LOADING */
uint32_t pro_card_due(void);            /* not 0: ask pro_card_apply */
void pro_card_apply(uint32_t menu_closed);

/* Replaces the receive call of the load-test task at 0x012E4330. */
uint32_t gfx_pro_card_receive(uint32_t queue, void *msg, uint32_t wait);
#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_BANK_LOOK_H
#define PRO_BANK_LOOK_H
#include <stdint.h>
/* After a choice in a menu: the film shown now belongs to this position. chosen = a film of ours was picked. */
void pro_bank_store(uint32_t chosen);
#define PRO_BANK_COPY 17u
void pro_bank_copy(uint8_t *v, uint32_t set);
/* A 3D LUT or a log curve went on or off. */
void pro_bank_rest(void);
/* COLOUR PIPELINE: NATURAL or NATURAL REPRO on (its film number), or 0 to go back to the film before it. */
void pro_bank_pipeline(uint32_t film);
/* 1 = the stock film under our film is ours to name here, not the one stored in the position. */
uint32_t pro_bank_based(void);
#endif

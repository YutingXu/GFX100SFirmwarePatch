/* SPDX-License-Identifier: GPL-2.0-only
 * Row loops of the multi-frame modes. n counts samples, a multiple of 16.
 * Rows start on a word. Results equal the plain loops they replace. */
#ifndef PRO_MF_FAST_H
#define PRO_MF_FAST_H
#include <stdint.h>

/* v > ob ? ob + ((v - ob) * gain_q15 + 16384 >> 15) : v. gain_q15 is below 32768, ob at most 32767. */
void pro_mf_gnd_row(uint32_t *raw, uint32_t n, uint32_t ob, uint32_t gain_q15);
#endif

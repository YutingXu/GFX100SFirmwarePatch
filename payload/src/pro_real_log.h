/* SPDX-License-Identifier: GPL-2.0-only
 * The log profiles in place of the camera's own F-Log.
 *
 * With F-LOG on, stock builds every setting of the picture for F-Log: exposure, D-range, noise, matrix and tone
 * curve. Right after stock has built the last two, the chosen profile replaces them. Nothing else changes, so the
 * range is F-Log's. With F-LOG off a profile does nothing and its row says NO F-LOG. */
#ifndef PRO_REAL_LOG_H
#define PRO_REAL_LOG_H
#include <stdint.h>
#include "pro_cinema_log_luts.h"

enum { PRO_LOG_MENU_HLG = 4, PRO_LOG_MENU_USER = 7 };       /* values of the row OPENLOG / HLG */
/* Every profile but HLG needs F-LOG. HLG stays a table on a film picture. */
static inline uint32_t pro_real_log_value(uint32_t menu_val) { return menu_val && menu_val != PRO_LOG_MENU_HLG; }

/* The curve of a .flog file: a formula, defined and rising over the whole range, with the black and grey that it states. */
uint32_t pro_real_log_fits(const ProSdLogProfile *file);

/* Stock's points of one colour and their ten section sizes: can they be F-Log's? */
uint32_t pro_real_log_takes(const uint16_t *flog, const uint8_t *size);
/* 31 rising points of 14 bits for one colour, from stock's F-Log points. `use` is a ProCinemaLogProfile or the address
 * of a ProSdLogProfile. */
void pro_real_log_points(uintptr_t use, const uint16_t *flog, const uint8_t *size, uint16_t *out);
extern const uint8_t k_pro_real_log_size[10];               /* the section sizes that go with them */
/* F-Log's matrix, then the profile's own. Rows add up to 1024. */
void pro_real_log_matrix(const int16_t own[9], int16_t m[9]);

/* The profile for the picture stock sets up now, or 0. In a clip the one of the last picture before it. */
uintptr_t pro_real_log_now(const uint8_t *cfg);
/* After stock's builders of the matrix 0x0219A7C4 and of the tone curve 0x0219B05C. Each gets stock's own block of the
 * other too, so that they always decide alike. */
void pro_real_log_ccm(uintptr_t use, uint8_t *ccm, const uint8_t *tone);
void pro_real_log_tone(uintptr_t use, const uint8_t *ccm, uint8_t *tone);
/* The 14-bit level of 18 percent grey in an F-Log picture: F-Log's, or the profile's. */
uint32_t pro_real_log_grey(void);
#endif

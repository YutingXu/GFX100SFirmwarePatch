/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PRO_EYE_RETRY_H
#define PRO_EYE_RETRY_H
#include <stdint.h>

int gfx_eye_search_candidate(uint16_t *point, const uint8_t *image, uint32_t width,
                             uint32_t height, uint32_t radius, const uint16_t *params,
                             uint32_t roll, uint32_t eye);
int gfx_eye_pair_retry(const uint8_t *face, const uint8_t *image,
                       uint32_t width, uint32_t height, uint16_t *points);
#endif

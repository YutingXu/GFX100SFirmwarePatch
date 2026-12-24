/* SPDX-License-Identifier: GPL-2.0-only */
/* SHUTTER ANGLE and SYNCHRO SCAN for movies.
 *
 * Stock turns a shutter value (1/100 stop, 0 = 1 s) into eighths of a sensor
 * line at 0x0250BE0C and then limits it to the frame. This hook sits on the
 * movie call of that function (0x02502694) and returns an exact time instead.
 * Everything after it, including the frame limit, is stock.
 *
 * Exposure mode M: the row replaces the shutter dial. Other modes: the row only
 * locks a shutter that is within 1/3 stop of it, so auto exposure stays right. */
#include <stdint.h>
#include "pro_native_menus.h"

#define UI ((const volatile uint8_t *)(uintptr_t)0x01c97eb8u) /* +0 44 = movie, +1 exposure mode, 3 = M */

typedef uint64_t (*ToLines)(uint32_t clock, uint32_t request, uint32_t scale, int32_t tv,
                            uint32_t extra, const uint32_t *frame);

static const uint16_t k_angle_deg10[8] = { 0, 450, 900, 1440, 1728, 1800, 2700, 3600 };
static const uint16_t k_scan_hz100[6]  = { 0, 5000, 6000, 10000, 12000, 5994 };

uint64_t pro_movie_shutter(uint32_t clock, uint32_t request, uint32_t scale, int32_t tv,
                           uint32_t extra, const uint32_t *frame) {
    ToLines stock = (ToLines)(uintptr_t)0x0250be0cu;
    uint64_t asked = stock(clock, request, scale, tv, extra, frame);
    uint32_t angle = gfx_pro_native_menus_get_val(PRO_MENU_SHUTTER_ANGLE);
    uint32_t scan = gfx_pro_native_menus_get_val(PRO_MENU_SYNCHRO_SCAN);
    if ((!angle && !scan) || UI[0] != 44u || scale != 8u || !frame) return asked;
    uint32_t lines = frame[1], want;
    if (lines < 256u || lines > 16384u || asked >> 32 || asked == 0u) return asked;
    if (scan) {
        if (scan > 5u) return asked;
        uint64_t second = stock(clock, request, scale, 0, extra, frame);
        /* 20,000 to 200,000 lines a second covers every movie mode. */
        if (second < 160000u || second > 1600000u) return asked;
        want = (uint32_t)second * 100u / k_scan_hz100[scan];
        /* Longer than the frame: 1/50 becomes 1/100, still whole lamp cycles. */
        while (want > lines * 8u + lines / 12u) want /= 2u;
    } else {
        if (angle > 7u) return asked;
        want = lines * k_angle_deg10[angle] / 450u;
    }
    if (UI[1] != 3u && ((uint64_t)want * 100u > asked * 126u || asked * 100u > (uint64_t)want * 126u)) return asked;
    return want;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Missing-eye recovery inspired by xlxsui/gfx100s-firmware.
 * GFX100S 2.13 passes both seeds in the output buffer at the frontal pair
 * call site. Save them before stock overwrites them. No task-global history.
 */
#include "pro_eye_retry.h"
#include "pro_mem_guard.h"
#include "pro_af_options.h"

#ifdef GFX_HOST_BUILD
extern int stock_pair(const uint8_t *, const uint8_t *, uint32_t, uint32_t, uint16_t *);
extern volatile uint8_t eye_cancel;
#else
#define stock_pair ((int (*)(const uint8_t *, const uint8_t *, uint32_t, uint32_t, uint16_t *))0x025A7A4Cu)
#define eye_cancel (*(volatile uint8_t *)0x03ADB9C0u)
#endif

static int valid_point(const uint16_t *p, uint32_t width, uint32_t height) {
    return (p[0] || p[1]) && p[0] < width && p[1] < height;
}

static int search_pair(const uint8_t *face, const uint8_t *image,
                       uint32_t width, uint32_t height, uint16_t *points) {
    if (!points || !face || !image) return 0;
    const uint16_t seeds[4] = {points[0], points[1], points[2], points[3]};
    int status = stock_pair(face, image, width, height, points);
    if (status != 1 || eye_cancel || width > 16384 || height > 16384) return status;

    /* One confirmed partner is required. No additional work for two misses. */
    unsigned missing = (points[0] || points[1]) ? 2 : 0;
    const uint16_t *partner = points + (2 - missing);
    if (points[missing] || points[missing + 1] || !valid_point(partner, width, height) ||
        !valid_point(seeds, width, height) || !valid_point(seeds + 2, width, height))
        return status;

    uint32_t span = face[12] | ((uint32_t)face[13] << 8);
    unsigned orientation = face[19];
    if (span < 16 || span > width || orientation >= 12) return status;

    /* Use a wider field around the original seed. The 2.13 roll table has
     * twelve 30-degree bins. Retain the primary status even on retry failure. */
    static const uint16_t window[] = {160, 40, 40, 40, 40};
    uint16_t candidate[2] = {seeds[missing], seeds[missing + 1]};
    g_pro_af_uses[AFCNT_RETRY]++;
    if (!gfx_eye_search_candidate(candidate, image, width, height, span * 35 / 100,
                                  window, orientation * 30, 9 + missing / 2) ||
        eye_cancel || !valid_point(candidate, width, height))
        return status;

    /* Stay near the expected eye and away from the other pupil in any roll. */
    int dx = candidate[0] - seeds[missing], dy = candidate[1] - seeds[missing + 1];
    int px = candidate[0] - partner[0], py = candidate[1] - partner[1];
    /* Round the squared minimum up, including for diagonal distances. */
    uint32_t drift = span / 10, min_sep_sq = (span * span + 24u) / 25u;
    if ((uint32_t)(dx * dx + dy * dy) <= drift * drift &&
        (uint32_t)(px * px + py * py) >= min_sep_sq) {
        points[missing] = candidate[0];
        points[missing + 1] = candidate[1];
        g_pro_af_uses[AFCNT_RETRY_FOUND]++;
    }
    return status;
}

int gfx_eye_pair_retry(const uint8_t *face, const uint8_t *image,
                       uint32_t width, uint32_t height, uint16_t *points) {
    gfx_pro_guard_hook_enter(PRO_GUARD_SLOT_EYE_AF);
    int status = search_pair(face, image, width, height, points);
    gfx_pro_guard_hook_exit(PRO_GUARD_SLOT_EYE_AF);
    return status;
}

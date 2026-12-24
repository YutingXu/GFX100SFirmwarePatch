/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_MONITOR_OPS_H
#define PRO_MONITOR_OPS_H
#include <stdint.h>

/* One illumination cycle rounded to lines, with four lines reserved.
 * Return nominal microseconds in the high half, lines in the low half. */
uint32_t pro_monitor_sync(uint16_t fps100, uint16_t hz10, uint16_t lines);
/* Constant preview width. Return even top offset and height, high then low. */
uint32_t pro_monitor_desqueeze(uint16_t panel_h, uint16_t squeeze100);
/* Two-point linear lens model. Focus runs from near (0) to infinity (4096). */
uint32_t pro_monitor_breath(uint16_t focus_q12, uint16_t near_q12);
uint32_t pro_monitor_tstop(uint16_t f100, uint16_t transmission_per_mille);

typedef struct {
    uint16_t hist[4], wave, vector;
    uint8_t peak;
} ProMonitorScope;
/* Add one full-range linear Y sample in a horizontal quarter (0..3).
 * 4x4 occupancy maps. Low three bytes give a ten-band false-color index,
 * whole-stop zone around 18% gray and ETTR to 235. Stop codes are EV+6. */
uint32_t pro_monitor_scope(ProMonitorScope *s, uint8_t quarter, uint8_t y,
                           uint8_t cb, uint8_t cr);
/* Preview color in 0xRRGGBB for the low byte of a scope result. */
uint32_t pro_monitor_false_rgb(uint8_t band);
/* Center sample a tightly packed luma plane to a 4x4 tile. Leftmost pixel
 * occupies the least significant byte of each output word. */
uint32_t pro_monitor_pip(const uint8_t *y, uint16_t w, uint16_t h,
                        uint16_t zoom100, uint32_t tile[4]);
/* Return signed taper inset in pixels and roll correction in tenths of
 * a degree. Positive taper narrows the top edge, negative the bottom. */
uint32_t pro_monitor_guide(int16_t roll10, int16_t taper_q12, uint16_t width);
/* Map a rectified output pixel to the nearest luma column of its trapezoid.
 * The inset is the signed upper half of the guide result. */
uint32_t pro_monitor_keystone_x(int16_t inset, uint16_t x, uint16_t y,
                               uint16_t width, uint16_t height);
/* Consecutive stable sample count, saturating at four. */
uint32_t pro_monitor_steady(uint8_t previous, int16_t dx, int16_t dy, uint16_t limit);
/* 4x4 eye luma tile. Low byte is mean edge magnitude, second byte is loss
 * of horizontal detail. Bit 16 flags a possible closed or obscured eye. */
uint32_t pro_monitor_eye(const uint8_t eye[16]);
/* Caller-owned offsets only. Output stride, capacity, write and oldest
 * offsets. Return readable count, or UINT32_MAX for an impossible plan. */
uint32_t pro_monitor_ring(uint32_t frame, uint32_t bytes, uint32_t completed,
                          uint32_t out[4]);
uint32_t pro_trial_monitor(uint32_t option, uint32_t *detail);
#endif

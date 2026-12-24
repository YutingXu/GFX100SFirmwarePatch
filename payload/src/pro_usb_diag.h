/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_USB_DIAG_H
#define PRO_USB_DIAG_H
#include <stdint.h>

enum { USB_LOG_OFF, USB_LOG_ARM, USB_LOG_HOLD };
enum { USB_DISCONNECT, USB_RESET, USB_CONNECT, USB_INIT, USB_UNSEEN };
enum { USB_TRACE_CAP = 12 };

typedef struct {
    uint32_t tick, kind, gctl, dsts;
} ProUsbSample;

/* All fields are little-endian words. The diagnostic reader can fetch the
 * entire shared record in one 256-byte request. Tick = LCD commit counter. */
typedef struct {
    uint32_t seq, mode, run, start, count, overflow, missed, hwparams;
    ProUsbSample baseline, latest;
    ProUsbSample events[USB_TRACE_CAP];
} ProUsbTrace;
extern ProUsbTrace g_pro_usb_trace;

uint32_t pro_usb_diag_select(uint32_t mode);
void pro_usb_diag_observe(uint32_t kind, uint32_t hwparams, uint32_t gctl, uint32_t dsts);
void pro_usb_diag_init_sample(void);
#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_USB_READAHEAD_H
#define GFX100S_PRO_USB_READAHEAD_H
#include <stdint.h>
/* Read the next part of a file from the card while USB sends the last one.
 * Stock 2.13 owns one 4 MiB buffer and strictly reads, sends, reads, sends.
 * We split that same buffer in two halves. No extra camera RAM is used. */
#define PRO_RA_STOCK_BUF   0x2E55A034u /* +12 on the first part: room for the PTP header */
#define PRO_RA_HALF_STEP   0x00200000u
#define PRO_RA_HALF_LEN    0x001FFC00u /* multiple of 1024, so only the last packet is short */
enum { PRO_RA_IDLE, PRO_RA_READING, PRO_RA_WAITED, PRO_RA_READY };
typedef struct {
    uint32_t on;      /* latched for one file, on its first part */
    uint32_t state;
    uint32_t half;    /* half holding the part being sent */
    uint32_t fd, buf, len;
    int32_t  status;
    uint32_t bytes;
    uint32_t parts, hits, waits; /* counters for the live check */
} ProReadAhead;
extern ProReadAhead g_pro_readahead;
uint32_t gfx_pro_ra_pick(uint32_t max, uint32_t *buf, uint32_t next, uint32_t kind);
int32_t  gfx_pro_ra_read(uint32_t fd, uint32_t buf, uint32_t len);
void     gfx_pro_ra_done(int32_t status, uint32_t bytes);
#endif

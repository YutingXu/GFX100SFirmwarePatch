/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_usb_readahead.h"
#include "pro_native_menus.h"
#include "pro_usb_mtp_fast.h"
#include "pro_ab_slots.h"

/* Stock 2.13. GetObject 0x021BC684 and GetPartialObject 0x021B8AB8 ask the
 * stream 0x021C35DC for each part. It picks a buffer, starts an asynchronous
 * card read, and sends the part from the completion. Everything here runs in
 * the USB task except ra_card_done, which runs in the card task. */
typedef struct {
    uint32_t fd, pad;
    uint64_t offset;
    uint32_t buf, pad2;
    uint64_t len, left;
    uint32_t mode, open, seek, close_after;
    int32_t  error;
} RaStream;
#define RA_STREAM   (*(volatile RaStream *)0x02945728u)
#define RA_BUSY     (*(volatile uint32_t *)0x02945638u)
#define RA_PICK     ((uint32_t (*)(uint32_t, uint32_t *, uint32_t, uint32_t))0x021BFE00u)
#define RA_READ     ((int32_t (*)(uint32_t, uint32_t, uint32_t))0x021C2EF4u)
#define RA_FINISH   ((void (*)(int32_t))0x021C2E34u)
#define RA_KEEP     ((void (*)(void))0x021B292Cu)
#define RA_POST     ((void (*)(int32_t, uint32_t))0x021B29F0u)
#define RA_SLEEP(ms) (((int32_t (*)(uint32_t))0x012B60A4u)(ms))
#define RA_CARD     ((void (*)(void (*)(int32_t, uint32_t), uint32_t, uint32_t, uint32_t))0x012B3190u) /* done, file, length, buffer */

PRO_SHARED_STATE ProReadAhead g_pro_readahead;

static uint32_t ra_option(void) {
    return __atomic_load_n(&g_pro_menu_state.magic, __ATOMIC_ACQUIRE) == PRO_MENU_STATE_MAGIC &&
           __atomic_load_n(&g_pro_menu_state.values[PRO_MENU_USBC_TETHER_UVC], __ATOMIC_ACQUIRE) == 1u;
}

static uint32_t ra_swap(uint32_t from, uint32_t to) {
    return __atomic_compare_exchange_n(&g_pro_readahead.state, &from, to, 0,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/* Card task. Hand the result to the USB task the way stock does. */
static void ra_card_done(int32_t status, uint32_t bytes) {
    g_pro_readahead.status = status;
    g_pro_readahead.bytes = bytes;
    if (ra_swap(PRO_RA_READING, PRO_RA_READY)) return;
    if (ra_swap(PRO_RA_WAITED, PRO_RA_IDLE)) RA_POST(status, bytes);
}

/* Replaces the two calls at 0x021C3704 and 0x021C371C. */
uint32_t gfx_pro_ra_pick(uint32_t max, uint32_t *buf, uint32_t next, uint32_t kind) {
    ProReadAhead *r = &g_pro_readahead;
    uint32_t n = RA_PICK(max, buf, next, kind);
    if (!next) {
        r->on = 0u;
        if (*buf != PRO_RA_STOCK_BUF + 12u) return n;
        /* A cancelled file can leave one read running into the buffer. Let it
         * land first: 2 MiB takes tens of milliseconds. */
        (void)ra_swap(PRO_RA_WAITED, PRO_RA_READING);
        for (uint32_t t = 0u; t < 1000u && __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == PRO_RA_READING; ++t) RA_SLEEP(1u);
        (void)ra_swap(PRO_RA_READY, PRO_RA_IDLE);
        if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != PRO_RA_IDLE || !ra_option()) return n;
        r->on = 1u;
        r->half = 0u;
        return n < PRO_RA_HALF_LEN - 12u ? n : PRO_RA_HALF_LEN - 12u;
    }
    if (!r->on || *buf != PRO_RA_STOCK_BUF) return n;
    r->half ^= 1u;
    *buf = PRO_RA_STOCK_BUF + r->half * PRO_RA_HALF_STEP;
    return n < PRO_RA_HALF_LEN ? n : PRO_RA_HALF_LEN;
}

/* Replaces the call at 0x021C3818: the read of every part after the first. */
int32_t gfx_pro_ra_read(uint32_t fd, uint32_t buf, uint32_t len) {
    ProReadAhead *r = &g_pro_readahead;
    uint32_t state = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (!r->on || state == PRO_RA_IDLE) return RA_READ(fd, buf, len);
    /* The card has moved on, so a different request cannot be answered. Stop
     * the transfer with the stock read error instead of sending wrong bytes. */
    if (r->fd != fd || r->buf != buf || r->len != len) return (int32_t)0x80000000u;
    RA_BUSY = 1u;
    RA_KEEP();
    *(volatile uint32_t *)0x03381500u = 0x021C2ECCu; /* 0x03380FC8 + 0x538: read completion */
    if (ra_swap(PRO_RA_READING, PRO_RA_WAITED)) { ++r->waits; return 0; }
    ++r->hits;
    __atomic_store_n(&r->state, PRO_RA_IDLE, __ATOMIC_RELEASE);
    RA_POST(r->status, r->bytes);
    return 0;
}

/* Replaces 0x021C2ECC, the completion of every stream read. */
void gfx_pro_ra_done(int32_t status, uint32_t bytes) {
    ProReadAhead *r = &g_pro_readahead;
    (void)bytes;
    gfx_pro_mtp_fast_tx_done_hook(status);
    RA_FINISH(status ? (int32_t)0x80000000u : 0); /* stock: sends this part, or closes the file */
    RA_BUSY = 0u;
    if (!r->on || status) return;
    ++r->parts;
    uint64_t left = RA_STREAM.left;
    uint32_t fd = RA_STREAM.fd;
    if (!left || RA_STREAM.open != 1u || RA_STREAM.error || (int32_t)fd <= 0 ||
        (RA_STREAM.buf - PRO_RA_STOCK_BUF) >> 21 != r->half ||
        __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != PRO_RA_IDLE) return;
    r->fd = fd;
    r->buf = PRO_RA_STOCK_BUF + (r->half ^ 1u) * PRO_RA_HALF_STEP;
    r->len = left < PRO_RA_HALF_LEN ? (uint32_t)left : PRO_RA_HALF_LEN;
    __atomic_store_n(&r->state, PRO_RA_READING, __ATOMIC_RELEASE);
    RA_CARD(ra_card_done, fd, r->len, r->buf);
}

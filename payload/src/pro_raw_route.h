/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_RAW_ROUTE_H
#define PRO_RAW_ROUTE_H
#include <stdint.h>

enum { PRO_ROUTE_BE12 = 1, PRO_ROUTE_LE16 };
enum { PRO_ROUTE_SD = 1, PRO_ROUTE_HOST, PRO_ROUTE_SSD };
enum {
    PRO_ROUTE_OK = 1, PRO_ROUTE_BAD, PRO_ROUTE_LOST, PRO_ROUTE_ORDER,
    PRO_ROUTE_LIMIT, PRO_ROUTE_BLOCKED, PRO_ROUTE_IO, PRO_ROUTE_BUSY, PRO_ROUTE_FAULT
};

/* BE12 is two samples AB C and DE F in three bytes AB CD EF. LE16 is
 * right-aligned, little-endian, with four zero high bits per sample.
 * Caller pins a complete immutable Bayer frame through return, including
 * padding after every row. The generation check detects revoked or stale
 * leases. It cannot acquire or pin a source on behalf of the producer. */
typedef struct {
    const uint8_t *data;
    const uint32_t *generation;
    uint32_t token, sequence, stride, bytes;
    uint16_t width, height;
    uint8_t packing;
} ProRouteFrame;

/* Bind one sink to one stream. Each write consumes a prefix synchronously,
 * returning bytes accepted, zero for backpressure or UINT32_MAX on error.
 * Pointers expire on callback return. Stage by frame and offset. end(n)
 * commits exactly n bytes when n > 0, end(0) discards any staged bytes.
 * Both return 1 on success. A failed commit must still allow discard. */
typedef struct {
    void *ctx;
    uint32_t (*write)(void *ctx, uint32_t destination, uint32_t sequence,
                      uint32_t offset, const uint8_t *src, uint32_t n);
    uint32_t (*end)(void *ctx, uint32_t sequence, uint32_t n);
    uint32_t destination, max_frame, max_chunk;
} ProRouteSink;

/* Initialize to zero with next set to the first expected sequence number.
 * Only committed frames advance next (modulo 2^32) and the byte counter.
 * progress and calls include staged writes from the most recent attempt.
 * A failed discard poisons the stream until the caller resets the sink. */
typedef struct {
    uint64_t bytes;
    uint32_t next, frames, failed, progress, calls, busy, fault;
} ProRawRoute;

static inline uint32_t pro_route_payload(uint16_t w, uint16_t h) {
    uint32_t row = (w/2u)*3u;
    if (!w || !h || ((w|h)&1) || row > UINT32_MAX/h) return 0;
    return row*h;
}

/* Minimum packed payload in bytes/s, rounded up. Split the division to
 * avoid a 64-bit runtime divide. The remainder times a 16-bit rate fits. */
static inline uint32_t pro_route_rate(uint16_t w, uint16_t h, uint16_t num, uint16_t den) {
    uint32_t n = pro_route_payload(w,h);
    if (!den || !num || !n) return 0;
    uint64_t total = (uint64_t)(n/den)*num + ((n%den)*num + den-1u)/den;
    return total <= UINT32_MAX ? (uint32_t)total : 0;
}

static inline uint32_t pro_route_owned(const ProRouteFrame *f) {
    return f->token && __atomic_load_n(f->generation,__ATOMIC_ACQUIRE) == f->token;
}

static inline uint32_t pro_route_stage(ProRawRoute *r, const ProRouteFrame *f,
                                        const ProRouteSink *s) {
    if (!f || !s || !f->data || !f->generation || !s->write || !s->end ||
        s->destination < PRO_ROUTE_SD || s->destination > PRO_ROUTE_SSD ||
        (f->packing != PRO_ROUTE_BE12 && f->packing != PRO_ROUTE_LE16)) return PRO_ROUTE_BAD;
    uint32_t total = pro_route_payload(f->width,f->height);
    uint32_t packed = 3u*(f->width/2u), lane = f->packing == PRO_ROUTE_LE16;
    if (!total || f->stride < (lane ? 2u*f->width : packed) ||
        (uint64_t)f->stride*f->height != f->bytes) return PRO_ROUTE_BAD;
    if (!pro_route_owned(f)) return PRO_ROUTE_LOST;
    if (f->sequence != r->next) return PRO_ROUTE_ORDER;
    if (!s->max_chunk || s->max_frame < total || UINT64_MAX-r->bytes < total)
        return PRO_ROUTE_LIMIT;
    for (uint32_t y = 0; y < f->height; ++y) {
        const uint8_t *p = f->data + y*f->stride;
        uint32_t remaining = packed;
        while (remaining) {
            uint8_t scratch[24];
            const uint8_t *src = p;
            uint32_t n = remaining;
            if (!pro_route_owned(f)) return PRO_ROUTE_LOST;
            if (lane) {
                if (n > sizeof scratch) n = sizeof scratch;
                for (uint32_t i = 0; i < n; i += 3, p += 4) {
                    if ((p[1]|p[3]) & 0xf0) return PRO_ROUTE_BAD;
                    scratch[i] = (uint8_t)((p[1]<<4) | (p[0]>>4));
                    scratch[i+1] = (uint8_t)((p[0]<<4) | p[3]);
                    scratch[i+2] = p[2];
                }
                src = scratch;
            }
            remaining -= n;
            while (n) {
                uint32_t want = n > s->max_chunk ? s->max_chunk : n;
                ++r->calls;
                uint32_t k = s->write(s->ctx,s->destination,f->sequence,r->progress,src,want);
                if (k > want) return PRO_ROUTE_IO;
                if (!k) return PRO_ROUTE_BLOCKED;
                r->progress += k;
                if (!pro_route_owned(f)) return PRO_ROUTE_LOST;
                src += k;
                n -= k;
            }
        }
    }
    if (r->progress != total || s->end(s->ctx,f->sequence,total) != 1) return PRO_ROUTE_IO;
    return PRO_ROUTE_OK;
}

/* One bounded attempt. A blocked sink discards its prefix before return.
 * Retry from the beginning with the same ID. No spin, queue or allocation. */
static inline uint32_t pro_raw_route(ProRawRoute *r, const ProRouteFrame *f,
                                     const ProRouteSink *s) {
    if (!r) return PRO_ROUTE_BAD;
    if (__atomic_exchange_n(&r->busy,1,__ATOMIC_ACQUIRE)) return PRO_ROUTE_BUSY;
    r->progress = r->calls = 0;
    uint32_t rc = r->fault ? PRO_ROUTE_FAULT : pro_route_stage(r,f,s);
    if (rc == PRO_ROUTE_OK) {
        ++r->frames;
        ++r->next;
        r->bytes += r->progress;
    } else {
        ++r->failed;
        if (r->calls && s->end(s->ctx,f->sequence,0) != 1) {
            r->fault = 1;
            rc = PRO_ROUTE_FAULT;
        }
    }
    __atomic_store_n(&r->busy,0,__ATOMIC_RELEASE);
    return rc;
}
#endif

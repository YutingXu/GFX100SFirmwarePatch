/* SPDX-License-Identifier: GPL-2.0-only
 * Host-only C30 replay. Timestamps are virtual. The fixture assumes tightly
 * packed RAW10 (four pixels per five bytes) and no per-line padding. Neither
 * the S08 source format nor the camera's sustainable rate is measured here.
 * The uint16_t pointer in the generic frame descriptor is an opaque, aligned
 * slot address in this test. Only the codec sees unpacked uint16_t pixels. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pro_precapture.h"
#include "pro_video_modes_accel.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "C30 replay line %d failed: %s\n", __LINE__, #test); \
    exit(EXIT_FAILURE); \
} } while (0)

enum {
    WIDTH = 3920, HEIGHT = 2912, PIXELS = WIDTH * HEIGHT,
    ROW = WIDTH * 10 / 8, PACKED = ROW * HEIGHT,
    STRIDE = (PACKED + 4095) & ~4095, POOL = 320 * 1024 * 1024,
    SLOTS = POOL / STRIDE, PRESS = 30, PRE = 20, POST = 10,
    FIRST = PRESS - PRE + 1, FINAL = PRESS + POST
};
_Static_assert(WIDTH % 4 == 0 && SLOTS == 23 && PRESS > SLOTS, "C30 wrap fixture");

typedef struct {
    ProPreCapture capture;
    ProPreFrame frames[SLOTS];
    uint8_t *pool;
    unsigned seen, pre, post, checked, last_us;
} Replay;

/* A moving gradient with four Bayer phases and nonperiodic row boundaries. */
static unsigned pattern(unsigned id, unsigned x, unsigned y) {
    return (id*29 + 5*x + 17*y + (x>>4) + (y>>5) +
            213*(x&1) + 389*(y&1)) & 1023;
}

static void produce(Replay *r, unsigned id) {
    ProPreCapture *s = &r->capture;
    unsigned slot = s->ring.write_idx;
    CHECK(slot == (id-1) % SLOTS);
    uint8_t *p = r->pool + slot*STRIDE;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < WIDTH; x += 4) {
            unsigned low = 0;
            for (unsigned k = 0; k < 4; ++k) {
                unsigned v = pattern(id,x+k,y);
                *p++ = (uint8_t)(v>>2);
                low |= (v&3) << (2*k);
            }
            *p++ = (uint8_t)low;
        }
    }
    CHECK(p == r->pool + slot*STRIDE + PACKED);
    CHECK(pro_pre_complete(s,1,id,id*1000000u/30));
    CHECK(s->ring.write_idx == id % SLOTS);
}

static unsigned unpack(const uint8_t *row, unsigned x) {
    const uint8_t *p = row + 5*(x/4);
    unsigned k = x%4;
    return 4u*p[k] + ((p[4] >> (2*k)) & 3);
}

static int accept_frame(void *ctx, const ProPreFrame *f, unsigned pre) {
    Replay *r = ctx;
    unsigned id = FIRST + r->pre + r->post;
    CHECK(id <= FINAL && f->id == id && pre == (id <= PRESS));
    unsigned bit = 1u << (id-FIRST);
    CHECK(!(r->seen & bit));
    CHECK(f->time_us == id*33333 + id/3 && f->time_us > r->last_us);
    unsigned slot = (id-1) % SLOTS;
    CHECK(slot != r->capture.ring.write_idx && f == &r->frames[slot]);
    const uint8_t *p = (const uint8_t *)f->pixels;
    CHECK(p == r->pool + slot*STRIDE);
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < WIDTH; ++x) {
            unsigned pixel = unpack(p,x), expected = pattern(id,x,y);
            if (pixel != expected) {
                fprintf(stderr,"Frame %u pixel (%u,%u) got %u expected %u\n",
                        id,x,y,pixel,expected);
                return 0;
            }
        }
        p += ROW;
    }
    r->seen |= bit;
    r->last_us = f->time_us;
    r->checked += PIXELS;
    if (pre) ++r->pre;
    else ++r->post;
    return 1;
}

/* Once delivery is finished the producer reuses the first five retired
 * slots as disjoint scratch buffers. The last frame remains in slot 16. */
static unsigned roundtrip(uint8_t *pool) {
    enum { LAST_SLOT = (FINAL-1)%SLOTS, CAP = 16+(PIXELS*23+7)/8 };
    _Static_assert(PIXELS*2 <= STRIDE*2 && CAP <= STRIDE*3 && LAST_SLOT >= 5,
                   "codec scratch must not overwrite retained input");
    const uint8_t *raw = pool + LAST_SLOT*STRIDE;
    uint16_t *linear = (uint16_t *)pool;
    uint8_t *encoded = pool + 2*STRIDE;
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x)
            linear[y*WIDTH+x] = (uint16_t)unpack(raw+y*ROW,x);
    unsigned bytes = pro_raw10_dpcm_rice_compress(linear,WIDTH,HEIGHT,encoded,CAP);
    CHECK(bytes > 16 && bytes <= CAP);
    memset(linear,0xff,PIXELS*sizeof(*linear));
    uint32_t w = 0, h = 0;
    CHECK(pro_raw10_dpcm_rice_decompress(encoded,bytes,linear,PIXELS,&w,&h) == PIXELS);
    CHECK(w == WIDTH && h == HEIGHT);
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x)
            CHECK(linear[y*WIDTH+x] == pattern(FINAL,x,y));
    return bytes;
}

int main(void) {
    const Imx461ModeSpec *mode = pro_pre_mode(8);
    CHECK(mode && mode->h_width == WIDTH && mode->v_lines == HEIGHT);
    CHECK(mode->bit_depth == 10 && mode->raw_frame_bytes == PACKED);
    Replay r = {0};
    ProPreCapture *s = &r.capture;
    CHECK(pro_pre_arm(s,1,8,0x100000000ULL,POOL,r.frames,SLOTS));
    CHECK(s->ring.frame_bytes == STRIDE && s->ring.capacity == SLOTS);
    CHECK(s->ring.pre_frames == PRE && s->state == PRE_ROLLING);
    r.pool = malloc(SLOTS*STRIDE);
    CHECK(r.pool);
    for (unsigned i = 0; i < SLOTS; ++i) {
        uint8_t *slot = r.pool + i*STRIDE;
        r.frames[i].pixels = (const uint16_t *)slot;
        memset(slot+PACKED,0xa5,STRIDE-PACKED);
    }
    for (unsigned id = 1; id <= PRESS; ++id) produce(&r,id);
    CHECK(s->ring.count == SLOTS-1 && !s->sent);
    CHECK(pro_pre_trigger(s,1,POST,accept_frame,&r));
    CHECK(s->state == PRE_POST && r.pre == PRE && !r.post);
    for (unsigned id = PRESS+1; id <= FINAL; ++id) produce(&r,id);
    CHECK(s->state == PRE_DONE && !s->remaining && s->sent == PRE+POST);
    CHECK(r.post == POST && r.seen == (1u << (PRE+POST))-1);
    CHECK(r.checked == PIXELS*(PRE+POST));
    for (unsigned i = 0; i < SLOTS; ++i)
        for (unsigned j = PACKED; j < STRIDE; ++j)
            CHECK(r.pool[i*STRIDE+j] == 0xa5);
    unsigned bytes = roundtrip(r.pool);
    free(r.pool);
    printf("S08 synthetic %dx%d RAW10, %d bytes packed, %d stride, %d slots, %d bytes allocated\n",
           WIDTH,HEIGHT,PACKED,STRIDE,SLOTS,SLOTS*STRIDE);
    printf("C30 PASS: %d produced, IDs %d..%d, %u pre + %u post, %u samples verified, "
           "%u us span (virtual)\n", FINAL,FIRST,FINAL,r.pre,r.post,r.checked,
           r.last_us-FIRST*1000000u/30);
    printf("FR10 PASS: frame %d, %u bytes encoded, %d samples restored\n",FINAL,bytes,PIXELS);
    return 0;
}

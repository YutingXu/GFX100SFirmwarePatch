/* SPDX-License-Identifier: GPL-2.0-only
 * Private Bayer vectors and a transaction sink for the three route IDs.
 * No transport, live image address, file handle or recorder is involved. */
#include "pro_raw_route.h"

typedef struct {
    uint32_t generation, dest, quota, stop, used, committed, discarded;
    uint8_t staging[48];
} TrialRoute;

static uint32_t stage(void *ctx, uint32_t dest, uint32_t seq, uint32_t off,
                      const uint8_t *data, uint32_t n) {
    TrialRoute *t = ctx;
    if (dest != t->dest || seq != UINT32_MAX || off != t->used ||
        off > 48 || n > 48-off) return UINT32_MAX;
    if (off && t->stop == 1) return 0;
    if (off && t->stop == 3) return UINT32_MAX;
    if (n > t->quota) n = t->quota;
    for (unsigned i = 0; i < n; ++i) t->staging[off+i] = data[i];
    t->used += n;
    if (t->stop == 2) __atomic_add_fetch(&t->generation,1,__ATOMIC_RELEASE);
    return n;
}

static uint32_t finish(void *ctx, uint32_t seq, uint32_t n) {
    TrialRoute *t = ctx;
    if (seq != UINT32_MAX || (n && (n != 48 || n != t->used))) return 0;
    if (n) ++t->committed;
    else ++t->discarded;
    t->used = 0;
    return 1;
}

static __attribute__((noinline)) uint32_t thresholds(uint32_t *d) {
    static const uint32_t expected[8] = {
        12441600,298300100,372875125,373248000,13271040,318186774,397733467,398131200
    };
    for (uint32_t i = 0; i < 8; i += 4) {
        uint16_t w = i ? 4096 : 3840;
        d[i] = pro_route_payload(w,2160);
        d[i+1] = pro_route_rate(w,2160,24000,1001);
        d[i+2] = pro_route_rate(w,2160,30000,1001);
        d[i+3] = pro_route_rate(w,2160,30,1);
    }
    for (uint32_t i = 0; i < 8; ++i) if (d[i] != expected[i]) return 0;
    return 1;
}

uint32_t pro_trial_route(uint32_t opt, uint32_t *d) {
    static const uint8_t packed[48] = {
        0x00,0x01,0x4e,0x28,0xb3,0xc8,0x50,0x56,0x42,0x77,0xf8,0xbc,
        0x9f,0x9b,0x36,0xc7,0x3d,0xb0,0xee,0xd0,0x2a,0x16,0x72,0xa4,
        0x3e,0x15,0x1e,0x65,0xb7,0x98,0x8d,0x5a,0x12,0xb4,0xfc,0x8c,
        0xdc,0x9f,0x06,0x04,0x31,0x80,0x2b,0xd3,0xfa,0x53,0x7f,0xff
    };
    if (!opt || opt > 8 || !d) return 0;
    if (opt == 8) return thresholds(d);
    uint8_t pixels[64];
    for (uint32_t i = 0; i < 32; ++i) {
        uint32_t v = !i ? 0 : i == 31 ? 4095 : (i*317+17)&4095;
        pixels[2*i] = (uint8_t)v;
        pixels[2*i+1] = (uint8_t)(v>>8);
    }
    TrialRoute t;
    t.generation = 1;
    t.dest = opt == 3 ? PRO_ROUTE_HOST : opt == 4 ? PRO_ROUTE_SSD : PRO_ROUTE_SD;
    t.quota = opt == 1 ? 12 : opt == 2 ? 8 : opt == 4 ? 3 : 5;
    t.stop = t.used = t.committed = t.discarded = 0;
    ProRouteFrame f = {pixels,&t.generation,1,UINT32_MAX,16,64,8,4,PRO_ROUTE_LE16};
    if (opt == 1) {
        f.data = packed;
        f.stride = 12;
        f.bytes = 48;
        f.packing = PRO_ROUTE_BE12;
    }
    ProRouteSink s = {&t,stage,finish,t.dest,48,12};
    ProRawRoute r;
    r.bytes = 0;
    r.next = UINT32_MAX;
    r.frames = r.failed = r.busy = r.fault = 0;
    if (opt == 5) {
        f.bytes = 63;
        d[0] = pro_raw_route(&r,&f,&s);
        f.bytes = 64;
        f.packing = 0;
        d[1] = pro_raw_route(&r,&f,&s);
        f.packing = PRO_ROUTE_LE16;
        f.sequence = 0;
        d[2] = pro_raw_route(&r,&f,&s);
        f.sequence = UINT32_MAX;
        s.max_frame = 47;
        d[3] = pro_raw_route(&r,&f,&s);
        s.max_frame = 48;
        r.busy = 1;
        d[4] = pro_raw_route(&r,&f,&s);
        r.busy = 0;
        pixels[63] |= 16;
        d[5] = pro_raw_route(&r,&f,&s);
        d[6] = r.progress;
        d[7] = t.discarded;
        return d[0]==2 && d[1]==2 && d[2]==4 && d[3]==5 && d[4]==8 && d[5]==2 &&
               d[6]==36 && d[7]==1 && r.failed==5 && !r.bytes && !t.committed;
    }
    if (opt == 6 || opt == 7) {
        t.stop = opt == 6 ? 1 : 2;
        d[0] = pro_raw_route(&r,&f,&s);
        d[1] = r.progress;
        d[2] = t.discarded;
        d[3] = (uint32_t)r.bytes;
        if (d[1]!=5 || d[2]!=1 || d[3] || r.next!=UINT32_MAX || t.committed) return 0;
        if (opt == 7) {
            d[4] = pro_raw_route(&r,&f,&s);
            f.token = t.generation;
            t.stop = 3;
            d[5] = pro_raw_route(&r,&f,&s);
            d[6] = r.progress;
            d[7] = t.discarded;
            return d[0]==3 && d[4]==3 && d[5]==7 && d[6]==5 && d[7]==2 &&
                   !t.committed && !r.bytes && r.failed==3 && r.next==UINT32_MAX;
        }
        t.stop = 0;
    }
    if (pro_raw_route(&r,&f,&s) != PRO_ROUTE_OK || r.bytes != 48 || r.progress != 48 ||
        r.frames != 1 || r.next || t.committed != 1 || t.used) return 0;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 48; ++i) {
        if (packed[i] != t.staging[i]) return 0;
        sum += t.staging[i];
    }
    if (opt == 6) {
        d[4] = r.calls;
        d[5] = (uint32_t)r.bytes;
        d[6] = t.committed;
        d[7] = r.next;
        return d[0]==6 && d[4]==12 && r.failed==1 && sum==5782;
    }
    d[0] = t.dest;
    d[1] = f.bytes;
    d[2] = (uint32_t)r.bytes;
    d[3] = r.calls;
    d[4] = t.committed;
    d[5] = r.next;
    d[6] = r.frames;
    d[7] = sum;
    return r.calls == 4*opt && !r.failed && !t.discarded && sum == 5782;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Small scalar reference operations for private preview and timing tests.
 * Keep calls intact so constant inputs exercise the linked implementation. */
#include "pro_monitor_ops.h"
#define OP __attribute__((noinline)) uint32_t

OP pro_monitor_sync(uint16_t fps, uint16_t hz, uint16_t lines) {
    if (!fps || fps > 60000 || hz < 200 || hz > 10000) return 0;
    uint32_t n = ((uint32_t)lines * fps + 5u * hz) / (10u * hz);
    if (!n || n + 4 > lines) return 0;
    return n | (((10000000u + hz/2) / hz) << 16);
}

OP pro_monitor_desqueeze(uint16_t h, uint16_t ratio) {
    if (ratio < 100 || ratio > 200 || h < 64) return 0;
    uint32_t box = (h * 100u / ratio) & ~1u;
    if (box < 64) box = 64;
    return box | (((h - box) / 2u & ~1u) << 16);
}

OP pro_monitor_breath(uint16_t focus, uint16_t near) {
    if (focus > 4096 || near < 4096) return 0;
    return 4096u + (((4096u-focus)*(near-4096u) + 2048u) >> 12);
}

OP pro_monitor_tstop(uint16_t f, uint16_t tr) {
    if (!tr || tr > 1000 || f > 2000) return 0;
    uint32_t numerator = 1000u*f*f, n = numerator / tr, root = 0;
    for (uint32_t bit = 32768; bit; bit >>= 1) {
        uint32_t r = root | bit;
        if (r*r <= n) root = r;
    }
    /* (root + 0.5)^2 needs the final quarter unit of the radicand. */
    uint32_t rest = n - root*root;
    return root + (rest > root || (rest == root && 4*(numerator % tr) >= tr));
}

static uint32_t zone(uint32_t light, uint32_t reference) {
    uint32_t z = 6;
    while (z && light < reference) { light *= 2; --z; }
    while (z < 12 && light >= 2*reference) { light /= 2; ++z; }
    return z;
}

OP pro_monitor_scope(ProMonitorScope *s, uint8_t x, uint8_t y, uint8_t u, uint8_t v) {
    if (!s || x > 3) return UINT32_MAX;
    uint32_t bin = y >> 6;
    if (s->hist[bin] < UINT16_MAX) ++s->hist[bin];
    s->wave |= 1u << (4*x + bin);
    s->vector |= 1u << (4*(u >> 6) + (v >> 6));
    if (s->peak < y) s->peak = y;
    return (10u*y >> 8) | (zone(y,46) << 8) | (zone(235,s->peak) << 16);
}

OP pro_monitor_false_rgb(uint8_t band) {
    static const uint32_t colors[10] = {
        0x6300a8,0x194adc,0x00b1df,0x45c690,0x808080,
        0xababae,0xff9ca5,0xf8d145,0xff8e00,0xff2030
    };
    return band < 10 ? colors[band] : UINT32_MAX;
}

static uint32_t center(unsigned i, unsigned n, unsigned zoom) {
    return (4*zoom + 200*i - 300)*n / (8*zoom);
}

OP pro_monitor_pip(const uint8_t *y, uint16_t w, uint16_t h, uint16_t zoom,
                   uint32_t tile[4]) {
    if (!w || !h || !y || !tile || zoom < 100 || zoom > 800) return 0;
    for (uint32_t r = 0; r < 4; ++r) {
        const uint8_t *row = y + w*center(r,h,zoom);
        uint32_t pixels = 0;
        for (uint32_t x = 0; x < 4; ++x)
            pixels |= (uint32_t)row[center(x,w,zoom)] << (8*x);
        tile[r] = pixels;
    }
    return 1;
}

OP pro_monitor_guide(int16_t roll, int16_t taper, uint16_t w) {
    if (taper <= -4096 || taper >= 4096 || !w) return 0;
    int16_t correction = roll > 15 ? -15 : roll < -15 ? 15 : -roll;
    return (uint16_t)correction | ((uint32_t)(w * taper / 8192) << 16);
}

OP pro_monitor_keystone_x(int16_t inset, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    uint32_t edge = __builtin_abs(inset);
    if (w < 2 || h < 2 || x >= w || y >= h || 2*edge >= w) return UINT32_MAX;
    uint32_t position = inset < 0 ? y : h-1-y;
    edge = (edge*position + (h-1)/2) / (h-1);
    return edge + (x*(w-1u-2*edge) + (w-1)/2) / (w-1);
}

OP pro_monitor_steady(uint8_t prev, int16_t x, int16_t y, uint16_t limit) {
    if ((x < 0 ? -x : x) + (y < 0 ? -y : y) > limit) return 0;
    return prev >= 4 ? 4u : prev + 1u;
}

OP pro_monitor_eye(const uint8_t eye[16]) {
    if (!eye) return 0;
    uint32_t dx = 0, dy = 0;
    for (unsigned i = 0; i < 16; ++i) {
        if (i & 3) dx += __builtin_abs(eye[i]-eye[i-1]);
        if (i >= 4) dy += __builtin_abs(eye[i]-eye[i-4]);
    }
    return (dx+dy)/24 | ((255u-dx/12) << 8) | ((uint32_t)(dx < 12*16) << 16);
}

OP pro_monitor_ring(uint32_t frame, uint32_t bytes, uint32_t done, uint32_t out[4]) {
    uint32_t stride = (frame + 4095u) & ~4095u;
    if (!out || !stride) return UINT32_MAX;
    uint32_t cap = bytes / stride;
    if (cap < 2) return UINT32_MAX;
    if (cap > 1024) cap = 1024;
    uint32_t count = done < cap ? done : cap-1;
    out[0] = stride;
    out[1] = cap;
    out[2] = (done % cap)*stride;
    out[3] = ((done-count) % cap)*stride;
    return count;
}

uint32_t pro_trial_monitor(uint32_t opt, uint32_t *d) {
    static const uint32_t known[8][8] = {
        {0x4e200708,0x411b05dc,0x27100384,0x208d02ee,0x27060383,0x208d03e7,0,0},
        {1080,0x0086032c,0x00b402d0,0x00f00258,0x010e021c,0,0,0},
        {4424,4260,4096,0,280,302,560,0},
        {0x0c0000,0x080601,0x060807,0x050809,0x12488411,0x01010002,0x6300a8,0xff2030},
        {0x0e0c0b09,0x1e1c1b19,0x26242321,0x36343331,0x15141312,0x1d1c1b1a,0x25242322,0x2d2c2b2a},
        {0x0078fff1,0xffc4000a,120,1799,0,1859,0x04030201,0x100},
        {0x1ff00,0xd728,0xaf50,0x8778,0x5fa0,0x37c8,0xff0,0x1ff55},
        {0xbde000,10,0x6ace000,0,0xbde000,10,0x17bc000,0x239a000}
    };
    if (!d || !opt || opt > 8) return 0;
    switch (opt) {
    case 1: {
        static const uint16_t hz[] = {500,600,1000,1200,1001};
        for (unsigned i = 0; i < 5; ++i) d[i] = pro_monitor_sync(2500,hz[i],3600);
        d[5] = pro_monitor_sync(2997,1200,4000);
        d[6] = pro_monitor_sync(6000,500,3600);
        d[7] = pro_monitor_sync(3000,0,3600);
        break;
    }
    case 2: {
        static const uint16_t ratios[] = {100,133,150,180,200,99,201,0};
        for (unsigned i = 0; i < 8; ++i) d[i] = pro_monitor_desqueeze(1080,ratios[i]);
        break;
    }
    case 3:
        for (unsigned i = 0; i < 4; ++i) d[i] = pro_monitor_breath(i*2048,4424);
        d[4] = pro_monitor_tstop(280,1000);
        d[5] = pro_monitor_tstop(280,862);
        d[6] = pro_monitor_tstop(280,250);
        d[7] = pro_monitor_tstop(280,0);
        break;
    case 4: {
        static const uint8_t y[] = {0,46,184,255};
        ProMonitorScope s = {0};
        for (unsigned i = 0; i < 4; ++i) d[i] = pro_monitor_scope(&s,i,y[i],64*i,255-64*i);
        d[4] = s.wave | ((uint32_t)s.vector << 16);
        d[5] = s.hist[0] | (s.hist[1] << 8) | (s.hist[2] << 16) | ((uint32_t)s.hist[3] << 24);
        d[6] = pro_monitor_false_rgb((uint8_t)d[0]);
        d[7] = pro_monitor_false_rgb((uint8_t)d[3]);
        break;
    }
    case 5: {
        uint8_t y[64];
        for (unsigned i = 0; i < 64; ++i) y[i] = i;
        if (!pro_monitor_pip(y,8,8,140,d) || !pro_monitor_pip(y,8,8,200,d+4)) return 0;
        break;
    }
    case 6: {
        d[0] = pro_monitor_guide(100,512,1920);
        d[1] = pro_monitor_guide(-10,-256,1920);
        int16_t a = (int16_t)(d[0] >> 16), b = (int16_t)(d[1] >> 16);
        d[2] = pro_monitor_keystone_x(a,0,0,1920,1080);
        d[3] = pro_monitor_keystone_x(a,1919,0,1920,1080);
        d[4] = pro_monitor_keystone_x(b,0,0,1920,1080);
        d[5] = pro_monitor_keystone_x(b,1919,1079,1920,1080);
        d[6] = d[7] = 0;
        uint32_t streak = 0;
        for (unsigned i = 0; i < 6; ++i) {
            streak = pro_monitor_steady(streak,i == 4 ? -3 : 1,1,2);
            d[6+i/4] |= streak << (8*(i%4));
        }
        break;
    }
    case 7: {
        uint8_t y[16];
        for (unsigned n = 0; n < 8; ++n) {
            for (unsigned i = 0; i < 16; ++i)
                y[i] = n == 7 ? (i/4 == 2 ? 255 : 0) : ((i ^ (i/4)) & 1) * (n*40);
            d[n] = pro_monitor_eye(y);
        }
        break;
    }
    case 8:
        if (pro_monitor_ring(12441600,1u<<27,9,d) != 9 ||
            pro_monitor_ring(12441600,1u<<27,12,d+4) != 9 ||
            pro_monitor_ring(12441600,1u<<24,0,d) != UINT32_MAX) return 0;
        break;
    }
    for (unsigned i = 0; i < 8; ++i)
        if (d[i] != known[opt-1][i]) return 0;
    return 1;
}

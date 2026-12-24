/* SPDX-License-Identifier: GPL-2.0-only
 * Known-answer photo processing tests. These small private rasters need no
 * camera buffers, capture state, settings, files or device services.
 * The final detail word always reports mismatches, with zero for a pass.
 */
#include "pro_live_nd_dgo_hook.h"

static uint32_t trial_stack(uint32_t frames, uint32_t d[8]) {
    /* Two four-pixel groups and an odd tail. The moving ramps average to
     * exact half-integers. The bright patch exercises the wide accumulator. */
    enum { SAMPLES = 9 };
    _Alignas(4) uint16_t pixel[SAMPLES];
    uint32_t sum[SAMPLES];
    uint32_t bad = 0;
    for (unsigned i = 0; i < SAMPLES; ++i) sum[i] = 0xdeadbeefu;
    for (unsigned k = 0; k < frames; ++k) {
        pixel[0] = 0;
        pixel[1] = 65535;
        pixel[2] = 1024 + k;
        pixel[3] = 4096 + 3*k;
        pixel[4] = (k & 1u) ? 65535 : 0;
        pixel[5] = 16383;
        pixel[6] = 40000 - k;
        pixel[7] = 40000 + k;
        pixel[8] = 65535 - 3*k;
        if (pro_lnd_accum_raw16(pixel, sum, SAMPLES, k == 0) != SAMPLES)
            bad |= 1u << 9;
        uint32_t ramp = k * (k+1) / 2;
        if (sum[0] || sum[1] != 65535*(k+1) || sum[2] != 1024*(k+1) + ramp ||
            sum[3] != 4096*(k+1) + 3*ramp || sum[4] != 65535*((k+1)/2) ||
            sum[5] != 16383*(k+1) || sum[6] != 40000*(k+1) - ramp ||
            sum[7] != 40000*(k+1) + ramp || sum[8] != 65535*(k+1) - 3*ramp)
            bad |= 1u << 10;
    }
    for (unsigned i = 0; i < SAMPLES; ++i) pixel[i] = 0xaaaa;
    if (pro_lnd_resolve_raw16_pow2(sum, pixel, SAMPLES, frames) != frames)
        bad |= 1u << 11;
    uint32_t half = frames/2;
    const uint16_t expected[SAMPLES] = {
        0, 65535, 1024 + half, 4095 + 3*half, 32768, 16383,
        40001 - half, 40000 + half, 65537 - 3*half
    };
    for (unsigned i = 0; i < SAMPLES; ++i)
        if (pixel[i] != expected[i]) bad |= 1u << i;
    d[0] = frames;   d[1] = SAMPLES;
    d[2] = pixel[2]; d[3] = pixel[3];
    d[4] = pixel[4]; d[5] = pixel[8];
    d[6] = sum[1];   d[7] = bad;
    return !bad;
}

static uint32_t trial_dual_gain(uint32_t d[8]) {
    /* Fourfold exposure. Exercise signed black-level rounding, a shadow,
     * motion fallback, the halfway blend and saturated highlights. The
     * 16-bit rendition mixes both shadow estimates with equal weight. */
    static const ProSwDgoParams params[2] = {
        {8, 1024, 16383, 1024, 0, 0, 0},
        {8, 4096, 65535, 1024, 0, 0, 128}
    };
    static const uint16_t low[2][8] = {
        {1024,1024,1024,1984,4096,4304,5000,17000},
        {4096,4096,4096,7936,16384,17216,20000,65535}
    };
    static const uint16_t high[2][8] = {
        {1022,1024,1026,5024,5024,13983,15423,16383},
        {4094,4096,4098,20096,20096,55935,61695,65535}
    };
    static const uint16_t expected[2][8] = {
        {1023,1024,1025,2024,4096,4284,5000,16383},
        {4096,4096,4097,8016,16384,17176,20000,65535}
    };
    uint32_t bad = 0;
    for (unsigned b = 0; b < 2; ++b) {
        uint16_t out[8];
        for (unsigned i = 0; i < 8; ++i) out[i] = high[b][i];
        uint32_t highlights = pro_dgo_fuse_bayer16(low[b], out, out, &params[b]);
        if (highlights != 3) bad |= 1u << (16+b);
        for (unsigned i = 0; i < 8; ++i)
            if (out[i] != expected[b][i]) bad |= 1u << (8*b+i);
        d[4*b] = highlights;
        d[4*b+1] = out[3];
        d[b ? 6 : 3] = out[5];
        if (!b) d[2] = out[4];
    }
    d[7] = bad;
    return !bad;
}

static uint32_t trial_gradients(uint32_t d[8]) {
    /* A 40-row chart has soft transition limits 8/32 and hard limits
     * 18/22. At one quarter and three quarters the cubic blend transmits
     * 5/32 and 27/32 of the change. Signals below exclude the pedestal. */
    enum { ROWS = 40, WIDTH = 5, BLACK = 4096 };
    static const uint16_t top[5] = {16384, 8192, 4096, 8192, 4096};
    static const uint16_t quarter[5] = {18944, 12032, 8576, 12032, 8576};
    uint32_t bad = 0, count = 0;
    d[0] = ROWS;
    for (unsigned p = 0; p < 5; ++p) {
        unsigned lo = p < 3 ? 8 : 18, hi = ROWS - lo;
        unsigned step = (hi-lo)/4;
        uint32_t previous = 0;
        for (unsigned y = 0; y < ROWS; ++y) {
            uint16_t row[WIDTH] = {36864, 4096, 4095, 20480, 36864};
            uint32_t touched = pro_live_gnd_apply_raw16(row, y*WIDTH, WIDTH,
                                                        WIDTH, ROWS, BLACK, 65535, p+1);
            count += touched;
            uint32_t signal = row[0] - BLACK;
            if (y == 14) d[p+1] = signal;
            if (touched != (y < hi ? WIDTH : 0u) || signal < previous || signal > 32768 ||
                row[1] != BLACK || row[2] != BLACK-1 || row[3] != BLACK + (signal+1)/2 ||
                row[4] != row[0] || (y <= lo && signal != top[p]) ||
                (y == lo+step && signal != quarter[p]) ||
                (y == ROWS/2 && signal != (32768u+top[p])/2) ||
                (y == hi-step && signal != 32768u+top[p]-quarter[p]) ||
                (y >= hi && signal != 32768))
                bad |= 1u << p;
            previous = signal;
        }
    }
    d[6] = count;
    d[7] = bad;
    return !bad;
}

uint32_t pro_trial_nd(uint32_t option, uint32_t detail[8]) {
    if (!detail) return 0;
    if (option >= 1 && option <= 6) return trial_stack(1u << option, detail);
    if (option == 7) return trial_dual_gain(detail);
    if (option == 8) return trial_gradients(detail);
    return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Playback LSRAW plans. The only nonlocal reads are three fixed 2.13
 * branch words. No compressor, register writer, timer or buffer access. */
#include "pro_lsraw_plan.h"

/* An eight-frame serial queue with synthetic service times in microseconds.
 * Keep deadline comparisons exact by scaling time by the rate numerator.
 * The reported period rounds down, and maximum lateness rounds up. */
static void cadence(uint32_t n, uint32_t den, uint32_t *d) {
    static const uint16_t service[] = {32000,35000,32000,31000,42000,32000,32000,32000};
    uint32_t deadline = den*1000000u, debt = 0, slow = 0, late = 0, peak = 0;
    for (unsigned i = 0; i < 8; ++i) {
        uint32_t elapsed = n*service[i];
        slow += elapsed > deadline;
        elapsed += debt;
        debt = elapsed > deadline ? elapsed-deadline : 0;
        late += debt != 0;
        if (debt > peak) peak = debt;
    }
    d[0] = deadline/n;
    d[1] = slow;
    d[2] = late;
    d[3] = (peak+n-1)/n;
}

uint32_t pro_trial_lsraw(uint32_t opt, uint32_t *d) {
    static const ProLsrawWindow windows[] = {
        {3887,2208,0,0}, {3840,2160,24,24}, {3888,2208,0,0},
        {3840,2160,22,24}, {3840,2204,24,0}, {1920,1080,984,564}
    };
    static const uint32_t expected[8][8] = {
        {0x08a00f2f,0,0x10001200,0,0x21,0xffffffe2,0x102,0x01700006},
        {0x08700f00,0x00180018,0x10000f00,0x30030,0,0,0x102,0x01680005},
        {0x08700f00,0x00180018,0x10000f00,0x30030,0,0,0x0c000002,0x01680005},
        {0x100,0x101,0x102,0xffffffe2,2304,2688,3072,0xffffffe2},
        {0x08a00f30,0,0x10001200,0,0x30,0,0x102,0x01700006},
        {0x00180016,0x3002c,4,0xffffffe2,0x089c0f00,2,2,0xffffffe2},
        {0x04380780,0x023403d8,0x10000900,0x4687b0,0,0,0x102,0x00b40003},
        {33366,2,6,8634,41666,1,1,334}
    };
    if (!d || opt < 1 || opt > 8) return 0;
#if defined(__arm__)
    /* The job submission branch is intentionally excluded. */
    if (!pro_lsraw_sites(*(const volatile uint32_t *)0x02298544u,
                         *(const volatile uint32_t *)0x022b94e0u,
                         *(const volatile uint32_t *)0x021e7740u)) return 0;
#endif
    uint32_t p[8];
    if (opt == 4) {
        for (unsigned i = 0; i < 8; ++i) {
            pro_lsraw_plan(windows+1,i%4,i/4,p);
            d[i] = p[5] ? p[5] : (i < 4 ? p[6] : p[6]>>16);
        }
    } else if (opt == 6) {
        pro_lsraw_plan(windows+3,2,0,p);
        d[0] = p[1]; d[1] = p[3]; d[2] = p[4]; d[3] = p[5];
        pro_lsraw_plan(windows+4,2,0,p);
        d[4] = p[0]; d[5] = (p[0]>>16)%6; d[6] = p[4]; d[7] = p[5];
    } else if (opt == 8) {
        cadence(30000,1001,d);
        cadence(24,1,d+4);
    } else {
        unsigned index = opt == 1 ? 0 : opt == 5 ? 2 : opt == 7 ? 5 : 1;
        pro_lsraw_plan(windows+index,2,opt==3,d);
    }
    for (unsigned i = 0; i < 8; ++i)
        if (d[i] != expected[opt-1][i]) return 0;
    return 1;
}

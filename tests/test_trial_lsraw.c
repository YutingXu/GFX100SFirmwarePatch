/* SPDX-License-Identifier: GPL-2.0-only
 * Host-only fixtures from the 2.13 request-91 builder/setup replay.
 * Link with payload/src/pro_trial_lsraw.c. No camera image is required. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pro_lsraw_plan.h"

uint32_t pro_trial_lsraw(uint32_t option, uint32_t *detail);

static void sites(void) {
    const unsigned site[] = {0x02298544,0x022b94e0,0x021e7740};
    const unsigned target[] = {0x02297b64,0x021e76d8,0x021e756c};
    unsigned word[3];
    for (unsigned i = 0; i < 3; ++i)
        word[i] = 0xeb000000u | (((target[i]-site[i]-8u)>>2)&0xffffff);
    assert(pro_lsraw_sites(word[0],word[1],word[2]));
    for (unsigned i = 0; i < 3; ++i) for (unsigned b = 0; b < 32; ++b) {
        word[i] ^= 1u<<b;
        assert(!pro_lsraw_sites(word[0],word[1],word[2]));
        word[i] ^= 1u<<b;
    }
}

static void controls(void) {
    /* The 3888-wide case exceeds active width by one sample and the
     * 2204-row notice by four rows. The 3864 control isolates coding
     * padding while the requested pixels stay inside both bounds. */
    static const struct {
        ProLsrawWindow view;
        unsigned depth, coded, flags;
        int setup;
    } fixtures[] = {
        {{3887,2208,0,0},2,4608,33,-30},
        {{3840,2208,24,0},2,3840,0,0},
        {{3840,2160,24,24},2,3840,0,0},
        {{3840,2204,24,0},2,3840,2,-30},
        {{3840,2160,22,24},2,3840,4,-30},
        {{3840,2160,24,24},0,3840,0,0},
        {{3840,2160,24,24},1,3840,0,0},
        {{3840,2160,24,24},3,3840,8,-30},
        {{1920,1080,984,564},2,2304,0,0},
        {{3888,2208,0,0},2,4608,LSRAW_ACTIVE|LSRAW_PITCH,0},
        {{3864,2160,8,24},2,4608,LSRAW_PITCH,0}
    };
    uint32_t d[8];
    for (unsigned i = 0; i < sizeof fixtures/sizeof fixtures[0]; ++i) {
        const ProLsrawWindow *v = &fixtures[i].view;
        for (unsigned rate = 0; rate < 2; ++rate) {
            unsigned m = fixtures[i].depth;
            pro_lsraw_plan(v,m,rate,d);
            assert((d[0]&65535) == v->width && d[0]>>16 == v->height);
            assert((d[1]&65535) == v->x && d[1]>>16 == v->y);
            assert((d[2]&65535) == fixtures[i].coded && d[2]>>16 == 4096);
            assert(d[3] == 2u*(v->x + 4096u*v->y));
            assert(d[4] == fixtures[i].flags && d[5] == (uint32_t)fixtures[i].setup);
            if (d[4] == LSRAW_PITCH) {
                assert(!d[5] && d[3] == 196624);
                assert(v->x+v->width <= 3887 && v->y+v->height <= 2204);
                assert(v->x+(d[2]&65535) > d[2]>>16);
            }
            if (m < 3) {
                assert((d[6]&65535) == 256u*(1-rate)+m);
                assert(d[6]>>16 == rate*(12+2*m)*192);
            } else assert(!d[6]);
            assert((d[7]&65535)*768 == fixtures[i].coded && d[7]>>16 == v->height/6u);
        }
    }
    ProLsrawWindow edge = {3840,2160,24,25};
    pro_lsraw_plan(&edge,2,0,d);
    assert(d[4] == LSRAW_PHASE && !d[5]);
    edge.y = 50;
    pro_lsraw_plan(&edge,2,0,d);
    assert(d[4] == LSRAW_ACTIVE);
    edge.y = 24;
    edge.x = 264;
    pro_lsraw_plan(&edge,2,0,d);
    assert(d[4] == (LSRAW_ACTIVE|LSRAW_PITCH));
}

static void deadlines(const uint32_t *d, unsigned n, unsigned den) {
    /* A separate 64-bit timeline of release, completion and deadline.
     * The camera fixture uses a bounded 32-bit queue balance. */
    const unsigned times[] = {32000,35000,32000,31000,42000,32000,32000,32000};
    uint64_t period = 1000000ull*den, finished = 0, peak = 0;
    unsigned slow = 0, missed = 0;
    for (unsigned i = 0; i < 8; ++i) {
        uint64_t release = i*period, deadline = release+period;
        uint64_t duration = (uint64_t)n*times[i];
        if (finished < release) finished = release;
        finished += duration;
        slow += duration > period;
        if (finished > deadline) {
            ++missed;
            if (finished-deadline > peak) peak = finished-deadline;
        }
    }
    assert(d[0] == period/n && d[1] == slow && d[2] == missed);
    assert(d[3] == (peak+n-1)/n);
}

int main(void) {
    sites();
    controls();
    uint32_t data[10], *d = data+1;
    assert(!pro_trial_lsraw(1,NULL) && !pro_trial_lsraw(0,d) && !pro_trial_lsraw(9,d));
    for (unsigned i = 1; i <= 8; ++i) {
        memset(data,0xa5,sizeof data);
        assert(pro_trial_lsraw(i,d) == 1);
        assert(data[0] == 0xa5a5a5a5 && data[9] == data[0]);
        if (i == 1) assert(d[4] == (LSRAW_WIDTH|LSRAW_PITCH) && d[5] == (uint32_t)-30);
        if (i == 2 || i == 3) {
            assert(d[3] == 196656 && !d[4] && !d[5]);
            assert(d[6] == (i == 2 ? 258u : 3072u*65536+2) && d[7] == 360*65536+5);
        }
        if (i == 4) assert(d[3] == (uint32_t)-30 && d[7] == d[3] && d[6] == 3072);
        if (i == 5) assert(!d[5] && (d[4]&LSRAW_PITCH) && (d[2]&65535) == 4608);
        if (i == 6) assert(d[2] == LSRAW_ALIGN && d[6] == LSRAW_ROWS);
        if (i == 7) assert(d[3] == 4622256 && d[7] == 180*65536+3);
        if (i == 8) {
            deadlines(d,30000,1001);
            deadlines(d+4,24,1);
        }
        printf("LSRAW %u",i);
        for (unsigned j = 0; j < 8; ++j) printf(" %08x",d[j]);
        putchar('\n');
    }
    puts("LSRAW 22 setup controls, three branch signatures, source bounds and serial timing passed");
}

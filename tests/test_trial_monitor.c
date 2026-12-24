/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pro_monitor_ops.h"

static void exposure(void) {
    for (unsigned hz = 500; hz <= 1200; ++hz) {
        unsigned r = pro_monitor_sync(2997,hz,4000);
        unsigned v = r & 65535;
        int residual = (int)(10*hz*v) - 4000*2997;
        assert(v && v <= 3996 && residual >= -(int)(5*hz) && residual <= (int)(5*hz));
        assert((r >> 16) == (10000000 + hz/2) / hz);
    }
    assert(!pro_monitor_sync(0,1000,4000));
    assert(!pro_monitor_sync(5000,500,4000));
    assert(!pro_monitor_sync(2500,500,4));
    assert(!pro_monitor_sync(2500,10001,4000));
    assert((pro_monitor_sync(2500,500,8)&65535) == 4);
    assert(pro_monitor_desqueeze(1081,200) == ((270u<<16) | 540));
    assert(!pro_monitor_desqueeze(63,100));
    assert(pro_monitor_breath(1024,4500) == 4399);
    assert(!pro_monitor_breath(0,4095));
    assert(pro_monitor_tstop(70,505) == 99);
    assert(!pro_monitor_tstop(2001,1));
    assert(!pro_monitor_tstop(2000,1001));
    for (unsigned f = 1; f <= 2000; f += 7) {
        for (unsigned tr = 1; tr <= 1000; ++tr) {
            unsigned t = pro_monitor_tstop(f,tr);
            uint64_t a = 2*t-1, b = 2*t+1, v = 4000ull*f*f;
            assert(a*a*tr <= v && v < b*b*tr);
        }
    }
}

static void scopes(void) {
    ProMonitorScope s = {0};
    unsigned last_zone = 0, last_aim = 12;
    for (unsigned y = 0; y < 256; ++y) {
        uint32_t r = pro_monitor_scope(&s,y%4,y,y,64*(y%4));
        unsigned z = (r>>8)&255, aim = r>>16;
        assert(z >= last_zone && z <= 12 && aim <= last_aim);
        assert((r&255) == y*10/256 && pro_monitor_false_rgb(r&255) <= 0xffffff);
        last_zone = z;
        last_aim = aim;
    }
    assert(s.wave == 65535 && s.vector == 65535 && s.peak == 255);
    for (unsigned i = 0; i < 4; ++i) assert(s.hist[i] == 64);
    s.hist[0] = 65535;
    pro_monitor_scope(&s,0,35,0,0);
    assert(s.hist[0] == 65535);
    assert(pro_monitor_scope(&s,4,0,0,0) == UINT32_MAX);
    assert(pro_monitor_scope(NULL,0,0,0,0) == UINT32_MAX);
    assert(pro_monitor_false_rgb(10) == UINT32_MAX);
}

static void preview(void) {
    uint8_t luma[13*7];
    uint32_t rows[6] = {0};
    for (unsigned i = 0; i < sizeof luma; ++i) luma[i] = i;
    for (unsigned z = 100; z <= 800; ++z) {
        assert(pro_monitor_pip(luma,13,7,z,rows+1));
        assert(!rows[0] && !rows[5]);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < 4; ++x) {
                unsigned sx = (unsigned)(13*(0.5 + (x-1.5)*25.0/z));
                unsigned sy = (unsigned)(7*(0.5 + (y-1.5)*25.0/z));
                assert(((rows[1+y] >> (8*x)) & 255) == sy*13+sx);
            }
    }
    assert(!pro_monitor_pip(NULL,13,7,140,rows));
    assert(!pro_monitor_pip(luma,13,0,200,rows));
    assert(!pro_monitor_pip(luma,13,7,99,rows));
    assert(!pro_monitor_pip(luma,13,7,801,rows));
    for (unsigned x = 0; x < 13; ++x) {
        assert(pro_monitor_keystone_x(4,x,6,13,7) == x);
        assert(pro_monitor_keystone_x(4,x,1,13,7) == pro_monitor_keystone_x(-4,x,5,13,7));
        assert(pro_monitor_keystone_x(-4,x,6,13,7) >= 4);
        assert(pro_monitor_keystone_x(-4,x,6,13,7) <= 8);
    }
    assert(pro_monitor_keystone_x(7,0,0,13,7) == UINT32_MAX);
    assert(pro_monitor_keystone_x(1,0,0,1,1) == UINT32_MAX);
    assert(pro_monitor_keystone_x(0,65534,0,65535,65535) == 65534);
    assert(pro_monitor_guide(-32768,0,65535) == 15);
    assert(pro_monitor_steady(4,-1,1,2) == 4);
    assert(pro_monitor_steady(4,-32768,-32768,65535) == 0);
    for (unsigned m = 0; m <= 255; ++m) {
        for (unsigned i = 0; i < 16; ++i) luma[i] = i%2 ? m : 0;
        uint32_t score = pro_monitor_eye(luma);
        assert((score&255) == m/2 && ((score>>8)&255) == 255-m);
        assert((score>>16) == (m < 16));
    }
}

static void ring(void) {
    uint32_t o[4];
    assert(pro_monitor_ring(0,65536,0,o) == UINT32_MAX);
    assert(pro_monitor_ring(UINT32_MAX,UINT32_MAX,0,o) == UINT32_MAX);
    assert(pro_monitor_ring(4097,16383,0,o) == UINT32_MAX);
    for (unsigned cap = 2; cap <= 31; ++cap) {
        uint32_t wr = 0, oldest = 0, count = 0;
        for (unsigned i = 0; i < cap*4; ++i) {
            assert(pro_monitor_ring(4097,8192*cap,i,o) == count);
            assert(o[0] == 8192 && o[1] == cap);
            assert(o[2] == wr*8192 && o[3] == oldest*8192);
            if (++wr == cap) wr = 0;
            if (count < cap-1) ++count;
            else if (++oldest == cap) oldest = 0;
        }
    }
    assert(pro_monitor_ring(1,UINT32_MAX,UINT32_MAX,o) == 1023);
    assert(o[1] == 1024 && o[2] == 1023*4096 && !o[3]);
}

int main(void) {
    uint32_t d[10];
    assert(!pro_trial_monitor(1,NULL));
    assert(!pro_trial_monitor(0,d) && !pro_trial_monitor(9,d) && !pro_trial_monitor(UINT32_MAX,d));
    for (unsigned i = 1; i <= 8; ++i) {
        memset(d,0xa5,sizeof d);
        assert(pro_trial_monitor(i,d+1) == 1);
        assert(d[0] == 0xa5a5a5a5 && d[9] == d[0]);
        printf("monitor %u",i);
        for (unsigned j = 1; j <= 8; ++j) printf(" %08x",d[j]);
        putchar('\n');
    }
    exposure();
    scopes();
    preview();
    ring();
    puts("Monitor timing, optics, scopes, preview tiles, motion, eye detail and ring passed");
}

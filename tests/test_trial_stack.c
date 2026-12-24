/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_stack_ops.h"
#include <assert.h>
#include <stdio.h>

static void translations(void) {
    for (int y = -2; y <= 2; y += 2) {
        for (int x = -2; x <= 2; x += 2) {
            ProStackTile tile = {.ref={300,500,650,1200}};
            uint16_t window[48] = {0}, output[4];
            unsigned base = 8*(y+2)+x+2;
            for (unsigned i = 0; i < 4; ++i)
                window[base+8*(i/2)+(i&1)] = tile.ref[i] + (i == 3 ? 40 : 2);
            ProStackShift shift;
            pro_stack_register_tile(&tile,window,8,10,&shift);
            assert(shift.x == x && shift.y == y && tile.rejected == 1);
            pro_stack_linear(&tile,output);
            for (unsigned i = 0; i < 4; ++i)
                assert(output[i] == tile.ref[i] + (i == 3 ? 0 : 2));
        }
    }
}

int main(void) {
    uint32_t d[10] = {0x55555555,0,0,0,0,0,0,0,0,0xaaaaaaaa};
    assert(!pro_trial_stack(0,d+1) && !pro_trial_stack(9,d+1));
    assert(!pro_trial_stack(1,0) && !pro_trial_stack(UINT32_MAX,d+1));
    int failed = 0;
    for (unsigned i = 1; i <= 8; ++i) {
        unsigned ok = pro_trial_stack(i,d+1);
        printf("Stack %u %s",i,ok ? "passed" : "failed");
        for (unsigned j = 1; j <= 8; ++j) printf(" %u", d[j]);
        putchar('\n');
        failed |= !ok;
        assert(d[0] == 0x55555555 && d[9] == 0xaaaaaaaa);
    }
    ProStackShot shot;
    assert(!pro_stack_bracket(0,2,0,&shot) && !pro_stack_bracket(0,1,2,&shot));
    assert(!pro_stack_bracket(24,2,3,&shot));
    const unsigned cycle[] = {0,1,3,2};
    for (unsigned k = 0; k < 24; ++k) {
        assert(pro_stack_bracket(k,2,3,&shot));
        assert(2*shot.y + shot.x == (int)cycle[k%4]);
    }
    ProStackRGB rgb = {.ref={90,200,350}};
    const uint16_t tap[] = {90,212,0,202,900,0};
    uint16_t out[3];
    pro_stack_drop(&rgb,tap,3,1,1,12);
    pro_stack_rgb(&rgb,out);
    assert(rgb.rejected == 1 && out[0]==90 && out[1]==207 && out[2]==350);
    assert(pro_stack_trail(65000,1000,0,256)==65000);
    assert(pro_stack_trail(500,20,40,0)==0);
    translations();
    return failed;
}

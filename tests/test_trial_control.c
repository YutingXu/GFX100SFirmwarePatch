/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pro_trial.h"
#include "pro_control_ops.h"

static void trigger_and_focus(void) {
    ProTrap s={0};
    for (unsigned i=0;i<20;++i) {
        assert(!pro_trap_update(&s,10,20,0));
        assert(!pro_trap_update(&s,80,20,1));
        assert(!pro_trap_update(&s,20,3,1));
    }
    assert(!pro_trap_update(&s,10,20,1) && !pro_trap_update(&s,30,22,1));
    assert(pro_trap_update(&s,25,28,1));
    for (unsigned i=0;i<50;++i) assert(!pro_trap_update(&s,10,20,1));
    assert(!pro_trap_update(&s,0,20,1) && s.latched);
    assert(!pro_trap_update(&s,0,20,1) && !s.latched);
    for (int x=110;x<=310;x+=5) {
        for (int target=0;target<=500;target+=3) {
            int y=pro_focus_next(x,target,110,310,17,1,0);
            assert(y>=110 && y<=310 && y>=x-17 && y<=x+17);
            if (target>=x) assert(y>=x && y<=target);
            if (target<x) assert(y<=x && y>=target);
        }
    }
    assert(pro_focus_next(40,280,50,200,17,1,0)==-1);
    assert(pro_focus_next(140,100,50,200,0,1,0)==-1);
}

static void controls(void) {
    for (int e=-3;e<=3;++e) for (int s=-3;s<=3;++s) {
        ProDials d={0};
        assert(pro_dial_update(&d,0,e) && pro_dial_update(&d,1,s));
        assert(!pro_dial_update(&d,2,1) && !pro_dial_update(&d,1,INT32_MAX));
        assert(d.exposure==e && d.shadows==s);
        unsigned prev=0;
        for (unsigned x=0;x<1024;++x) {
            unsigned value=pro_dial_luma(&d,x);
            assert(value>=prev && value<=1023);
            prev=value;
        }
    }
    uint8_t blank[49]={0};
    assert(pro_star_width(blank,0)==UINT32_MAX);
    blank[24]=255;
    assert(pro_star_width(blank,0)==UINT32_MAX);
    blank[24]=40;
    assert(pro_star_width(blank,0)==0);
    uint32_t widths[]={0,1,2,3};
    assert(pro_star_pick(widths,4)==-1);
    widths[0]=4;
    assert(pro_star_pick(widths,4)==1);
    widths[2]=1;
    assert(pro_star_pick(widths,4)==-1);
    assert(!pro_flash_window(100,40,50,UINT32_MAX,0));
    assert(pro_flash_window(100,40,50,50,0));
    ProRecipe r={-4,4,9,3};
    uint8_t rgb[]={0,128,255};
    assert(pro_recipe_apply(&r,rgb));
    assert(rgb[0]==0 && rgb[1]==128 && rgb[2]==255);
    r.warmth=10;
    assert(!pro_recipe_apply(&r,rgb) && rgb[0]==0);
}

int main(void) {
    uint32_t d[10]={0x1234,[9]=0x5678};
    assert(!pro_trial_control(1,NULL) && !pro_trial_control(0,d) && !pro_trial_control(9,d));
    for (unsigned i=1;i<=8;++i) {
        memset(d+1,0,8*sizeof *d);
        unsigned ok=pro_trial_control(i,d+1);
        printf("control %u result %u\n",i,ok);
        assert(ok && d[0]==0x1234 && d[9]==0x5678);
    }
    trigger_and_focus();
    controls();
}

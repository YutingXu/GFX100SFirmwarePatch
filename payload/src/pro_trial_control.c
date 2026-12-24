/* SPDX-License-Identifier: GPL-2.0-only
 * Exercise the controls against local input sequences. No lens, button or
 * shutter command leaves the test. */
#include "pro_trial.h"
#include "pro_control_ops.h"
#include "pro_fn_bulb_snap.h"

static unsigned trap(uint32_t *d) {
    static const uint8_t sequence[]={18,1,35,80,20,21,19,17,20,2,0,16,19,22};
    ProTrap s={0};
    for (unsigned i=0;i<sizeof sequence;++i)
        d[0]|=pro_trap_update(&s,sequence[i],32,1)<<i;
    d[1]=s.latched;
    return d[0]==((1u<<6)|(1u<<13)) && d[1];
}

static unsigned rack(uint32_t *d) {
    int pos=150;
    for (unsigned i=0;i<5;++i) {
        pos=pro_focus_next(pos,i<3 ? 400 : 5,105,275,80,1,0);
        if (pos<0) return 0;
        d[i]=pos;
    }
    d[5]=pro_focus_next(pos,150,105,275,80,0,0)==-1;
    d[6]=pro_focus_next(pos,150,105,275,80,1,1)==-1;
    return d[0]==230 && d[1]==275 && d[2]==275 && d[3]==195 && d[4]==115 && d[5] && d[6];
}

static unsigned bulb(uint32_t *d) {
    ProBulbTimer timer;
    ProBulbCmd cmd;
    gfx_pro_bulb_init(&timer,1,2,0);
    if (!gfx_pro_bulb_start(&timer,&cmd) || cmd.shutter_open) return 0;
    gfx_pro_bulb_tick_ms(&timer,2000,&cmd);
    d[0]=cmd.cmd_type;
    gfx_pro_bulb_tick_ms(&timer,999,&cmd);
    d[1]=timer.remaining_ms;
    gfx_pro_bulb_tick_ms(&timer,1,&cmd);
    d[2]=cmd.cmd_type;
    gfx_pro_bulb_init(&timer,59940,0,0);
    if (!gfx_pro_bulb_start(&timer,&cmd) || !cmd.shutter_open) return 0;
    d[3]=timer.remaining_ms;
    d[4]=gfx_pro_bulb_cancel(&timer,&cmd);
    d[5]=cmd.cmd_type;
    return d[0]==BULB_CMD_OPEN_SHUTTER && d[1]==1 && d[2]==BULB_CMD_CLOSE_SHUTTER &&
        d[3]==59940000 && d[4] && d[5]==BULB_CMD_CLOSE_SHUTTER && !cmd.shutter_open;
}

static unsigned recall(uint32_t *d) {
    ProRecall s={0};
    ProShooting actual={100,80,125},preset={1600,28,500};
    const uint8_t events[]={3,3,1,3,2,3,2}; /* held | valid<<1 */
    for (unsigned i=0;i<sizeof events;++i) {
        pro_recall_update(&s,&actual,&preset,events[i]&1,events[i]&2);
        d[i]=actual.iso;
        if (actual.aperture10!=(s.held ? 28 : 80) || actual.speed!=(s.held ? 500 : 125)) return 0;
    }
    return d[0]==1600 && d[1]==1600 && d[2]==100 && d[3]==100 &&
           d[4]==100 && d[5]==1600 && d[6]==100 && !s.held;
}

static unsigned dual(uint32_t *d) {
    ProDials s={0};
    d[0]=pro_dial_luma(&s,128);
    pro_dial_update(&s,0,3);
    d[1]=pro_dial_luma(&s,128);
    pro_dial_update(&s,1,2);
    d[2]=pro_dial_luma(&s,128);
    d[3]=pro_dial_luma(&s,0);
    d[4]=pro_dial_luma(&s,896);
    return d[0]==128 && d[1]==256 && d[2]==351 && !d[3] && d[4]==1023 &&
           s.exposure==3 && s.shadows==2;
}

static unsigned star(uint32_t *d) {
    uint8_t img[49];
    for (unsigned i=0;i<49;++i) img[i]=10;
    d[5]=pro_star_width(img,10);
    for (unsigned i=0;i<5;++i) {
        /* Centered profiles with constant flux and known variance. */
        unsigned wing=10*(i>2 ? i-1 : 3-i);
        img[24]=210-4*wing;
        img[23]=img[25]=img[17]=img[31]=10+wing;
        d[i]=pro_star_width(img,10);
    }
    d[6]=pro_star_pick(d,5);
    return d[0]==153 && d[1]==102 && d[2]==51 && d[3]==102 && d[4]==153 &&
           d[5]==UINT32_MAX && d[6]==2;
}

static unsigned snap(uint32_t *d) {
    ProSnapConfig cfg={50,80,36,400,0,1000,50,SNAP_PRESET_HYPER,1};
    ProSnapResult result;
    if (!gfx_pro_snap_compute(&cfg,&result)) return 0;
    d[0]=result.hyperfocal_mm;
    d[1]=result.dof_near_mm;
    d[2]=result.dof_far_mm;
    d[3]=result.spi0_target_pos;
    return result.is_hyperfocal && result.snap_dist_mm==d[0] && d[0]==8731 &&
           d[1]>4300 && d[1]<4400 && d[2]==UINT32_MAX && d[3]==46;
}

static unsigned flash(uint32_t *d) {
    d[0]=pro_flash_window(8000,5000,5500,1500,0);
    d[1]=pro_flash_window(8000,5000,4000,1500,0);
    d[2]=pro_flash_window(8000,5000,7000,1500,0);
    d[3]=pro_flash_window(8000,5000,5500,1500,1);
    return d[0] && !d[1] && !d[2] && !d[3];
}

uint32_t pro_trial_control(uint32_t opt,uint32_t *d) {
    if (!d) return 0;
    switch (opt) {
        case 1: return trap(d);
        case 2: return rack(d);
        case 3: return bulb(d);
        case 4: return recall(d);
        case 5: return dual(d);
        case 6: return star(d);
        case 7: return snap(d);
        case 8: return flash(d);
        default:return 0;
    }
}

/* SPDX-License-Identifier: GPL-3.0-only */
#include "pro_af_follow.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>

static AfTrack track;
static AfDecision out;
static AfFrame frame = {.mode=3, .ax=1000, .ay=1000};
static void step(uint32_t time, int count, int state, int picked) {
    frame.ms = time;
    frame.count = count;
    gfx_af_follow(&track, &frame, &out);
    assert(out.state == state && out.picked == picked);
}
static void tracking(void) {
    frame.boxes[0] = (AfBox){1000,1000,320,320,650};
    frame.boxes[1] = (AfBox){1780,1000,320,320,990};
    step(0,2,AF_PENDING,1);
    uint32_t first = out.serial;
    frame.boxes[0].x = 1100;
    step(40,2,AF_LOCKED,1);
    assert(out.next_x == 1200);
    step(40,2,AF_STALE,0);
    step(35,2,AF_STALE,0);
    step(80,0,AF_COAST,0);
    assert(out.x == 1200);
    frame.boxes[0].x = 1300;
    step(120,2,AF_PENDING,1);
    step(160,2,AF_LOCKED,1);
    assert(out.serial == first);
    frame.boxes[1] = frame.boxes[0];
    step(200,2,AF_COAST,0); /* exact tie */
    frame.boxes[1].x = frame.ax = 3200;
    frame.override = 1;
    step(240,2,AF_PENDING,2);
    assert(out.serial != first);
    frame.override = 0;
    step(280,2,AF_LOCKED,2);
    step(480,0,AF_IDLE,0);
    frame.mode = 4;
    step(520,2,AF_PENDING,2);
    frame.mode = 2;
    step(560,2,AF_IDLE,0);
    frame.mode = 3;
    step(UINT32_MAX-10,2,AF_PENDING,2);
    step(20,2,AF_LOCKED,2);
    step(60,9,AF_IDLE,0);
    frame.boxes[0].x = INT_MIN;
    step(100,1,AF_IDLE,0);
}

static void driving(void) {
    AfDrive d = {0};
    AfDecision a = {.ms=10,.serial=7,.state=AF_LOCKED,.picked=1};
    AfFocus f = {10,7,2000,640,0,4000,160,4,1,1,1,0};
    int32_t goal = -1;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_MOVE && goal==2160);
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    a.ms=f.ms=11;
    f.ready=0;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    a.ms=f.ms=12;
    a.state=AF_COAST;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_STOP);
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    a.state=AF_LOCKED;
    f.ready=1;
    a.ms=f.ms=11; /* Delayed pre-loss feedback */
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    f.position=3990;
    a.ms=f.ms=40;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_MOVE && goal==4000);
    f.error=-120;
    f.position=4000;
    a.ms=f.ms=80;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    a.ms=f.ms=120;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_MOVE && goal==3880);
    f.ready=0; f.confirmed=1;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_STOP);
    f.ready=1; f.confirmed=0;
    f.ms=160;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    a.ms=160; f.serial=8;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    f.serial=7; f.error=INT_MIN;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    f.error=4;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
    a.ms=f.ms=180; f.error=-200;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_MOVE && goal==3840);
    a.ms=f.ms=190; f.enabled=0;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_STOP);
    a.ms=f.ms=200; f.error=200; f.enabled=0;
    assert(gfx_af_drive(&d,&a,&f,&goal)==AF_NO_MOVE);
}
int main(void) { tracking(); driving(); puts("follow and drive OK"); }

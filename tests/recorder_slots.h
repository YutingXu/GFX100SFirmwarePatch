/* SPDX-License-Identifier: GPL-2.0-only
 * Optional linked replay. Use the two actual resolution hooks from the
 * build, with a private guest and controlled recorder lifetime. */
#ifndef RECORDER_SLOTS_H
#define RECORDER_SLOTS_H

typedef struct {
    uint32_t base, size, stage, plan, bind, source, commit, width_patch, height_patch;
} RecorderSlot;
static RecorderSlot linked;
static unsigned linked_frames, linked_active;
static ProGateSource route;

static void load_recorder_slot(void) {
    const char *name=getenv("GFX_OPEN_GATE_IMAGE");
    if (!name) return;
    FILE *f=fopen(name,"rb");
    assert(f && fread(&linked,sizeof linked,1,f)==1);
    assert(linked.base==0xe80000 || linked.base==0xf80000);
    assert(linked.size && linked.size<=0x80000);
    static unsigned char data[0x80000];
    assert(fread(data,linked.size,1,f)==1);
    check(uc_mem_write(cpu,linked.base,data,linked.size));
    assert(fread(data,0x1c00,1,f)==1 && fgetc(f)==EOF && !fclose(f));
    check(uc_mem_write(cpu,0x898000,data,0x1c00));
    store(0x898ff8,linked.base==0xe80000 ? 0x899000 : 0x899400,4);
    assert(word(0x12daed4)==0xe52db004 && word(0x12db044)==0xe52db004);
    store(0x12daed4,linked.width_patch,4);
    store(0x12db044,linked.height_patch,4);
    check(uc_ctl_flush_tb(cpu));
}

static void prepare_linked_job(const ProGatePlan *expected) {
    if (!linked.base || !expected) return;
    assert(!linked_active);
    assert(call(linked.stage,expected->selection,expected->active_field,0,0)==1);
    ProGatePlan computed;
    check(uc_mem_read(cpu,linked.plan,&computed,sizeof computed));
    assert(!memcmp(&computed,expected,sizeof computed));
}

static void bind_linked_job(const MovieStartup *startup, const ProGateOutput *output) {
    if (!linked.base) return;
    enum { RAW_COPY=0x04310000, OUTPUT_COPY=0x04311000, ROW=0x028dc99c+29*64 };
    check(uc_mem_write(cpu,RAW_COPY,startup,sizeof *startup));
    check(uc_mem_write(cpu,OUTPUT_COPY,output,sizeof *output));
    assert(call(linked.bind,RAW_COPY,ROW,OUTPUT_COPY,0)==1);
    assert(call(linked.commit,0x406,31+output->selection,0,0)==3);
    enum { ROUTE_COPY=0x04312000 };
    assert(!call(linked.source,ROUTE_COPY,114,ROW,0));
    assert(call(linked.source,ROUTE_COPY,91,ROW,0)==1);
    check(uc_mem_read(cpu,ROUTE_COPY,&route,sizeof route));
    assert(route.request==161 && route.row_request==91);
    assert(route.geometry_id==30 && !route.coordinate_selector);
    linked_active=1;
}

static void finish_linked_job(void) {
    if (!linked_active) return;
    assert(word(UHD_WIDTH)==3840 && word(UHD_HEIGHT)==2160);
    call(linked.commit,0x406,0,0,0);
    assert(call(0x12daed4,8,2,0,0)==3840);
    assert(call(0x12db044,8,2,0,0)==2160);
    linked_active=0;
    memset(&route,0,sizeof route);
    ++linked_frames;
}
#endif

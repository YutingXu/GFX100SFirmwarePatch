/* SPDX-License-Identifier: GPL-2.0-only
 * Exercise the same planning functions as Playback, wake and USB. No device
 * call, mount, mode switch or transfer takes place. All state is private. */
#include "pro_trial.h"
#include "pro_stock_boot_math_turbo.h"
#include "pro_playback_fs_accel.h"
#include "pro_usb_mtp_fast.h"

static uint32_t wake(uint32_t *d) {
    static const uint8_t catalog[2048]={0x17,0x04,0x19,0x96};
    const ProLensIdentity id={12,34,1,2,1};
    ProLensWakeCache cache;
    pro_lens_wake_cache_init(&cache);
    d[0]=pro_lens_wake_cache_commit(&cache,&id,catalog,sizeof catalog,0);
    d[1]=pro_lens_wake_cache_try_reuse(&cache,&id,catalog,sizeof catalog,1,0);
    d[2]=cache.catalog_bytes;
    pro_lens_wake_cache_invalidate_on_detach(&cache);
    d[3]=pro_lens_wake_cache_try_reuse(&cache,&id,catalog,sizeof catalog,1,0);
    d[4]=cache.mount_bounce_count;
    d[5]=pro_lens_wake_cache_commit(&cache,&id,catalog,sizeof catalog-1,0);
    return d[0]==1 && d[1]==1 && d[2]==2048 && !d[3] && d[4]==1 && !d[5];
}

static uint32_t geometry(uint32_t *d) {
    GfxProUsbLiveViewGeom g;
    const uint32_t sizes[5]={320|(240u<<16),640|(480u<<16),1920|(1080u<<16),
                             1600|(1200u<<16),3840|(2160u<<16)};
    for (unsigned i=0;i<5;++i) {
        if (!gfx_pro_usb_resolve_lv_geom(i,&g)) return 0;
        d[i]=g.width|((uint32_t)g.height<<16);
        if (d[i]!=sizes[i] || g.fps!=(i==0 || i==4 ? 30 : 60)) return 0;
    }
    d[5]=gfx_pro_mtp_dcfg_value(0);
    d[6]=gfx_pro_mtp_dcfg_value(1);
    d[7]=gfx_pro_mtp_dcfg_value(2);
    return !gfx_pro_usb_resolve_lv_geom(5,&g) && d[5]==0x420004 && d[6]==0x5e0004 && d[7]==d[5];
}

static uint32_t file_transfer(uint32_t *d) {
    GfxProMtpPingPong pp;
    GfxProDwc3Trb trb[3];
    /* The addresses below are numbers carried in private descriptors.
     * There are no I/O callbacks and no real data buffers. */
    if (gfx_pro_mtp_pp_init(&pp,4096,8192,64,1024,2036,0x1009,1)) return 0;
    for (unsigned i=0;i<2;++i) {
        uint32_t n=0,slot=2;
        uint64_t pos=0;
        int32_t chosen=gfx_pro_mtp_pp_next_sd_read(&pp,&pos,&n);
        if (chosen!=(int32_t)i || pos!=i*1024u || n!=(i ? 1012u:1024u)) return 0;
        gfx_pro_mtp_pp_sd_done(&pp,i,n);
        d[3*i]=gfx_pro_mtp_pp_next_usb_trbs(&pp,trb,&slot);
        if (d[3*i]!=2 || slot!=i) return 0;
        d[3*i+1]=trb[0].size;
        d[3*i+2]=trb[1].size;
        gfx_pro_mtp_pp_usb_done(&pp,i);
    }
    d[6]=gfx_pro_mtp_pp_is_complete(&pp);
    d[7]=(uint32_t)pp.usb_queued_bytes;
    return d[1]==12 && d[2]==1024 && d[4]==1012 && !d[5] && d[6]==1 && d[7]==2036;
}

static uint32_t storage(uint32_t *d) {
    ProFsCachePlan p;
    for (unsigned i=0;i<2;++i) {
        if (gfx_pro_fs_cache_plan_build(i,128,64,32768,4096,0x210000,&p)) return 0;
        d[4*i]=p.fat_pool_bytes; d[4*i+1]=p.dir_pool_bytes;
        d[4*i+2]=p.total_pool_bytes; d[4*i+3]=p.preserve_sync_close;
        if (p.slot_index!=i || p.fat_pool_bytes!=1051180 || p.dir_pool_bytes!=1049896 ||
            p.total_pool_bytes!=2101120 || !p.preserve_sync_close) return 0;
        if (gfx_pro_fs_cache_plan_build(i,128,64,32768,4096,2101119,&p)!=-7) return 0;
    }
    return 1;
}

static uint32_t focus(uint32_t *d) {
    static const ProPbFocusMeta centered={.valid=1,.img_w=11648,.img_h=8736};
    static const ProPbFocusMeta edge={.valid=1,.img_w=11648,.img_h=8736,
        .has_focus_pixel=1,.focus_x=11500,.focus_y=12};
    static const ProPbFocusMeta face={.valid=1,.img_w=11648,.img_h=8736,
        .has_focus_pixel=1,.focus_x=200,.focus_y=50,.face_count=1,
        .boxes={{.left=1000,.top=2000,.right=1400,.bottom=2400}}};
    gfx_pro_play_compute_1to1_roi(&centered,1280,960,d,d+1);
    gfx_pro_play_compute_1to1_roi(&edge,1280,960,d+2,d+3);
    gfx_pro_play_compute_1to1_roi(&face,1280,960,d+4,d+5);
    /* The decoder rounds the nominal y origin 1720 down to a 16-pixel MCU. */
    return d[0]==5184 && d[1]==3888 && d[2]==10368 && d[3]==0 && d[4]==560 && d[5]==1712;
}

uint32_t pro_trial_system(uint32_t option, uint32_t *d) {
    if (!d) return 0;
    switch (option) {
        case 1: return wake(d);
        case 2: return geometry(d);
        case 3: return file_transfer(d);
        case 4: return storage(d);
        case 5: return focus(d);
        default: return 0;
    }
}

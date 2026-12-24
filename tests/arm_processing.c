/* SPDX-License-Identifier: GPL-2.0-only
 * Test-only entrypoint. Runs in a temporary ARM build, never on the camera.
 * A nonzero return is the source line of the first failed assertion. */
#include "pro_clarity_async.h"
#include "pro_extended_iq.h"
#include "pro_hdr_heif_neon.h"
#include "pro_still_export.h"
#include "pro_stock_boot_math_turbo.h"
#include "pro_usb_mtp_fast.h"
#define REQUIRE(condition) do { if (!(condition)) return __LINE__; } while (0)
extern const u8 hlg_cfg[], hlg_item[], pq_cfg[], pq_item[];
extern const u32 hlg_cfg_len, hlg_item_len, pq_cfg_len, pq_item_len;

/* Raw address arguments point into private guest RAM provided by arm_wiring. */
u32 test_arm_hdr_grid(const u16 *grid, u8 *codes, u8 *jpeg) {
    enum { N=1456*1092 };
    ProUhdrSource src={{42,7,11648,8736},grid,N*2,1456*2,4096,8};
    ProUhdrMap map;
    return gfx_pro_uhdr_prepare(&src,codes,N,jpeg,N*2,&map);
}

static int32_t submit_read(uint32_t slot, uint64_t off, uint32_t n, uint64_t pa, void *ctx) {
    (void)ctx;
    return off != 1024*slot || n != (slot ? 1012u : 1024u) || pa != 4096*(slot+1);
}
static int32_t submit_usb(uint32_t slot, const GfxProDwc3Trb *trb, uint32_t n, void *ctx) {
    (void)ctx;
    return n != 2 || trb[0].size != (slot ? 1012u : 12u) || trb[1].size != (slot ? 0u : 1024u);
}

uint32_t test_arm_processing(void) {
    ProClarityAsyncState st;
    REQUIRE(pro_clarity_async_init(&st,PRO_CLARITY_UPPER_BASE,PRO_CLARITY_SLOT_BYTES) == 1);
    for (uint32_t id = 1; id <= 64; ++id) {
        REQUIRE(!pro_clarity_acquire_slot(&st,id,1,0));
        REQUIRE(!pro_clarity_hook_early_unlock(&st,1,0,id));
        REQUIRE(!pro_clarity_mark_slot_running(&st,0,id));
        REQUIRE(pro_clarity_release_slot(&st,0,id-1) == PRO_CLARITY_ERR_CONFLICT);
        REQUIRE(pro_clarity_hook_early_unlock(&st,1,0,id));
        REQUIRE(!pro_clarity_release_slot(&st,0,id));
    }
    REQUIRE(st.stat_async_completed == 64);
    uint8_t hdr[256], sdr[256], gray[4], primary[1024], gain[1024], out[4096];
    UltraHdrGainMapMeta meta;
    for (unsigned i=0; i<256; ++i) { hdr[i]=124; sdr[i]=60; }
    REQUIRE(gfx_ultrahdr_compute_gainmap_y_1_8(hdr,sdr,16,16,gray,4,&meta)==4);
    REQUIRE(gray[0]==85 && gray[3]==85);
    uint32_t pn=gfx_ultrahdr_encode_gray_jpeg(sdr,16,16,primary,sizeof primary);
    uint32_t gn=gfx_ultrahdr_encode_gray_jpeg(gray,2,2,gain,sizeof gain);
    REQUIRE(pn && gn);
    uint32_t n=gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,out,sizeof out);
    REQUIRE(n>pn+gn && out[0]==255 && out[1]==216 && out[n-2]==255 && out[n-1]==217);
    REQUIRE(!gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,out,n-1));
    const uint16_t light[4]={1024,2048,4096,8192};
    ProUhdrSource source={{1,2,16,16},light,sizeof light,4,1024,8};
    ProUhdrMap map;
    REQUIRE(gfx_pro_uhdr_prepare(&source,gray,sizeof gray,gain,sizeof gain,&map));
    REQUIRE(gray[0]==0 && gray[1]==85 && gray[2]==170 && gray[3]==255);
    ProUhdrFragment parts[]={{primary,1},{primary+1,pn-2},{primary+pn-1,1}};
    n=gfx_pro_uhdr_finish(&source.frame,&map,parts,3,out,sizeof out);
    REQUIRE(n>pn+map.length && out[0]==255 && out[1]==216 && out[n-2]==255 && out[n-1]==217);
    ProStillInput input={source.frame,{primary,pn},&map,0};
    ProStillFile files[2];
    REQUIRE(pro_still_export(&input,PRO_RAWCONV_EXPORT_STD_JPG,0,0,0,files)==1);
    REQUIRE(files[0].bytes.data==primary && !files[1].bytes.data);
    REQUIRE(pro_still_export(&input,PRO_RAWCONV_EXPORT_ULTRAHDR,1,out,sizeof out,files)==2);
    REQUIRE(files[0].bytes.length==n && files[1].bytes.data==primary && files[1].bytes.length==pn);
    REQUIRE(!pro_still_export(&input,PRO_RAWCONV_EXPORT_ULTRAHDR,1,out,n-1,files));
    REQUIRE(!files[0].bytes.length && !files[1].bytes.length);
    REQUIRE(!pro_still_export(&input,PRO_RAWCONV_EXPORT_HLG_HIF,0,out,sizeof out,files));
    REQUIRE(!pro_still_export(&input,PRO_RAWCONV_EXPORT_HLG_HIF|PRO_RAWCONV_EXPORT_ULTRAHDR,0,out,sizeof out,files));
    source.frame.render_id++;
    REQUIRE(!gfx_pro_uhdr_finish(&source.frame,&map,parts,3,out,sizeof out));

    const u16 ramp[]={0,0,0,655,655,655,65535,65535,65535,65535,65535,65535};
    u16 y[4],uv[2];
    REQUIRE(gfx_neon_linear16_to_hlg10_p010(ramp,2,2,65535,y,uv)==4);
    REQUIRE(!y[0] && y[3]==65472 && uv[0]==32768 && uv[1]==32768);
    REQUIRE(gfx_linear16_to_pq10_p010(ramp,2,2,y,uv)==4);
    REQUIRE(!y[0] && (y[1]>>6)==520 && y[3]==65472 && uv[0]==32768 && uv[1]==32768);
    input.frame.width=128;
    input.frame.height=96;
    input.sdr=(ProUhdrFragment){0};
    ProUhdrFragment tiles[4]={{hlg_item,hlg_item_len}};
    ProStillHevc h={input.frame,PRO_RAWCONV_EXPORT_HLG_HIF,{hlg_cfg,hlg_cfg_len},tiles,1,128,96};
    input.hevc=&h;
    REQUIRE(pro_still_export(&input,h.mode,0,out,sizeof out,files)==1);
    REQUIRE(files[0].bytes.length==258+hlg_cfg_len+hlg_item_len);
    REQUIRE(!pro_still_export(&input,PRO_RAWCONV_EXPORT_PQ_HIF,0,out,sizeof out,files));
    /* Changing the container label cannot change the encoded SPS. */
    h.mode=PRO_RAWCONV_EXPORT_PQ_HIF;
    REQUIRE(!pro_still_export(&input,h.mode,0,out,sizeof out,files));
    h.mode=PRO_RAWCONV_EXPORT_HLG_HIF;
    h.tile_width=130;
    REQUIRE(!pro_still_export(&input,h.mode,0,out,sizeof out,files));
    tiles[0]=(ProUhdrFragment){pq_item,pq_item_len};
    h=(ProStillHevc){input.frame,PRO_RAWCONV_EXPORT_PQ_HIF,{pq_cfg,pq_cfg_len},tiles,1,128,96};
    REQUIRE(pro_still_export(&input,h.mode,0,out,sizeof out,files)==1);
    REQUIRE(files[0].bytes.length==258+pq_cfg_len+pq_item_len);
    REQUIRE(!pro_still_export(&input,h.mode,1,out,sizeof out,files));
    uint8_t flat[128*96];
    for (u32 j=0;j<sizeof flat;j++) flat[j]=96;
    u32 sdr_size=gfx_ultrahdr_encode_gray_jpeg(flat,128,96,primary,sizeof primary);
    REQUIRE(sdr_size);
    input.sdr=(ProUhdrFragment){primary,sdr_size};
    REQUIRE(pro_still_export(&input,h.mode,1,out,sizeof out,files)==2);
    REQUIRE(files[1].bytes.data==primary && files[1].bytes.length==sdr_size);
    input.sdr=(ProUhdrFragment){0};
    input.frame.width=h.frame.width=256;
    input.frame.height=h.frame.height=192;
    REQUIRE(!pro_still_export(&input,h.mode,0,out,sizeof out,files));
    for (u32 t=1;t<4;t++) tiles[t]=tiles[0];
    h.count=4;
    REQUIRE(pro_still_export(&input,h.mode,0,out,sizeof out,files)==1);
    REQUIRE(files[0].bytes.length==309+4*44+pq_cfg_len+4*pq_item_len);

    uint16_t rgb[3]={128,64,32};
    REQUIRE(!pro_iq_lift_3ev(rgb,3,-200));
    REQUIRE(pro_iq_lift_3ev(rgb,3,-300) && rgb[0]>1000 && rgb[0]<=1024);
    ProIqFrame f={primary,gain,16,16,48,sizeof primary,sizeof gain,hdr,sizeof hdr};
    ProIqGrid grid;
    for (unsigned i=0; i<768; ++i) primary[i]=32;
    for (unsigned i=0; i<256; ++i) hdr[i]=255;
    primary[408]=50;
    REQUIRE(pro_iq_render_rgb8(&f,0,0)==256 && gain[408]>32 && gain[408]<50);
    hdr[136]=0;
    REQUIRE(pro_iq_render_rgb8(&f,0,0)==256 && gain[408]==50);
    REQUIRE(pro_iq_render_rgb8(&f,255,&grid)==256 && gain[0]>32);

    ProLensWakeCache cache;
    ProLensIdentity id={12,34,1,2,1};
    pro_lens_wake_cache_init(&cache);
    for (unsigned i=0;i<2048;++i) out[i]=(uint8_t)i;
    REQUIRE(pro_lens_wake_cache_commit(&cache,&id,out,2048,0));
    REQUIRE(pro_lens_wake_cache_try_reuse(&cache,&id,out,2048,1,0));
    out[777]^=1;
    REQUIRE(!pro_lens_wake_cache_try_reuse(&cache,&id,out,2048,1,0));

    ProMtpFastEngine engine;
    ProMtpFastIoOps ops={.sd_read_submit=submit_read, .usb_tx_submit=submit_usb};
    REQUIRE(!gfx_pro_mtp_fast_begin(&engine,4096,8192,64,0,0,0,1024,2036,0x1009,1));
    REQUIRE(gfx_pro_mtp_fast_pump(&engine,&ops)==1);
    gfx_pro_mtp_fast_on_sd_done(&engine,0,1024,0,&ops);
    REQUIRE(engine.sd_in_flight[1] && engine.usb_in_flight[0]);
    gfx_pro_mtp_fast_on_sd_done(&engine,1,1012,0,&ops);
    gfx_pro_mtp_fast_on_usb_done(&engine,0,0,&ops);
    gfx_pro_mtp_fast_on_usb_done(&engine,1,0,&ops);
    REQUIRE(gfx_pro_mtp_fast_is_done(&engine) && engine.stats.total_bytes_sent==2036);
    REQUIRE(engine.stats.zlps_emitted==1 && engine.stats.overlap_events==1);
    return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Host: cc -Ipayload/src tests/test_still_processing.c payload/src/pro_clarity_async.c \
 *     payload/src/pro_hdr_heif_neon.c -o /tmp/still_processing
 * Optional concurrency test: add -DTEST_CLARITY_THREADS -pthread
 */
#include "pro_clarity_async.h"
#include "pro_hdr_heif_neon.h"
#include <assert.h>
#include <string.h>

static u32 menu = PRO_UHDR_MENU_VAL_ULTRA_HDR;
u32 gfx_pro_native_menus_get_jpeg_hdr(void) { return menu; }
u32 gfx_pro_native_menus_get_val(u32 id) { (void)id; return 0; }

static void test_clarity(void) {
    ProClarityYcDesc yc = {
        .pa_lo = 0x40000, .pa_hi = 1, .stride_bytes = 24576, .width_bytes = 23328,
        .height_lines = 8749, .total_bytes = 8749 * 24576, .flags = 0x01000000
    };
    ProClarityYcDesc base = yc;
    assert(pro_clarity_try_elide_lsize_resize(NULL, &yc, 11648, 8736, 1) == PRO_CLARITY_RESIZE_REQUIRED);
    assert(!memcmp(&yc, &base, sizeof(yc)));
    assert(pro_clarity_try_elide_lsize_resize(NULL, &yc, 11648, 8736, 0) == PRO_CLARITY_RESIZE_SKIP_CROP);
    assert(yc.pa_lo == base.pa_lo + 6 * 24576 + 16);
    assert(yc.total_bytes == 8736 * 24576 && yc.width_bytes == 23296 && yc.height_lines == 8736);
    assert(pro_clarity_try_elide_lsize_resize(NULL, &yc, 11648, 8736, 0) == PRO_CLARITY_RESIZE_SKIP_EXACT);
    yc = base;
    /* A horizontal crop alone has no room for the last full stride. */
    assert(pro_clarity_try_elide_lsize_resize(NULL, &yc, 11648, 8749, 0) == PRO_CLARITY_RESIZE_REQUIRED);
    assert(pro_clarity_try_elide_lsize_resize(NULL, &yc, 11647, 8736, 0) == PRO_CLARITY_RESIZE_REQUIRED);
    assert(!memcmp(&yc, &base, sizeof(yc)));
    yc.total_bytes = 0;
    assert(pro_clarity_try_elide_lsize_resize(NULL, &yc, 11648, 8736, 0) == PRO_CLARITY_RESIZE_REQUIRED);
    yc = base;
    yc.pa_hi = 3;
    yc.pa_lo = 0xfffff000;
    assert(pro_clarity_try_elide_lsize_resize(NULL, &yc, 11648, 8736, 0) == PRO_CLARITY_RESIZE_REQUIRED);

    ProClarityAsyncState st;
    assert(pro_clarity_async_init(&st, PRO_CLARITY_UPPER_BASE, PRO_CLARITY_SLOT_BYTES) == 1);
    assert(!pro_clarity_hook_early_unlock(&st, 1, 0, 123));
    assert(pro_clarity_acquire_slot(&st, 123, 1, NULL) == 0);
    assert(!st.stat_async_dispatched && !pro_clarity_hook_early_unlock(&st, 1, 0, 123));
    assert(pro_clarity_set_preshot_active(&st, 1) == PRO_CLARITY_ERR_BUSY);
    assert(pro_clarity_mark_slot_running(&st, 0, 123) == PRO_CLARITY_OK);
    assert(st.stat_async_dispatched == 1 && pro_clarity_hook_early_unlock(&st, 1, 0, 123));
    assert(pro_clarity_release_slot(&st, 0, 123) == PRO_CLARITY_OK);
    assert(st.stat_async_completed == 1 && !pro_clarity_hook_early_unlock(&st, 1, 0, 123));
    assert(pro_clarity_acquire_slot(&st, 124, 2, NULL) == 0);
    assert(pro_clarity_mark_slot_running(&st, 0, 123) == PRO_CLARITY_ERR_BUSY);
    assert(pro_clarity_release_slot(&st, 0, 123) == PRO_CLARITY_ERR_CONFLICT);
    assert(pro_clarity_mark_slot_running(&st, 0, 124) == PRO_CLARITY_OK);
    assert(pro_clarity_release_slot(&st, 0, 123) == PRO_CLARITY_ERR_CONFLICT);
    assert(pro_clarity_hook_capture_mode(&st, 2, 0, 123) == PRO_CLARITY_CAP_MODE_SYNC_STORING);
    assert(pro_clarity_hook_capture_mode(&st, 2, 0, 124) == PRO_CLARITY_CAP_MODE_ASYNC_READY);
    assert(pro_clarity_release_slot(&st, 0, 124) == PRO_CLARITY_OK);
    assert(pro_clarity_release_slot(&st, 0, 124) == PRO_CLARITY_ERR_CONFLICT);
    assert(st.stat_async_completed == 2 && pro_clarity_free_slots(&st) == 1);
    assert(pro_clarity_set_preshot_active(&st, 1) == PRO_CLARITY_OK);
    assert(pro_clarity_acquire_slot(&st, 125, 1, NULL) == PRO_CLARITY_ERR_CONFLICT);
    assert(pro_clarity_set_preshot_active(&st, 0) == PRO_CLARITY_OK);
    assert(pro_clarity_acquire_slot(&st, 125, 1, NULL) == 0);
    assert(pro_clarity_release_slot(&st, 0, 125) == PRO_CLARITY_OK);
    assert(st.stat_async_completed == 2); /* Cancel before worker starts. */
}

static u32 read_be(const u8 *p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

static void test_hdr(void) {
    u8 hdr[256], sdr[256], primary[1024], gray[4], gain[1024], out[4096];
    memset(sdr, 60, sizeof(sdr));
    memset(hdr, 124, sizeof(hdr));
    UltraHdrGainMapMeta meta;
    assert(gfx_ultrahdr_compute_gainmap_y_1_8(hdr,sdr,16,16,gray,4,&meta) == 4);
    assert(gray[0] == 85 && meta.gain_max_q16 == 3 * 65536);
    u32 n = gfx_ultrahdr_encode_gray_jpeg(sdr, 16, 16, primary, sizeof(primary));
    assert(n && n < sizeof(primary));
    ProUhdrRuntimeCtx cfg = {
        .out_buf = out, .out_cap = sizeof(out), .gm_gray_buf = gray, .gm_gray_cap = sizeof(gray),
        .gm_jpg_buf = gain, .gm_jpg_cap = sizeof(gain), .hdr_y = hdr, .sdr_y = sdr,
        .hdr_y_bytes = sizeof(hdr), .sdr_y_bytes = sizeof(sdr), .src_w = 16, .src_h = 16
    };
    const u8 *jpg;
    u32 len;
    gfx_pro_uhdr_set_scratch(&cfg);
    u32 total = gfx_pro_uhdr_save_hook(0, primary, n, &jpg, &len);
    assert(total > n && total == len && jpg == out);
    u32 off = 0;
    while (off + 86 < len && memcmp(jpg + off, "MPF\0", 4)) ++off;
    assert(off + 86 < len);
    const u8 *tiff = jpg + off + 4;
    u32 pri_len = read_be(tiff + 54), gain_len = read_be(tiff + 70);
    assert(pri_len + gain_len == total);
    assert(read_be(tiff + 74) + off + 4 == pri_len);
    assert(!memcmp(jpg + pri_len - 2, "\xff\xd9\xff\xd8", 4));
    assert(!memcmp(jpg + total - 2, "\xff\xd9", 2));
    for (int i = 0; i < 8; ++i) {
        ProUhdrRuntimeCtx bad = cfg;
        switch (i) {
            case 0: bad.gm_gray_cap--; break;
            case 1: bad.hdr_y_bytes--; break;
            case 2: bad.sdr_y_bytes--; break;
            case 3: bad.out_buf = primary; break;
            case 4: bad.gm_gray_buf = gain + 5; break;
            case 5: bad.out_cap = total - 1; break;
            case 6: bad.gm_jpg_cap = 128; break;
            case 7: menu = 0; break;
        }
        gfx_pro_uhdr_set_scratch(&bad);
        assert(!gfx_pro_uhdr_save_hook(0, primary, n, &jpg, &len));
        assert(jpg == primary && len == n && !g_pro_uhdr_ctx.last_out_len);
    }
    gfx_pro_uhdr_set_scratch(NULL);
}

static const u8 *bytes_at(const u8 *src, u32 len, const char *name) {
    size_t n = strlen(name);
    for (u32 i = 0; i + n <= len; ++i)
        if (!memcmp(src+i, name, n)) return src+i;
    assert(!"missing JPEG metadata");
    return NULL;
}

static void test_package(void) {
    u8 samples[73*65], primary[16384], gain[1024], out[20000];
    for (u32 i = 0; i < sizeof(samples); ++i)
        samples[i] = (u8)((i % 73) * 13 ^ (i / 73) * 5);
    u32 pn = gfx_ultrahdr_encode_gray_jpeg(samples, 73, 65, primary, sizeof(primary));
    u32 gn = gfx_ultrahdr_encode_gray_jpeg(samples, 9, 8, gain, sizeof(gain));
    assert(pn > 512 && gn > 300);
    /* Preserve the primary's APP1 segment, including both Exif NUL bytes. */
    const u8 app1[] = {255,225,0,8,'E','x','i','f',0,0};
    memmove(primary + 2 + sizeof(app1), primary + 2, pn - 2);
    memcpy(primary + 2, app1, sizeof(app1));
    pn += sizeof(app1);
    UltraHdrGainMapMeta meta = {
        .gm_w = 9, .gm_h = 8, .gain_min_q16 = -32768, .gain_max_q16 = 196608,
        .gamma_q16 = 1, .offset_sdr_q16 = 1024, .offset_hdr_q16 = 512,
        .hdr_cap_min_q16 = 32768, .hdr_cap_max_q16 = 262144
    };
    u32 n = gfx_ultrahdr_package_jpeg(primary, pn, gain, gn, &meta, out, sizeof(out));
    assert(n > pn + gn && !memcmp(out + 2, app1, sizeof(app1)));
    bytes_at(out, n, "hdrgm:GainMapMin=\"-0.5\"");
    bytes_at(out, n, "hdrgm:Gamma=\"0.0000152587890625\"");
    bytes_at(out, n, "hdrgm:OffsetHDR=\"0.0078125\"");
    bytes_at(out, n, "hdrgm:HDRCapacityMin=\"0.5\"");
    const u8 *tiff = bytes_at(out, n, "MPF") + 4;
    u32 off = read_be(tiff+54);
    assert(off < n && read_be(tiff+70) == n-off);
    const char urn[] = "urn:iso:std:iso:ts:21496:-1";
    const u8 *iso = bytes_at(out+off, n-off, urn) + sizeof(urn);
    assert(iso + 61 <= out + n && read_be(iso) == 0 && iso[4] == 0x40);
    const u32 fields[] = {32768,262144,(u32)-32768,196608,1,1024,512};
    for (u32 i = 0; i < 7; ++i) {
        assert(read_be(iso + 5 + 8*i) == fields[i]);
        assert(read_be(iso + 9 + 8*i) == 65536);
    }
    assert(gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,out,n) == n);
    assert(!gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,out,n-1));
    assert(!gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,primary,sizeof(primary)));
    assert(!gfx_ultrahdr_package_jpeg(out,n,gain,gn,&meta,primary,sizeof(primary)));
    ++meta.gm_h;
    assert(!gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,out,sizeof(out)));
    --meta.gm_h;
    meta.gamma_q16 = 0;
    assert(!gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,out,sizeof(out)));
    meta.gamma_q16 = 65536;
    primary[4] = primary[5] = 255;
    assert(!gfx_ultrahdr_package_jpeg(primary,pn,gain,gn,&meta,out,sizeof(out)));
}

static void test_single_capture(void) {
    enum { W=73, H=65, GW=10, GH=9, PITCH=W+7 };
    static u16 plane[PITCH*H];
    static u8 input[W*H], gray[GW*GH], encoded[4096], primary[16384], a[24000], b[24000];
    ProUhdrMap map;
    ProUhdrSource src={{5,11,W,H},plane,sizeof plane,2*PITCH,4096,1};
    for (u32 i=0;i<W*H;++i) input[i]=(u8)(i*13u);
    u32 n=gfx_ultrahdr_encode_gray_jpeg(input,W,H,primary,sizeof primary);
    assert(n>300);
    /* APP1 longer than the inserted metadata exercises overlapping prefix copy. */
    memmove(primary+2+4100,primary+2,n-2);
    memset(primary+2,0,4100);
    memcpy(primary+2,"\xff\xe1\x10\x02" "Exif\0\0",10);
    n+=4100;
    for (u32 scale=1;scale<=8;scale*=2) {
        src.scale=scale;
        u32 sw=(W+scale-1)/scale, sh=(H+scale-1)/scale;
        src.bytes=2*((sh-1)*PITCH+sw);
        for (u32 y=0;y<sh;++y)
            for (u32 x=0;x<sw;++x) plane[y*PITCH+x]=4096u << ((x*scale/8+y*scale/8)%4);
        assert(gfx_pro_uhdr_prepare(&src,gray,sizeof gray,encoded,sizeof encoded,&map));
        for (u32 i=0;i<sizeof gray;++i) assert(gray[i]==85*((i%GW+i/GW)%4));
        assert(map.meta.offset_sdr_q16==0 && map.meta.offset_hdr_q16==0);
    }
    ProUhdrFragment one={primary,n};
    u32 size=gfx_pro_uhdr_finish(&src.frame,&map,&one,1,a,sizeof a);
    assert(size>n+map.length && !memcmp(primary,a,4102));
    for (u32 i=1;i<n;++i) {
        ProUhdrFragment two[]={{primary,i},{primary+i,n-i}};
        assert(gfx_pro_uhdr_finish(&src.frame,&map,two,2,b,size)==size);
        assert(!memcmp(a,b,size));
    }
    ProUhdrFragment sixteen[16];
    for (u32 i=0;i<16;++i) sixteen[i]=(ProUhdrFragment){primary+i,i==15?n-15:1};
    assert(gfx_pro_uhdr_finish(&src.frame,&map,sixteen,16,b,size)==size && !memcmp(a,b,size));
    assert(!gfx_pro_uhdr_finish(&src.frame,&map,sixteen,17,b,size));
    assert(!gfx_pro_uhdr_finish(&src.frame,&map,sixteen,16,b,size-1));
    assert(!gfx_pro_uhdr_finish(&src.frame,&map,sixteen,16,primary,sizeof primary));
    assert(!gfx_pro_uhdr_finish(&src.frame,&map,sixteen,16,encoded,sizeof encoded));
    sixteen[15].length=0xffffffffu;
    assert(!gfx_pro_uhdr_finish(&src.frame,&map,sixteen,16,b,size));
    ProUhdrFrame wrong=src.frame;
    wrong.capture_id++;
    assert(!gfx_pro_uhdr_finish(&wrong,&map,&one,1,b,size));
    wrong=src.frame;
    wrong.render_id++;
    assert(!gfx_pro_uhdr_finish(&wrong,&map,&one,1,b,size));
    src.frame.width=map.frame.width=W+1;
    assert(!gfx_pro_uhdr_finish(&src.frame,&map,&one,1,b,size));
    src.frame.width=W;
    assert(!gfx_pro_uhdr_prepare(&src,gray,sizeof gray-1,encoded,sizeof encoded,&map));
    assert(!map.length);
    assert(!gfx_pro_uhdr_prepare(&src,gray,sizeof gray,gray,sizeof gray,&map));
    assert(!gfx_pro_uhdr_prepare(&src,gray,sizeof gray,encoded,100,&map));
    src.bytes--;
    assert(!gfx_pro_uhdr_prepare(&src,gray,sizeof gray,encoded,sizeof encoded,&map));
    src.bytes++;
    memset(plane,0,sizeof plane);
    assert(!gfx_pro_uhdr_prepare(&src,gray,sizeof gray,encoded,sizeof encoded,&map));
}

static void test_gain_rgb(void) {
    u16 hdr[28*12*3];
    u8 sdr[28*12*3], gm[7*3], jpg[1024];
    float scratch[7*3];
    UltraHdrGainMapMeta meta;
    memset(sdr, 255, sizeof(sdr));
    for (u32 i = 0; i < sizeof(sdr); ++i) hdr[i] = (u16)(4096u << ((i / 12u) % 7u / 2u));
    assert(gfx_neon_ultrahdr_gainmap_compute(hdr,sdr,28,12,4096,2*65536,scratch,gm,&meta) == 21);
    assert(meta.gm_w == 7 && meta.gm_h == 3 && meta.gain_max_q16 == 2*65536);
    for (u32 i = 0; i < 3; ++i) {
        assert(gm[7*i] == 0 && gm[7*i+6] == 255);
        for (u32 j = 1; j < 7; ++j) assert(gm[7*i+j] >= gm[7*i+j-1]);
    }
    assert(gfx_ultrahdr_encode_gray_jpeg(gm,7,3,jpg,sizeof(jpg)));
}

#ifdef TEST_CLARITY_THREADS
#include <pthread.h>
#include <sched.h>

static ProClarityAsyncState pool;
static unsigned workers_running;

static void *worker(void *arg) {
    uint32_t id = (uint32_t)(uintptr_t)arg;
    for (unsigned i = 0; i < 10000; ++i) {
        uint32_t frame = id * 10000 + i;
        while (pro_clarity_acquire_slot(&pool, frame, 2, NULL) != 0) sched_yield();
        assert(__atomic_add_fetch(&workers_running, 1, __ATOMIC_SEQ_CST) == 1);
        assert(pro_clarity_mark_slot_running(&pool, 0, frame) == 0);
        assert(pro_clarity_release_slot(&pool, 0, frame - 1) == PRO_CLARITY_ERR_CONFLICT);
        assert(pro_clarity_hook_early_unlock(&pool, 2, 0, frame));
        assert(__atomic_sub_fetch(&workers_running, 1, __ATOMIC_SEQ_CST) == 0);
        assert(pro_clarity_release_slot(&pool, 0, frame) == 0);
        assert(pro_clarity_release_slot(&pool, 0, frame) == PRO_CLARITY_ERR_CONFLICT);
    }
    return NULL;
}

static void test_concurrent_jobs(void) {
    assert(pro_clarity_async_init(&pool, PRO_CLARITY_UPPER_BASE, PRO_CLARITY_SLOT_BYTES) == 1);
    pthread_t threads[4];
    for (uintptr_t j = 0; j < 4; ++j)
        assert(!pthread_create(&threads[j], NULL, worker, (void *)j));
    for (unsigned j = 0; j < 4; ++j) assert(!pthread_join(threads[j], NULL));
    assert(pool.stat_async_completed == 40000 && pool.stat_async_dispatched == 40000);
}
#endif

int main(void) {
#ifdef TEST_CLARITY_THREADS
    test_concurrent_jobs();
#endif
    test_single_capture();
    test_gain_rgb();
    test_package();
    test_clarity();
    test_hdr();
    return 0;
}

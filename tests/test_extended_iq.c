/* SPDX-License-Identifier: GPL-2.0-only
 * cc -Ipayload/src tests/test_extended_iq.c payload/src/pro_extended_iq.c -o /tmp/extended_iq
 */
#include "pro_extended_iq.h"
#include <assert.h>
#include <string.h>

static void test_linear(void) {
    uint16_t rgb[3] = {128, 64, 32};
    assert(!pro_iq_lift_3ev(rgb, 3, -200) && rgb[0] == 128);
    assert(!pro_iq_lift_3ev(rgb, 2, -300) && rgb[0] == 128);
    assert(pro_iq_lift_3ev(rgb, 3, -300) == 1);
    assert(rgb[0] > 1000 && rgb[0] <= 1024);
    assert(2*rgb[1] >= rgb[0]-1 && 2*rgb[1] <= rgb[0]+1);
    unsigned previous = 0;
    for (unsigned i = 0; i <= 65535; ++i) {
        rgb[0] = rgb[1] = rgb[2] = i;
        assert(pro_iq_lift_3ev(rgb,3,-300));
        assert(rgb[0] == rgb[1] && rgb[1] == rgb[2]);
        assert(rgb[0] >= previous && rgb[0] >= i);
        previous = rgb[0];
    }
    assert(previous == 65535);
}

int main(void) {
    test_linear();
    enum { W=65, H=49, S=W*3+7, N=S*H };
    uint8_t src[N], dst[N], mask[W*H];
    memset(src,32,N);
    memset(dst,0xab,N);
    for (unsigned y=0; y<H; ++y) memset(src+y*S+33*3,230,32*3);
    ProIqFrame f = {src,dst,W,H,S,N,N,0,0};
    ProIqGrid grid;
    assert(pro_iq_render_rgb8(&f,0,0) == W*H);
    for (unsigned y=0; y<H; ++y) assert(!memcmp(src+y*S,dst+y*S,W*3));
    assert(pro_iq_render_rgb8(&f,255,&grid) == W*H);
    for (unsigned y=0; y<H; ++y) {
        assert(dst[y*S] > 32 && dst[y*S] == dst[y*S+1] && dst[y*S+1] == dst[y*S+2]);
        assert(dst[y*S+64*3] == 230 && dst[y*S+W*3] == 0xab);
    }

    memset(mask,255,sizeof mask);
    f.skin = mask;
    f.skin_bytes = W*H;
    unsigned center = 10*S+10*3;
    src[center] = 50;
    src[center+3] = 230;
    assert(pro_iq_render_rgb8(&f,0,0));
    assert(dst[center] < 50 && dst[center] > 32 && dst[center+3] == 230);
    mask[10*W+10] = 0;
    assert(pro_iq_render_rgb8(&f,0,0) && dst[center] == 50);
    assert(dst[center-3] == 32);
    assert(pro_iq_render_rgb8(&f,128,&grid));

    memset(dst,0xab,N);
    assert(!pro_iq_render_rgb8(&f,255,(ProIqGrid *)dst));
    f.skin_bytes--;
    assert(!pro_iq_render_rgb8(&f,255,&grid));
    f.skin_bytes++;
    f.src = dst+1;
    assert(!pro_iq_render_rgb8(&f,255,&grid));
    f.src = src;
    f.dst_bytes = N-8;
    assert(!pro_iq_render_rgb8(&f,255,&grid));
    f.pitch = UINT32_MAX;
    assert(!pro_iq_render_rgb8(&f,255,&grid));
    for (unsigned i=0; i<N; ++i) assert(dst[i] == 0xab);
    return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Exercise the still profile guard with private host arrays and no firmware. */
#include <assert.h>
#include <string.h>
#include "pro_format_hooks.h"

/* 4 quality records for each of the 41 picture sizes. */
static ProFmtJpegRcParam20 bank[42*4];
static uint32_t bank2[42*4][3];
#undef PRO_FMT_JPEG_PRIMARY
#undef PRO_FMT_JPEG_SECONDARY
#define PRO_FMT_JPEG_PRIMARY ((uintptr_t)bank)
#define PRO_FMT_JPEG_SECONDARY ((uintptr_t)bank2)
#include "pro_format_hooks.c"

static unsigned menu;
uint32_t gfx_pro_native_menus_get_jpeg_hdr(void) { return menu; }
uint32_t gfx_pro_native_menus_get_val(uint32_t id) { (void)id; return 0; }

int main(void) {
    pro_format_hooks_init();
    ProFmtJpegRcParam20 *previous=NULL;
    const unsigned choices[]={0,1,2,3,4,5,6,2,1,0};
    const unsigned shapes[][3]={{11648,8736,2},{11648,7768,5},{8256,6192,3},{9552,6368,40}};
    for (unsigned i=0; i<sizeof choices/sizeof choices[0]; ++i) for (unsigned n=0; n<4; ++n) {
        const unsigned w=shapes[n][0], h=shapes[n][1];
        ProFmtJpegRcParam20 *primary=bank+4*shapes[n][2];
        uint32_t (*secondary)[3]=bank2+4*shapes[n][2];
        menu=choices[i];
        for (unsigned q=0; q<3; ++q) {
            static const unsigned seeds[]={31,80,200};
            ProFmtJpegRcParam20 before={seeds[q],60000000+i,2560,1234+q,53000000+i};
            primary[q]=before;
            ProFmtJpegRcParam20 *p=&primary[q];
            unsigned changed=gfx_pro_jpeg_rc_cow_hook(1,w,h,1,q,&p,secondary[q]);
            if (menu==2 || (menu==1 && q)) {
                assert(changed && p!=&primary[q] && p!=previous);
                ProFmtJpegRcParam20 expected=before;
                expected.q_init=menu==1 ? 41 : 20;
                assert(!memcmp(p,&expected,sizeof expected));
                assert(gfx_pro_jpeg_hard_cap_hook(p,p->limit_bytes)==before.limit_bytes*2);
                p->cur_limit=0;
                previous=p;
            } else assert(!changed && p==&primary[q]);
            assert(!memcmp(&primary[q],&before,sizeof before));
        }
    }
    menu=2;
    ProFmtJpegRcParam20 *primary=bank+4*5;
    uint32_t (*secondary)[3]=bank2+4*5;
    ProFmtJpegRcParam20 *p=primary;
    assert(!gfx_pro_jpeg_rc_cow_hook(3,11648,7768,1,0,&p,secondary));
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,2,0,&p,secondary));
    assert(!gfx_pro_jpeg_rc_cow_hook(1,4000,3000,1,0,&p,secondary));
    p=bank+4*41;
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,0,&p,bank2+4*41));
    p=(void *)((uintptr_t)primary+4);
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,0,&p,secondary));
    p=primary;
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,0,NULL,secondary));
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,0,&p,secondary[1]));
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,1,&p,secondary[1]));
    primary[0].limit_bytes=0;
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,0,&p,secondary));
    primary[0].limit_bytes=50000000;
    primary[0].q_init=0;
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,0,&p,secondary));
    assert(p==primary);
    p=&primary[3];
    *p=primary[1];
    assert(!gfx_pro_jpeg_rc_cow_hook(1,11648,7768,1,3,&p,secondary[3]));
    assert(p==&primary[3]);
    const ProFmtTelemetry *t=pro_format_hooks_telemetry();
    assert(t->jpeg_cow_applied==40 && t->jpeg_cow_q98==16 && t->jpeg_cow_q99==24);
    assert(!t->jpeg_hard_cap_clamps && t->jpeg_hard_cap_passthrough==40);
    return 0;
}

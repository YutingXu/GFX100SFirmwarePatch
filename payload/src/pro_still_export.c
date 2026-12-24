/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_still_export.h"

static int disjoint(const u8 *a, u32 n, const void *b, u32 m) {
    uintptr_t x=(uintptr_t)a, y=(uintptr_t)b;
    if (!x || !y || !n || !m || x>UINTPTR_MAX-(n-1u) || y>UINTPTR_MAX-(m-1u)) return 0;
    return x<y ? y-x>=n : x-y>=m;
}

u32 pro_still_export(const ProStillInput *in, ProRawConvExportMode mode,
                     u32 separate_sdr, u8 *scratch, u32 capacity,
                     ProStillFile files[2]) {
    if (!files) return 0;
    files[0]=(ProStillFile){0};
    files[1]=(ProStillFile){0};
    if (!in || separate_sdr>1 || !in->frame.capture_id || !in->frame.render_id ||
        !in->frame.width || !in->frame.height) return 0;
    const ProUhdrFrame *f=&in->frame;
    const ProUhdrFragment *base=&in->sdr;
    if ((mode==PRO_RAWCONV_EXPORT_STD_JPG || mode==PRO_RAWCONV_EXPORT_ULTRAHDR || separate_sdr) &&
        !gfx_pro_uhdr_validate_base(f,base)) return 0;
    if (mode==PRO_RAWCONV_EXPORT_STD_JPG) {
        if (separate_sdr) return 0;
        files[0].bytes=*base;
        return 1;
    }
    if (!disjoint(scratch,capacity,in,sizeof(*in)) ||
        !disjoint(scratch,capacity,files,2*sizeof(*files)) ||
        (base->length && !disjoint(scratch,capacity,base->data,base->length))) return 0;
    u32 n;
    if (mode==PRO_RAWCONV_EXPORT_ULTRAHDR) {
        n=gfx_pro_uhdr_finish(f,in->map,base,1,scratch,capacity);
    } else if (mode==PRO_RAWCONV_EXPORT_HLG_HIF || mode==PRO_RAWCONV_EXPORT_PQ_HIF) {
        const ProStillHevc *h=in->hevc;
        if (!h || h->mode!=mode || f->capture_id!=h->frame.capture_id ||
            f->render_id!=h->frame.render_id || f->width!=h->frame.width ||
            f->height!=h->frame.height || !disjoint(scratch,capacity,h,sizeof(*h)) ||
            !disjoint(scratch,capacity,h->config.data,h->config.length)) return 0;
        n=gfx_heif_write_grid_hif(f->width,f->height,h->tile_width,h->tile_height,
            h->config.data,h->config.length,h->tiles,h->count,scratch,capacity,
            mode==PRO_RAWCONV_EXPORT_HLG_HIF ? 18u : 16u);
    } else return 0;
    if (!n) return 0;
    files[0]=(ProStillFile){mode,{scratch,n}};
    if (separate_sdr) files[1].bytes=*base;
    return 1+separate_sdr;
}

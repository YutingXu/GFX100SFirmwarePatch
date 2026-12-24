/* SPDX-License-Identifier: GPL-2.0-only
 * Host adapter. The image kernels and file layout live in payload/src. */
#include "pro_still_export.h"
#include <stdlib.h>

/* Resolve the unrelated legacy menu callback for host linkers. */
u32 gfx_pro_native_menus_get_jpeg_hdr(void) { return 0; }

u32 export_ultra_hdr(const ProUhdrFrame *frame, const u16 *grid, u32 grid_bytes,
                     u32 white, u8 *codes, u32 cells, const u8 *jpeg, u32 length,
                     u8 *out, u32 cap) {
    if (!frame || !white || white>65535 || !cells || cells>2048*2048 ||
        cells!=(frame->width/8u)*(frame->height/8u)) return 0;
    ProUhdrMap map;
    ProStillInput in={*frame,{jpeg,length},&map,NULL};
    if (!gfx_pro_uhdr_validate_base(frame,&in.sdr)) return 0;
    ProUhdrSource src={*frame,grid,grid_bytes,frame->width/4u,(u16)white,8};
    u32 capacity=8*cells+2048;
    u8 *gain=malloc(capacity);
    if (!gain) return 0;
    ProStillFile files[2];
    u32 size=0;
    if (gfx_pro_uhdr_prepare(&src,codes,cells,gain,capacity,&map) &&
        pro_still_export(&in,PRO_RAWCONV_EXPORT_ULTRAHDR,0,out,cap,files)==1)
        size=files[0].bytes.length;
    free(gain);
    return size;
}

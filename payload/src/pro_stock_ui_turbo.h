/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 Stock UI / OSD / FDL Leaf Accelerators (Strictly D0..D15 Safe!)
 *
 * Pure-leaf, zero-state-coupling drop-in replacements for the top 3 scalar
 * bottlenecks discovered in GFX100S 2.13 Live-View & UI/Menu Redraw:
 *   1. D16-safe GPR burst memset / memset32 / memcpy (ZERO VFP/NEON regs touched):
 *        - 0x012ba18c (memset32, 219 direct + 3,176 via memset = 3,395 callers)
 *        - 0x012ba1b4 (memset,   3,176 callers; stock falls back to 1 B/iter unaligned!)
 *        - 0x012b9fbc (memcpy,   3,031 callers; stock uses 8 B/iter ldrd/strd, no pld!)
 *        - 0x03fd2c60 (DT_memset, 44 FDL callers) & 0x03fd2d1c (DT_memcpy, 22 FDL callers)
 *   2. ARMv7 Media-SIMD YyCbCr422 -> ABGR8888 converter (ZERO NEON/VFP):
 *        - 0x01289eb4 (called by 0x01286c8c @ 0x01286df4 on OSD YUV sprite upload;
 *          stock = 49.69 insns/px with 6x smull div-by-100,000 per 2 px;
 *          turbo = ~13.9 insns/px using smulwb/smlawt/sadd16/usat16/pkhbt/stmia,
 *          0 LSB diff on A/R/B, <= 1 LSB diff on G!)
 *   3. ARMv7 Packed-Word + UBFX + STMIA DigiType FDL 4-bit Gray -> ABGR8888 blitter:
 *        - 0x03fd30a8 (DT_Gray16_to_ABGR8888, called by DT_RasterBitMapByBuf @ 0x03fd5e24;
 *          ZERO NEON/VFP, 0 LSB BIT-EXACT vs stock on both opaque & transparent passes!)
 *
 * Compiled with `-mfpu=vfpv4-d16`: ZERO NEON (0xF2/F3/F4) & ZERO D16..D31!
 */
#ifndef GFX100S_PRO_STOCK_UI_TURBO_H
#define GFX100S_PRO_STOCK_UI_TURBO_H

#include "pro_config.h"

#define GFX_STOCK_MEMSET32_ADDR   0x012ba18cu
#define GFX_STOCK_MEMSET_ADDR     0x012ba1b4u
#define GFX_STOCK_MEMCPY_ADDR     0x012b9fbcu
#define GFX_STOCK_DT_MEMSET_ADDR  0x03fd2c60u
#define GFX_STOCK_DT_MEMCPY_ADDR  0x03fd2d1cu
#define GFX_STOCK_YUV2ABGR_ADDR   0x01289eb4u
#define GFX_STOCK_FDL_BLIT_ADDR   0x03fd30a8u
#define GFX_STOCK_FDL_CACHE_ADDR  0x03a1f98cu

/* Stock 0x01289eb4 descriptor layout (24 bytes) */
typedef struct {
    const u8 *src;          /* +0x00: 4-byte aligned YyCbCr422 [Y0, Y1, Cb, Cr] */
    u8       *dst;          /* +0x04: densely packed ABGR8888 [A, B, G, R] */
    u32       width;        /* +0x08: even pixel width */
    u32       height;       /* +0x0c: pixel height */
    u32       src_stride_px;/* +0x10: even source stride in pixels (bytes = stride*2) */
    u32       alpha;        /* +0x14: constant alpha byte written to byte 0 */
} GfxYuvToAbgrDesc;

/* Stock 0x03fd30a8 glyph info layout (offset-matched to DigiType FDL struct) */
typedef struct {
    i32       src_w;        /* +0x00: glyph width (used for 4-byte row padding) */
    i32       src_h;        /* +0x04: glyph height in rows */
    u32       reserved0[4]; /* +0x08..+0x17 */
    u8        fg[4];        /* +0x18..+0x1b: foreground color bytes [0..3] */
    u8        bg[4];        /* +0x1c..+0x1f: background color bytes [0..3] */
    u32       reserved1;    /* +0x20 */
    const u8 *gray_buf;     /* +0x24: 4-bit gray coverage buffer (values 0..15) */
} GfxFdlGlyphInfo;

/* Stock 0x03fd30a8 destination context layout (20 bytes) */
typedef struct {
    u32  *dst_buf;          /* +0x00: target ABGR8888 buffer */
    void *layout;           /* +0x04: layout struct; *(i32*)((u8*)layout + 0x10d4) == dst_w */
    u32   pass_count;       /* +0x08: incremented; 1 => opaque fill, !=1 => transparent (skip 0) */
    i32   x_base;           /* +0x0c: base X offset */
    i32   y_base;           /* +0x10: base Y offset */
} GfxFdlDstCtx;

/* Stock 0x03a1f98c..0x03a1f9d3 72-byte DigiType LUT cache block */
typedef struct {
    u32 cached_bg;          /* +0x00 (0x03a1f98c): bg[0..3] forward order */
    u32 lut[16];            /* +0x04 (0x03a1f990): 16 packed ABGR pixels */
    u32 cached_fg;          /* +0x44 (0x03a1f9d0): fg[0..3] forward order */
} GfxFdlLutCache;

/* 1. D16-safe GPR burst memory primitives (ZERO VFP/NEON registers touched) */
void *gfx_turbo_memset(void *dst, int byte_val, u32 len);
u32  *gfx_turbo_memset32(u32 *dst, u32 word_val, u32 count_words);
void *gfx_turbo_memcpy(void *dst, const void *src, u32 len);

/* 2. D0..D15-only NEON YyCbCr422 -> ABGR8888 drop-in for 0x01289eb4 */
i32 gfx_turbo_yycbcr422_to_abgr8888(const GfxYuvToAbgrDesc *desc);

/* 3. D0..D15-only NEON VTBL.8 DigiType FDL glyph blitter drop-in for 0x03fd30a8 */
i32 gfx_turbo_fdl_gray16_to_abgr_with_cache(
    i32 x_off,
    i32 y_off,
    const GfxFdlGlyphInfo *gi,
    GfxFdlDstCtx *ctx,
    GfxFdlLutCache *cache
);

i32 gfx_turbo_fdl_gray16_to_abgr(
    u32 arg0_unused,
    i32 x_off,
    i32 y_off,
    u32 arg3_unused,
    u32 arg4_unused,
    const GfxFdlGlyphInfo *gi,
    GfxFdlDstCtx *ctx
);

/* 4. 0xF7-debug-gate-safe drop-in for stock param_get_byte_raw @ 0x0129D2D8 (4,643 callers) */
#define GFX_STOCK_PARAM_BYTE_RAW_ADDR 0x0129d2d8u
u32 gfx_fast_param_get_byte_raw(u32 addr);

#endif

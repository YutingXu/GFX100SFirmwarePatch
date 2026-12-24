/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 Freestanding ARMv7 Hardware Unlocker (Post-Audit Hardened v3):
 *   1. IMX461 Unexposed Sensor Mode Selector (Slot 2: 12-bit 102MP @ 8.70 fps,
 *      Slot 3: 12-bit 74.8MP 1.85:1 @ 11.89 fps, Slot 4: 10-bit 102MP @ 10.02 fps,
 *      Slot 8: 3x3 Binned 11.4MP @ 30.22 fps, Slots 18-21: 140-240 fps AF)
 *   2. LCDC1 (0xfffa9000) Middle Overlay Plane (+0x130) Hardware Binder matching
 *      crates/framebuffer-xp4/src/lib.rs (4B PA align, crop/phase +0x14c/+0x150 = 0,
 *      15-bit Q12 dx/dy <= 0x7FFF with strict ((w-1)*dx >> 12) < sw, DSB barriers)
 *   3. Zero-CPU Hardware Anamorphic De-Squeeze (1.33x / 1.5x / 1.8x / 2.0x) on LCDC1 Video
 *   4. Zero-Black-Frame ES Burst Controller + Double-Buffer Swap
 *   5. 34-Bit Upper-SDRAM Pre-Shot ES Ring Buffer (strictly bounded inside 0x1_0000_0000..0x1_6000_0000
 *      so it NEVER collides with stock 2.13 buffers at PA 0x1_6b00_0000 / 0x1_b000_0000!)
 *
 * NOTE: Compiled with `-mfpu=vfpv3-d16` so it emits ZERO D16..D31 instructions (ThreadX-safe!).
 */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

/*
 * Strong ARM-core-only (ZERO VFP/NEON D16..D31!) `__aeabi_memcpy` & `__aeabi_memclr`.
 * Overrides any weak NEON copies at link time so D16-safe ThreadX tasks/ISRs NEVER
 * leak into D16..D31 registers via compiler-emitted struct copies or memclr calls!
 * Uses explicit ascending-order 4-word (16 B) `ldmia`/`stmia` bursts (32 B/iter).
 */
void __aeabi_memcpy(void *dst, const void *src, u32 n) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    if ((((u32)d | (u32)s) & 3u) == 0u) {
        u32 *dw = (u32 *)d;
        const u32 *sw = (const u32 *)s;
        while (n >= 32u) {
            __asm__ volatile(
                "ldmia %[s]!, {r4, r5, r6, r7}\n\t"
                "stmia %[d]!, {r4, r5, r6, r7}\n\t"
                "ldmia %[s]!, {r4, r5, r6, r7}\n\t"
                "stmia %[d]!, {r4, r5, r6, r7}"
                : [s] "+r"(sw), [d] "+r"(dw)
                :
                : "r4", "r5", "r6", "r7", "memory"
            );
            n -= 32u;
        }
        while (n >= 4u) {
            *dw++ = *sw++;
            n -= 4u;
            __asm__ volatile("" ::: "memory");
        }
        d = (u8 *)dw;
        s = (const u8 *)sw;
    }
    while (n--) {
        *d++ = *s++;
        __asm__ volatile("" ::: "memory");
    }
}
void __aeabi_memcpy4(void *d, const void *s, u32 n) __attribute__((alias("__aeabi_memcpy")));
void __aeabi_memcpy8(void *d, const void *s, u32 n) __attribute__((alias("__aeabi_memcpy")));

void __aeabi_memclr(void *dst, u32 n) {
    u8 *d = (u8 *)dst;
    while (n > 0u && (((u32)d) & 3u) != 0u) {
        *d++ = 0u;
        n--;
        __asm__ volatile("" ::: "memory");
    }
    u32 *dw = (u32 *)d;
    if (n >= 32u) {
        __asm__ volatile(
            "mov r4, #0\n\t"
            "mov r5, #0\n\t"
            "mov r6, #0\n\t"
            "mov r7, #0\n\t"
            "1:\n\t"
            "stmia %[d]!, {r4, r5, r6, r7}\n\t"
            "stmia %[d]!, {r4, r5, r6, r7}\n\t"
            "sub %[n], %[n], #32\n\t"
            "cmp %[n], #32\n\t"
            "bhs 1b"
            : [d] "+r"(dw), [n] "+r"(n)
            :
            : "r4", "r5", "r6", "r7", "cc", "memory"
        );
    }
    while (n >= 4u) {
        *dw++ = 0u;
        n -= 4u;
        __asm__ volatile("" ::: "memory");
    }
    d = (u8 *)dw;
    while (n--) {
        *d++ = 0u;
        __asm__ volatile("" ::: "memory");
    }
}
void __aeabi_memclr4(void *d, u32 n) __attribute__((alias("__aeabi_memclr")));
void __aeabi_memclr8(void *d, u32 n) __attribute__((alias("__aeabi_memclr")));

/* ARM RTABI `__aeabi_memset(dst, n, c)` — note (n, c) argument order! Pure ARM GPR, 0 VFP/NEON. */
void __aeabi_memset(void *dst, u32 n, int c) {
    u8 b = (u8)c;
    if (b == 0u) {
        __aeabi_memclr(dst, n);
        return;
    }
    u8 *d = (u8 *)dst;
    while (n > 0u && (((u32)d) & 3u) != 0u) {
        *d++ = b;
        n--;
        __asm__ volatile("" ::: "memory");
    }
    u32 w = (u32)b | ((u32)b << 8) | ((u32)b << 16) | ((u32)b << 24);
    u32 *dw = (u32 *)d;
    if (n >= 32u) {
        __asm__ volatile(
            "mov r4, %[w]\n\t"
            "mov r5, %[w]\n\t"
            "mov r6, %[w]\n\t"
            "mov r7, %[w]\n\t"
            "1:\n\t"
            "stmia %[d]!, {r4, r5, r6, r7}\n\t"
            "stmia %[d]!, {r4, r5, r6, r7}\n\t"
            "sub %[n], %[n], #32\n\t"
            "cmp %[n], #32\n\t"
            "bhs 1b"
            : [d] "+r"(dw), [n] "+r"(n)
            : [w] "r"(w)
            : "r4", "r5", "r6", "r7", "cc", "memory"
        );
    }
    while (n >= 4u) {
        *dw++ = w;
        n -= 4u;
        __asm__ volatile("" ::: "memory");
    }
    d = (u8 *)dw;
    while (n--) {
        *d++ = b;
        __asm__ volatile("" ::: "memory");
    }
}
void __aeabi_memset4(void *d, u32 n, int c) __attribute__((alias("__aeabi_memset")));
void __aeabi_memset8(void *d, u32 n, int c) __attribute__((alias("__aeabi_memset")));

/* Verified GFX100S 2.13 Firmware & XP4 MMIO Addresses */
#define IMX461_SLOT_TABLE_ADDR   0x028DFC4Cu /* 25 slots x 2040 B (255 x {u32 reg, u32 val}) */
#define IMX461_TIMING_A_ADDR     0x0283D778u /* 74 entries x 28 B @ 72.0 MHz */
#define IMX461_GEOM_C_ADDR       0x0283E7A8u /* 74 entries x 24 B */
#define IMX461_SLOT_STRIDE       2040u

#define MOVDC0_BASE              0xFFF72000u /* Live-view YyCbCr422 DMA (+0xc0/+0xc4 34-bit PA) */
#define LCDC1_BASE               0xFFFA9000u /* EVF (1280x960 OLED) + Rear LCD */

/* LCDC1 register offsets (verified in crates/framebuffer-xp4/src/lib.rs & 0x012693f0) */
#define LCDC_RESET               0x000u      /* Soft-reset (do NOT write layer bits here!) */
#define LCDC_OUT_EN              0x004u      /* Output enable */
#define LCDC_LAYER_EN            0x008u      /* bit 4=Video, bit 8=Middle Overlay, bit 12=OSD Picture */
#define LCDC_OVL_ADDR_HI         0x130u      /* 34-bit PA HIGH 2 bits (PA >> 32) — HIGH WORD FIRST! */
#define LCDC_OVL_ADDR_LO         0x134u      /* 34-bit PA LOW 32 bits (YyCbCr422 [Y0,Y1,Cb,Cr]) */
#define LCDC_OVL_PITCH           0x138u      /* stride in 4-px (8-byte) units: div_ceil(src_w, 4) */
#define LCDC_OVL_SRC_SIZE        0x13Cu      /* (src_h << 16) | src_w */
#define LCDC_OVL_DST_POS         0x140u      /* (dst_y << 16) | dst_x */
#define LCDC_OVL_DST_SIZE        0x144u      /* (dst_h << 16) | dst_w */
#define LCDC_OVL_SCALE           0x148u      /* 15-bit Q12 hardware scaler (dy << 16) | dx */
#define LCDC_OVL_CROP            0x14Cu      /* Must be 0 per XP4 LCDC decoder */
#define LCDC_OVL_PHASE           0x150u      /* Must be 0 per XP4 LCDC decoder */
#define LCDC_OVL_ALPHA           0x160u      /* Hardware global plane alpha 0..255 */
#define LCDC_VID_ADDR_HI         0x164u      /* Video plane 34-bit PA HIGH word */
#define LCDC_VID_ADDR_LO         0x168u      /* Video plane 34-bit PA LOW word */
#define LCDC_VID_PITCH           0x16Cu      /* Video stride in 4-px (8-byte) units */
#define LCDC_VID_SRC_SIZE        0x170u      /* Video (src_h << 16) | src_w */
#define LCDC_VID_DST_POS         0x174u      /* Video (dst_y << 16) | dst_x */
#define LCDC_VID_DST_SIZE        0x178u      /* Video (dst_h << 16) | dst_w */
#define LCDC_VID_SCALE           0x17Cu      /* Video 15-bit Q12 hardware scaler (dy << 16) | dx */
#define LCDC_VID_CROP            0x180u      /* Must be 0 per XP4 LCDC decoder */
#define LCDC_VID_PHASE           0x184u      /* Must be 0 per XP4 LCDC decoder */

u32 gfx_pro_verify_imx461_slot(u32 slot_table_base, u32 slot, u32 expected_reg01) {
    if (slot_table_base == 0u || (slot_table_base & 3u) != 0u || slot >= 25u) return 0u;
    const u32 *pairs = (const u32 *)(slot_table_base + slot * IMX461_SLOT_STRIDE);
    for (u32 i = 0; i < 255u; i++) {
        u32 reg = pairs[i * 2u];
        u32 val = pairs[i * 2u + 1u];
        if (reg == 0x00001u) {
            return (val == expected_reg01) ? 1u : 0u;
        }
    }
    return 0u;
}

#define PRO_PRECAPTURE_RING_IMPL
#include "pro_precapture.h"

/* Compute valid 15-bit XP4 Q12 scale satisfying `(((dst - 1) * d) >> 12) < src` & `d <= 0x7FFF` (O(1)!) */
static u32 safe_xp4_q12_scale(u32 src, u32 dst) {
    u32 d = (src << 12) / dst;
    if (dst > 1u) {
        u32 d_max = ((src << 12) - 1u) / (dst - 1u);
        if (d > d_max) d = d_max;
    }
    if (d == 0u) d = 1u;
    if (d > 0x7FFFu) d = 0x7FFFu;
    return d;
}

/*
 * Program LCDC1 Middle Overlay Plane (+0x130) matching crates/framebuffer-xp4/src/lib.rs.
 * Note: Middle Overlay uses YyCbCr422 ([Y0,Y1,Cb,Cr]) with global plane alpha only;
 * must be invoked during VBlank (or with LCDC1 IRQ masked) to avoid LAYER_EN RMW races.
 */
u32 gfx_pro_lcdc1_bind_overlay(
    volatile u32 *lcdc1_mmio,
    u64 ovl_pa,
    u16 src_w,
    u16 src_h,
    u16 dst_w,
    u16 dst_h,
    u8  alpha
) {
    if (lcdc1_mmio == (volatile u32 *)0 || ovl_pa == 0ULL || ovl_pa >= 0x400000000ULL || (ovl_pa & 3ULL) != 0ULL) return 0u;
    if (src_w == 0u || src_h == 0u || dst_w == 0u || dst_h == 0u) return 0u;
    if (src_w > 4095u || src_h > 4095u || dst_w > 4095u || dst_h > 4095u) return 0u;
    if ((src_w & 3u) != 0u) return 0u; /* OVL_PITCH counts 4-px (8-byte) units; unaligned widths shear tightly packed YyCbCr422 */

    u32 dx_q12 = safe_xp4_q12_scale((u32)src_w, (u32)dst_w);
    u32 dy_q12 = safe_xp4_q12_scale((u32)src_h, (u32)dst_h);

    __asm__ volatile("dsb sy" ::: "memory");
    lcdc1_mmio[LCDC_OVL_ADDR_HI / 4u]  = (u32)((ovl_pa >> 32) & 0x3u);
    lcdc1_mmio[LCDC_OVL_ADDR_LO / 4u]  = (u32)(ovl_pa & 0xFFFFFFFFULL);
    lcdc1_mmio[LCDC_OVL_PITCH / 4u]    = (u32)((src_w + 3u) >> 2); /* div_ceil(src_w, 4) */
    lcdc1_mmio[LCDC_OVL_SRC_SIZE / 4u] = ((u32)src_h << 16) | (u32)src_w;
    lcdc1_mmio[LCDC_OVL_DST_POS / 4u]  = 0u;
    lcdc1_mmio[LCDC_OVL_DST_SIZE / 4u] = ((u32)dst_h << 16) | (u32)dst_w;
    lcdc1_mmio[LCDC_OVL_SCALE / 4u]    = (dy_q12 << 16) | dx_q12;
    lcdc1_mmio[LCDC_OVL_CROP / 4u]     = 0u;
    lcdc1_mmio[LCDC_OVL_PHASE / 4u]    = 0u;
    lcdc1_mmio[LCDC_OVL_ALPHA / 4u]    = (u32)alpha;
    __asm__ volatile("dsb sy" ::: "memory");
    lcdc1_mmio[LCDC_LAYER_EN / 4u]    |= (1u << 8);
    return 1u;
}

/*
 * ZERO-CPU Hardware Anamorphic De-Squeeze on LCDC1 Video Plane (+0x170..+0x184)!
 *
 * squeeze_mode: 0=OFF (1.00x), 1=1.33x, 2=1.50x, 3=1.80x, 4=2.00x
 * Returns packed `(dst_y << 16) | dst_h` so AI bounding boxes & OSD guides align pixel-exact!
 */
u32 gfx_pro_lcdc1_set_desqueeze(
    volatile u32 *lcdc1_mmio,
    u16 src_w,
    u16 src_h,
    u16 panel_w,
    u16 panel_h,
    u32 squeeze_mode
) {
    if (src_w == 0u || src_h == 0u || panel_w == 0u || panel_h == 0u) return 0u;
    if (src_w > 4095u || src_h > 4095u || panel_w > 4095u || panel_h > 4095u) return 0u;
    static const u16 kNum[5] = { 100, 133, 150, 180, 200 };
    u32 idx = (squeeze_mode < 5u) ? squeeze_mode : 0u;

    u32 dst_h = (((u32)panel_h * 100u) / (u32)kNum[idx]) & ~1u;
    if (dst_h < 64u) dst_h = 64u;
    if (dst_h > (u32)panel_h) dst_h = (u32)panel_h;
    u32 dst_y = (((u32)panel_h - dst_h) >> 1) & ~1u;

    u32 dx_q12 = safe_xp4_q12_scale((u32)src_w, (u32)panel_w);
    u32 dy_q12 = safe_xp4_q12_scale((u32)src_h, dst_h);

    if (lcdc1_mmio != (volatile u32 *)0) {
        __asm__ volatile("dsb sy" ::: "memory");
        lcdc1_mmio[LCDC_VID_SRC_SIZE / 4u] = ((u32)src_h << 16) | (u32)src_w;
        lcdc1_mmio[LCDC_VID_DST_POS / 4u]  = (dst_y << 16) | 0u;
        lcdc1_mmio[LCDC_VID_DST_SIZE / 4u] = (dst_h << 16) | (u32)panel_w;
        lcdc1_mmio[LCDC_VID_SCALE / 4u]    = (dy_q12 << 16) | dx_q12;
        lcdc1_mmio[LCDC_VID_CROP / 4u]     = 0u;
        lcdc1_mmio[LCDC_VID_PHASE / 4u]    = 0u;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    return (dst_y << 16) | dst_h;
}

/*
 * EVF Timing Profile Table (EXPERIMENTAL — NOT YET HOOKED TO REAL OLED SPI/PLL!)
 *
 * IMPORTANT AUDIT NOTE:
 *   - Profile 0 (85.714 Hz) is derived from stock EVF Boost (IMX461 Slot 9: 11760x970 @ 85.71 fps).
 *   - Profiles 1 (100 Hz) & 2 (120 Hz) are UNVERIFIED engineering targets — their OLED SPI bytes
 *     and XP4 clock-divider registers have NOT been verified against the real GFX100S ECX337A
 *     driver table at 0x016d6564/0x01813558. Do NOT send raw SPI bytes to hardware without
 *     hardware logic-analyzer validation!
 */
typedef struct {
    u16 h_total;
    u16 h_active;
    u16 v_total;
    u16 v_active;
    u8  oled_reg40;
    u8  oled_reg41;
    u8  oled_reg42;
    u8  imx_slot;
    u32 target_milli_hz;
    u32 requires_pll_step; /* 0 = stock 132 MHz, 1 = 158.4 MHz (unverified PLL step!) */
} EvfTimingProfile;

static const EvfTimingProfile kEvfProfiles[3] = {
    { 1400, 1280, 1100,  960, 0x00, 0x00, 0x00,  9,  85714u, 0u }, /* Stock 85.714 Hz + Slot 9 */
    { 1320, 1280, 1000,  960, 0x00, 0x00, 0x00, 18, 100000u, 0u }, /* Experimental 100 Hz target */
    { 1320, 1280, 1000,  960, 0x00, 0x00, 0x00, 18, 120000u, 1u }, /* Experimental 120 Hz target */
};

u32 gfx_pro_evf_get_profile(u32 mode_idx, EvfTimingProfile *out_prof) {
    if (out_prof == (EvfTimingProfile *)0) return 0u;
    if (mode_idx >= 3u) mode_idx = 0u;
    *out_prof = kEvfProfiles[mode_idx];
    return out_prof->target_milli_hz;
}

/*
 * Direct MOVDC0 -> LCDC1 Double-Buffer Video Swap (must be invoked during VBlank IRQ on real HW
 * to prevent mid-scanout tearing or split 34-bit PA latching!)
 */
void gfx_pro_evf_double_buf_swap(volatile u32 *lcdc1_mmio, u64 newest_movdc_pa) {
    if (lcdc1_mmio == (volatile u32 *)0 || newest_movdc_pa == 0ULL || newest_movdc_pa >= 0x400000000ULL || (newest_movdc_pa & 3ULL) != 0ULL) return;
    __asm__ volatile("dsb sy" ::: "memory");
    lcdc1_mmio[LCDC_VID_ADDR_HI / 4u] = (u32)((newest_movdc_pa >> 32) & 0x3u);
    lcdc1_mmio[LCDC_VID_ADDR_LO / 4u] = (u32)(newest_movdc_pa & 0xFFFFFFFFULL);
    __asm__ volatile("dsb sy" ::: "memory");
}

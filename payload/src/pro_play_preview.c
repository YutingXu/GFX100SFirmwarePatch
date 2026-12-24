/* SPDX-License-Identifier: GPL-2.0-only
 * The photo on screen while PLAY waits for Clarity, GFX100S 2.13. See docs/PLAY_PREVIEW.md.
 *
 * Clarity takes about four seconds, and stock opens Playback only when the photo is finished. Until then it
 * shows STORING on black. Clarity's first step (89) leaves a small copy of the developed photo, 1536 by 1152,
 * whole sensor, 8 bit 4:2:2. Stock reuses that memory two steps later. So the copy is reduced to 1024 by 768,
 * in memory that belongs to the photo, and the display reads it while PLAY waits.
 *
 * Nothing here makes stock wait, retry or switch. If anything doesn't fit, the STORING screen stays. */
#include "pro_play_preview.h"
#include "pro_memory.h"

typedef uint32_t u32;
typedef uint8_t u8;
#define RD8(a)  (*(const volatile u8 *)(uintptr_t)(a))
#define RD32(a) (*(const volatile u32 *)(uintptr_t)(a))
#define FN(ret, addr, ...) ((ret (*)(__VA_ARGS__))(uintptr_t)(addr))
#define stock_report  FN(u32, 0x022A5FE0u, u32, u32, const u32 *, u32, u32)
#define stock_photo   FN(u32, 0x022DF174u, u32)             /* number to record */
#define stock_width   FN(u32, 0x012DAED4u, u32, u32)        /* of the finished photo: size, shape */
#define stock_height  FN(u32, 0x012DB044u, u32, u32)
/* Clarity's workers don't save the upper vector registers. */
#define WORKER __attribute__((target("no-neon,no-d32")))
#define barrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)

#define UI_MODE    0x01CBFC98u      /* 3: shooting */
#define UI_NEXT    0x01CBFC9Bu      /* the mode stock is about to enter: 4 is Playback, 13 to 15 sleep and power-off */
#define UI_MENU    0x01B08A24u
#define NEWEST     0x038E721Cu      /* number of the newest unfinished photo, all ones for none */
#define OPEN_COUNT 0x038E7218u      /* how many unfinished photos */
#define OSD_SIZE   0x01CB1D2Cu      /* the panel: height << 16 | width */

enum {
    SRC_W = 1536, SRC_H = 1152, SRC_PITCH = 0xC80, SRC_BYTES = 0x3B6000,
    W = PRO_PREVIEW_W, H = PRO_PREVIEW_H, WORDS = W / 2, BYTES = W * H * 2,
    KIND = 0x5e, OWNER = 0x13,
    FULL_W = 11664, FULL_H = 8749       /* the sensor area in the small copy, in photo pixels */
};
#define BLACK 0x80800000u               /* Y0 Y1 Cb Cr */

enum { NO_MODE = 1, NO_NUMBER, NO_SOURCE, NO_SHAPE, NO_MEMORY, NO_WINDOW };

ProPlayPreview g_pro_play_preview = {0x56504C50u, 0, 0, 0, 0, 0, 0, 0, 0};
static ProMemRow g_row;

/* Two thirds of a and one third of b, in all four bytes. 171 + 85 is 256, so an even area keeps its value. */
WORKER static inline __attribute__((always_inline)) u32 third(u32 a, u32 b) {
    u32 lo = ((a & 0xff00ffu) * 171u + (b & 0xff00ffu) * 85u + 0x800080u) >> 8 & 0xff00ffu;
    u32 hi = ((a >> 8 & 0xff00ffu) * 171u + (b >> 8 & 0xff00ffu) * 85u + 0x800080u) & 0xff00ff00u;
    return hi | lo;
}

/* One line of 1024 pixels from two of 1536: near counts twice, far once. Six pixels become four. */
WORKER static void line(volatile u32 *d, const volatile u32 *near, const volatile u32 *far, u32 from, u32 to) {
    u32 i = 0;
    for (; i < from; ++i) d[i] = BLACK;
    near += from / 2 * 3; far += from / 2 * 3;
    for (; i < to; i += 2, near += 3, far += 3) {
        u32 a = third(near[0], far[0]), b = third(near[1], far[1]), c = third(near[2], far[2]);
        /* a0 a1 b0 b1 c0 c1 -> a0:a1, b0:a1, b1:c0, c1:c0. Colour: a:b, c:b. */
        d[i]     = third((a & 0xffff00ffu) | (b & 0xffu) << 8, (b & 0xffff0000u) | (a >> 8 & 0xffu) * 0x101u);
        d[i + 1] = third((c & 0xffffff00u) | (b >> 8 & 0xffu), (b & 0xffff0000u) | (c & 0xffu) * 0x101u);
    }
    for (; i < WORDS; ++i) d[i] = BLACK;
}

WORKER static u32 keep(u32 photo, const u32 *desc) {
    ProPlayPreview *const p = &g_pro_play_preview;
    u32 next = RD8(UI_NEXT), n = RD32(NEWEST);
    /* RAW conversion in Playback runs the same step. */
    if (RD8(UI_MODE) != 3u || (next && next != 4u)) return NO_MODE;
    if (n > 127u || stock_photo(n) != photo) return NO_NUMBER;          /* a newer photo is on its way */
    if (desc[6] != SRC_BYTES || desc[7] != SRC_PITCH || desc[8] != SRC_PITCH || desc[9] != SRC_H + 64u) return NO_SOURCE;
    /* Sizes L, M and S are the whole sensor. The others are crops, the 35 mm format among them. */
    u32 shape = RD8(photo + 0x8DAu);
    if (shape > 6u || RD8(photo + 0xD46u) > 2u) return NO_SHAPE;
    u32 w = (stock_width(0, shape) * W + FULL_W / 2) / FULL_W, h = (stock_height(0, shape) * H + FULL_H / 2) / FULL_H;
    if (w > W || h > H || w < 256u || h < 256u) return NO_SHAPE;
    u32 left = (W - w) / 8u * 2u, top = (H - h) / 2u;                   /* in words, whole groups of four pixels */
    if (w > W - 8u) left = 0;
    if (h > H - 8u) top = 0;

    const void *tag = (const void *)(uintptr_t)(photo + 0x2Cu);
    ProMemBlock to, from = {(uint64_t)desc[3] << 32 | desc[2], desc[6], 83u};
    if (!pro_mem_shot_take_low(PRO_MEM_PREVIEW, tag, KIND, &to, &g_row)) return NO_MEMORY;
    ProMemWindow in, out;
    u32 open = pro_mem_open(PRO_MEM_PREVIEW, &to, BYTES, OWNER, &out);
    if (open && !pro_mem_open(PRO_MEM_PREVIEW, &from, SRC_BYTES, OWNER, &in)) {
        pro_mem_close(PRO_MEM_PREVIEW, &to, BYTES, &out);
        open = 0;
    }
    if (!open) {
        pro_mem_shot_give(PRO_MEM_PREVIEW, tag, KIND);
        return NO_WINDOW;
    }
    for (u32 y = 0; y < H; ++y) {
        volatile u32 *d = (volatile u32 *)(uintptr_t)(out.va + y * W * 2u);
        u32 s = in.va + y / 2u * 3u * SRC_PITCH, mid = s + SRC_PITCH;
        u32 there = y >= top && y < H - top;
        line(d, (const volatile u32 *)(uintptr_t)(y & 1u ? mid + SRC_PITCH : s), (const volatile u32 *)(uintptr_t)mid,
             there ? left : WORDS, there ? WORDS - left : WORDS);
    }
    pro_mem_close(PRO_MEM_PREVIEW, &from, SRC_BYTES, &in);
    pro_mem_close(PRO_MEM_PREVIEW, &to, BYTES, &out);                   /* the picture is in memory now, not in a cache */
    p->photo = n;
    p->pa = (u32)to.pa;
    barrier();
    p->ready = 1;
    return 0;
}

WORKER uint32_t gfx_pro_play_preview_keep(uint32_t photo, uint32_t id, const uint32_t *desc, uint32_t r3, uint32_t fifth) {
    ProPlayPreview *const p = &g_pro_play_preview;
    u32 tick = RD32(0x0005C104u), sub = RD32(0xFFF3C348u);     /* 10 ms clock, and its 54 MHz counter, going down */
    p->ready = 0;                                   /* before the memory of the last one can go */
    barrier();
    u32 why = keep(photo, desc);
    p->why = why;
    if (why) ++p->refused; else ++p->kept;
    p->took = (RD32(0x0005C104u) - tick) * 10000u + (u32)((int32_t)(sub - RD32(0xFFF3C348u)) / 54);
    return stock_report(photo, id, desc, r3, fifth);
}

/* Runs in every display commit, also from an interrupt. Reads a few words, takes no lock. The registers go back
 * to stock's values with the next commit. The block's row in stock's table is asked each time: stock frees the
 * block with the photo, and Playback starts only after that. */
uint32_t gfx_pro_play_preview_show(void) {
    ProPlayPreview *const p = &g_pro_play_preview;
    if (!p->ready || RD8(UI_NEXT) != 4u || RD8(UI_MODE) != 3u || RD8(UI_MENU)) return 0;
    barrier();
    u32 panel = RD32(OSD_SIZE), w = panel & 0xfffu, h = panel >> 16 & 0xfffu;
    if (RD32(NEWEST) != p->photo || w < W || w > 1280u || w * 3u != h * 4u || !pro_mem_row_there(&g_row)) return 0;
    volatile u32 *const L = (volatile u32 *)0xfffa9000u;
    L[0x164 / 4] = 0;
    L[0x168 / 4] = p->pa;
    L[0x16c / 4] = W * 2u / 8u;
    L[0x170 / 4] = (u32)H << 16 | W;
    L[0x174 / 4] = 0;
    L[0x178 / 4] = h << 16 | w;
    L[0x17c / 4] = ((u32)H << 12) / h << 16 | ((u32)W << 12) / w;
    L[0x008 / 4] |= 0x10u;
    ++p->shown;
    return 1;
}

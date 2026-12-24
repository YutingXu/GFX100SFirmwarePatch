/* SPDX-License-Identifier: GPL-2.0-only */
/* A card too slow for the chosen movie bitrate.
 *
 * Stock stops the clip and raises warning 37 from one place, 0x01F8320C. The
 * warning still shows. Then VIDEO BITRATE moves down one row, 720 to 600 to 500
 * to stock, so the next clip uses a rate this card has not failed at. The menu
 * shows the lower row. Choosing a higher one again tries it again. */
#include <stdint.h>
#include "pro_native_menus.h"
#include "pro_movie_limit.h"
#ifdef PRO_MOVIE_RAW
#include "pro_movie_raw.h"
#endif

#define BITRATE_ROW (*(const volatile uint8_t *)(uintptr_t)0x0089e100u)
enum { MOVIE_BITRATE_GROUP = 0x40b, ROW_500 = 0x20, ROW_720 = 0x22, WARN_WRITE_MOVIE = 37 };

uint32_t pro_movie_slow_card(uint32_t warning) {
    uint32_t r = ((uint32_t (*)(uint32_t))(uintptr_t)0x02126bb0)(warning);
    uint32_t row = BITRATE_ROW;
#ifdef PRO_MOVIE_RAW
    if (pro_movie_raw_rate()) return r;     /* a RAW clip doesn't use VIDEO BITRATE */
#endif
    if (row > ROW_500 && row <= ROW_720 && !pro_movie_rate_fits(row == ROW_720 ? 720000000u : 600000000u))
        row = ROW_500;                                                /* what it recorded */
    if (warning == WARN_WRITE_MOVIE && row >= ROW_500 && row <= ROW_720)
        (void)gfx_pro_hook_menu_commit(MOVIE_BITRATE_GROUP, row == ROW_500 ? 0u : row-1u);
    return r;
}

/* Remaining recording time for the added bitrates.
 *
 * Stock keeps the seconds for each size, frame rate and stock bitrate of both
 * cards in one table. 0x01F396D0 picks the entry, and it knows stock rates only.
 * With an added rate the entry belongs to the stock rate chosen before. The menu
 * and shooting screens read the table in two places, and both scale it here. A
 * third reader, 0x0228D700, still passes on the time of the stock rate. The
 * recorder does not use the table. It counts bytes against the free space of the
 * card (0x0233305C). */
#define UI_BLOCK 0x01c97eb8u
#define R8(a) (*(const volatile uint8_t *)(uintptr_t)(a))
#define SEC_TABLE 310u
#define SEC_PER_CARD 54u
enum { SEC_4K = 18, SEC_HIGH_SPEED = 36 };

__attribute__((used)) uint32_t pro_movie_seconds(uint32_t secs, uint32_t entry) {
    static const uint16_t rate[5] = {500u, 600u, 720u, 50u, 75u};
    uint32_t k = (uint32_t)BITRATE_ROW-ROW_500, ours, stock, size;
#ifdef PRO_MOVIE_RAW
    if (entry >= SEC_4K && entry < SEC_HIGH_SPEED && secs < 0x400000u && (ours = pro_movie_raw_rate())) {
        ours = secs*(400u >> (entry % 3u))/ours;
        return secs && !ours ? 1u : ours;
    }
#endif
    if (k >= 5u || entry >= SEC_HIGH_SPEED || secs >= 0x400000u) return secs; /* high speed keeps the stock rate */
    ours = rate[k];
    /* 4K with the output setting at 1 is recorded in Full HD (stock 0x0227C464). */
    size = entry < SEC_4K || R8(UI_BLOCK+0x573u) == 1u ? 7u : 8u;
    if (ours > 500u && !pro_movie_size_fits(size, ours*1000000u)) ours = 500u;   /* what it records */
    stock = (entry < SEC_4K ? 200u : 400u) >> (entry % 3u);
    ours = secs*stock/ours;
    return secs && !ours ? 1u : ours;           /* 0 means a full card to stock */
}

/* Replaces stock 0x01157C28(card info, entry, card). */
uint32_t pro_movie_seconds_get(const uint32_t *info, uint32_t entry, uint32_t card) {
    return pro_movie_seconds(info[SEC_TABLE+SEC_PER_CARD*card+entry], entry);
}

#if defined(__arm__)
/* Two loads at 0x03C4E18C, replaced by a far jump. r3 is the table entry, r6 its
 * number. r7 and r8 get the seconds of both cards. Stock goes on at 0x03C4E140,
 * where it sets r0 to r3 again, and it has saved lr. */
__attribute__((naked)) void pro_movie_seconds_draw(void) {
    __asm__ volatile(
        "ldr r8, [r3, #0x5b0]\n\t"
        "ldr r0, [r3, #0x4d8]\n\t" "mov r1, r6\n\t" "bl pro_movie_seconds\n\t" "mov r7, r0\n\t"
        "mov r0, r8\n\t" "mov r1, r6\n\t" "bl pro_movie_seconds\n\t" "mov r8, r0\n\t"
        "ldr pc, [pc, #-4]\n\t" ".word 0x03C4E140\n\t");
}
#endif

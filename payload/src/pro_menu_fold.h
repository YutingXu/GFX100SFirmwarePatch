/* SPDX-License-Identifier: GPL-2.0-only
 * Settings of ours whose choices stand in a stock list, below the stock choices. Included by pro_native_menus.c.
 * The packer reads this table and builds the longer lists. A setting named here has no row of its own.
 *
 * The stock choices keep their numbers and go to stock as before. Ours are PRO_FOLD_VAL + the saved value, are stored
 * under the setting's old number, and use its old group for every question. Choosing a stock one turns ours off.
 * CONNECTION MODE takes none: stock stores a choice there with OK, in code that knows its own five numbers only.
 * base is the stock choice ours stands on: it is stored too, and ours only shows while stock still has it. */
#define PRO_FOLD_VAL 0x60u
#define NO_BASE 0xFFu
typedef struct {
    uint16_t group;         /* stock list */
    uint8_t menu, base;
    uint8_t after;          /* listed below this stock choice */
    uint8_t like;           /* whose symbol it borrows */
    uint8_t drive;          /* a Drive mode: its value in the Drive list, and base is in pro_menu_drive.inc */
    uint8_t first;          /* the first choice listed. Stock draws a bar of up to seven symbols and none at all from eight */
    uint32_t icon;          /* on a Drive bar: symbol of value 0 */
} ProFold;

static const ProFold k_pro_fold[] __attribute__((used)) = {
    { 0x609u, PRO_MENU_DRIVE_SW_DGO, NO_BASE, 3u, 0u, 0x07u, 1u, PRO_ICON_DRIVE_HDR - 1u },     /* BKT */
    { 0x5E0u, PRO_MENU_STAR_TRAILS,  NO_BASE, 3u, 0u, 0x0Au, 2u, PRO_ICON_TRAILS_2 - 1u },      /* MULTI EXPOSURE */
#ifdef PRO_ES_SHORT
    { 0x5E1u, PRO_MENU_ES_SHORT,     1u,      1u, 1u, 0u, 1u, 0u },                             /* SHUTTER TYPE */
#endif
    { FUJI_DGRP_MOVIE_FMT, PRO_MENU_PRO_RECORD_MODE, NO_BASE, 3u, 3u, 0u, 1u, 0u },             /* FILE FORMAT */
};
#define PRO_FOLDS (sizeof(k_pro_fold) / sizeof(k_pro_fold[0]))
static const ProFold *fold_of_menu(uint32_t menu) {
    for (uint32_t i = 0; i < PRO_FOLDS; ++i) if (k_pro_fold[i].menu == menu) return &k_pro_fold[i];
    return 0;
}

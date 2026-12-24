/* SPDX-License-Identifier: GPL-2.0-only
 * The menu questions for choices of ours in a stock list (pro_menu_fold.h). Included by pro_native_menus.c. */
#if defined(__arm__)
#define STOCK_PRED(g, v)  ((uint32_t (*)(uint32_t, uint32_t))0x02170F44u)(g, v)
#define STOCK_STORE(g, v) ((void (*)(uint32_t, uint32_t))0x0215DEBCu)(g, v)
#else
#define STOCK_PRED(g, v)  0u
#define STOCK_STORE(g, v) ((void)0)
#define stock_menu_get(g) 0xFFu
#endif

static const ProFold *fold_of_group(uint16_t group) {
    for (uint32_t i = 0; i < PRO_FOLDS; ++i) if (k_pro_fold[i].group == group) return &k_pro_fold[i];
    return 0;
}
/* The fold a choice belongs to. 0 for a stock choice. */
static const ProFold *fold_of(uint16_t group, uint32_t value) {
    return value > PRO_FOLD_VAL && value < PRO_FOLD_VAL + 0x20u ? fold_of_group(group) : 0;
}
static uint16_t fold_own(const ProFold *f) { return (uint16_t)(PRO_DGRP_BASE + f->menu); }

/* 0 = can be chosen, 1 = greyed, 3 = not listed. */
static uint32_t fold_pred(const ProFold *f, uint32_t v) {
    if (v < f->first || (f->drive && movie_active())) return 3u;
    if (unsupported_row(fold_own(f), v) || !menu_option_available(f->menu, v)) return 3u;
    if (movie_choice_blocked(fold_own(f), v, 0u) || (!f->drive && blocked_by(f->menu, v) != PRO_NO_MENU)) return 1u;
    return f->base == NO_BASE ? 0u : STOCK_PRED(f->group, f->base);
}

/* The choice of ours that is on, 0 = a stock one is. */
static uint32_t fold_now(const ProFold *f) {
    const uint32_t v = gfx_pro_native_menus_get_val(f->menu);
    if (v < f->first || (f->drive && movie_active()) || unsupported_row(fold_own(f), v) || !menu_option_available(f->menu, v) ||
        movie_choice_blocked(fold_own(f), v, 0u)) return 0u;
    return f->base == NO_BASE || stock_menu_get(f->group) == f->base ? PRO_FOLD_VAL + v : 0u;
}

static uint32_t drive_store_menu(uint32_t menu, uint32_t v);
/* 1 = done, 0 = a stock choice, and stock stores it. */
static uint32_t fold_store(uint16_t group, uint32_t value) {
    const ProFold *f = fold_of(group, value);
    if (f) {
        const uint32_t v = value - PRO_FOLD_VAL;
        if (fold_pred(f, v)) return 1u;
        if (f->drive) return drive_store_menu(f->menu, v);
        if (f->base != NO_BASE) STOCK_STORE(group, f->base);        /* comes back here as a stock choice */
        (void)menu_store(fold_own(f), v);
        return 1u;
    }
    f = fold_of_group(group);
    if (f && !f->drive && gfx_pro_native_menus_get_val(f->menu)) (void)menu_store(fold_own(f), 0u);
    return 0u;
}

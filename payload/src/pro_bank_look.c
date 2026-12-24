/* SPDX-License-Identifier: GPL-2.0-only
 * Custom settings C1 to C6, each with its own film of ours. In RAM only: after power-on every
 * position shows the film that stock has stored for it.
 *
 * Our films sit on stock film 0 or 1. In C1 to C6 that film is only used, never stored, so the film stored in
 * the position stays. Stock reads the stored film in the hooked loader alone; pictures use the film in use.
 *
 * Stock keeps two copies of a bank's film (setting 0x451): a saved one and a working one. With
 * automatic update on, a choice goes to both and the saved one is read. With it off, a choice
 * goes to the working one, until stock copies the saved one back. Our film number sits beside
 * both copies and follows the same rules, so nothing here has to know when stock copies.
 * One film of ours per position, for photos and movies alike, by the rules of the photo film.
 *
 * NATURAL and NATURAL REPRO are no films. They use stock film 0 the same way in every position, the normal one
 * too, so the film chosen in FILM SIMULATION stays stored and STOCK brings it back. */
#include "pro_bank_look.h"
#include "pro_native_menus.h"

#define BANKS 7u
#define NORMAL 6u                                          /* every dial position but C1 to C6 */
#define STOCK_BANK   ((uint32_t (*)(void))0x01196DACu)
#define STOCK_FILM   ((void (*)(uint32_t))0x0115FDC4u)     /* the film in use */
#define STOCK_CODE   ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))0x01023538u) /* menu value to film in use */
#define STOCK_RULE   ((uint32_t (*)(uint32_t, uint32_t, uint32_t))0x0118AC24u)  /* mode, setting, film: the film forced in this mode */
#define NO_RULE      (*(const volatile uint8_t *)0x01CC0AAAu != 0u)
#define STOCK_SET    ((uint32_t (*)(uint32_t, uint32_t, uint32_t))0x01021450u)
#define STOCK_APPLY  ((void (*)(uint32_t))0x01195BA0u)     /* take all settings into use, as after a menu choice */
#define STOCK_REDRAW ((void (*)(void))0x023785DCu)          /* a new Live View picture */
#define AUTO_UPDATE  (*(const volatile uint8_t *)0x01CC4315u == 1u)
#define MODE         (*(const volatile uint8_t *)0x01C97EB8u)
#define MOVIE        (MODE == 44u)
#define LAST_BASE    ((volatile uint8_t *)0x0089A780u)      /* PRO_FSIM_LAST_BASE_PTR */

/* A look: our film, the stock film under it (0 or 1) and whether it was picked in movie mode. */
#define L_FILM 0x3Fu
#define L_BASE 0x40u
#define L_MOVIE 0x80u
static uint8_t s_saved[BANKS], s_working[BANKS], s_bank = NORMAL, s_shown;
static uint8_t s_before[BANKS];                             /* the look that was on before NATURAL */
static uint8_t s_borrowed;                                  /* the film in use is not the stored one */
static uint8_t s_ready;                                     /* a position has been taken into use since power-on */

static uint32_t bank_now(void) {
    uint32_t bank = STOCK_BANK();
    return bank < NORMAL ? bank : NORMAL;
}

static uint8_t *copy(uint32_t bank, uint32_t saved) { return &(saved ? s_saved : s_working)[bank]; }
static uint32_t read_saved(uint32_t bank) { return bank < NORMAL && AUTO_UPDATE; }

/* A 3D LUT or a log curve is on for every position and wins, so our film rests meanwhile. */
static uint32_t resting(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_CUSTOM_3D_LUT) || gfx_pro_native_menus_get_val(PRO_MENU_FLOG2_GAMUT);
}

/* Photos and movies have a stored film each. Only the one a look was picked over is replaced in use. */
static uint32_t natural(uint32_t look) {
    return (look & L_FILM) == PRO_FSIM_VAL_NATURAL || (look & L_FILM) == PRO_FSIM_VAL_NATURAL_REPRO;
}
static uint32_t based(uint32_t look) {
    return (s_bank < NORMAL || natural(look)) && look && !(look & L_MOVIE) == !MOVIE;
}
uint32_t pro_bank_based(void) { return based(s_shown); }

static void show(uint8_t look) {
    uint8_t film = look & L_FILM;
    s_shown = look;
    if (look) __atomic_store_n(LAST_BASE, (look & L_BASE) != 0u, __ATOMIC_RELEASE);
    if (__atomic_exchange_n(&g_pro_menu_state.pro_film_sim_mode, film, __ATOMIC_ACQ_REL) != film) STOCK_REDRAW();
}

void pro_bank_store(uint32_t chosen) {
    uint8_t look = __atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE);
    if (!chosen && look == (s_shown & L_FILM)) return;
    if (look) look |= (__atomic_load_n(LAST_BASE, __ATOMIC_ACQUIRE) ? L_BASE : 0u) | (MOVIE ? L_MOVIE : 0u);
    s_shown = look;
    *copy(s_bank, 0u) = look;
    if (read_saved(s_bank)) *copy(s_bank, 1u) = look;
}

/* 0x0118B454: stock takes the film stored in the current position into use. */
void gfx_pro_bank_film(uint32_t film) {
    uint32_t rests = resting();                             /* also sets up the menu state */
    s_ready = 1u;
    pro_bank_store(0u);
    s_bank = (uint8_t)bank_now();
    uint8_t look = rests ? 0u : *copy(s_bank, read_saved(s_bank));
    s_borrowed = (uint8_t)based(look);
    if (s_borrowed) {
        film = STOCK_CODE(0x451u, (look & L_BASE) != 0u, 0u, 3u);
        if (!NO_RULE) film = STOCK_RULE(MODE, 0x451u, film);    /* as stock does with its own, 0x0118B4F8 */
    }
    STOCK_FILM((uint8_t)film);
    show(look);
}

/* 0x021694BC: stock stores the film picked in the menu. Ours is not a stock film, so C1 to C6 keep theirs. */
uint32_t gfx_pro_bank_keep(uint32_t id, uint32_t value, uint32_t area) {
    if ((id == 0x451u || id == 0x454u) && bank_now() < NORMAL &&
        __atomic_load_n(&g_pro_menu_state.pro_film_sim_mode, __ATOMIC_ACQUIRE)) return 1u;
    return STOCK_SET(id, value, area);
}

/* For BACK in a list: both copies, the look shown and the position they belong to. */
void pro_bank_copy(uint8_t *v, uint32_t set) {
    for (uint32_t i = 0; i < BANKS; ++i) {
        if (set) { s_saved[i] = v[i]; s_working[i] = v[BANKS + i]; }
        else { v[i] = s_saved[i]; v[BANKS + i] = s_working[i]; }
    }
    if (set) s_shown = v[2u * BANKS];
    else { v[2u * BANKS] = s_shown; v[2u * BANKS + 1u] = s_bank; v[2u * BANKS + 2u] = (uint8_t)bank_now(); }
}

void pro_bank_rest(void) {
    uint8_t look = resting() ? 0u : *copy(NORMAL, 0u);
    if (bank_now() < NORMAL || s_borrowed || natural(look)) STOCK_APPLY(0u);   /* ends in gfx_pro_bank_film */
    else show(look);
}

void pro_bank_pipeline(uint32_t film) {
    if (!s_ready) s_bank = (uint8_t)bank_now();
    pro_bank_store(0u);
    uint8_t was = *copy(s_bank, read_saved(s_bank));        /* not s_shown, which is 0 while a look rests */
    if (!film && !natural(was)) return;
    if (film && !natural(was)) s_before[s_bank] = was;
    uint8_t look = film ? (uint8_t)film : s_before[s_bank];
    *copy(s_bank, 0u) = look;
    if (read_saved(s_bank)) *copy(s_bank, 1u) = look;
    STOCK_APPLY(0u);                                        /* ends in gfx_pro_bank_film, which shows it */
    show(resting() ? 0u : look);                            /* and here in a mode where stock takes no film */
}

/* Stock has copied a film to the saved and the working copy of `to`. At power-on it does so for all six
 * positions, before the menu state exists and with no film of ours to copy. */
__attribute__((used)) void pro_bank_copied(uint32_t from, uint32_t to, uint32_t factory, uint32_t saved) {
    if (!s_ready || from >= BANKS || to >= BANKS) return;
    pro_bank_store(0u);
    uint8_t look = factory == 1u ? 0u : *copy(from, from < NORMAL && saved);
    s_before[to] = factory == 1u ? 0u : s_before[from];
    *copy(to, 0u) = look;
    if (to < NORMAL) *copy(to, 1u) = look;
    if (to == s_bank && !resting()) show(look);
}

/* 0x011535DC: the call that stores a copied film. Stock's copy routine holds: r6 from, r4 to, r5 1 = factory value,
 * r7 1 = from the saved copy. One argument is on the stack. */
#if defined(__arm__)
__attribute__((naked)) void gfx_pro_tramp_bank_copy(void) {
    __asm__ volatile(
        "push   {r4, lr}\n"
        "sub    sp, sp, #8\n"
        "ldr    r12, [sp, #16]\n"
        "str    r12, [sp]\n"
        "movw   r12, #0x4DD0\n"
        "movt   r12, #0x010B\n"
        "blx    r12\n"
        "mov    r0, r6\n"
        "mov    r1, r4\n"
        "mov    r2, r5\n"
        "mov    r3, r7\n"
        "bl     pro_bank_copied\n"
        "add    sp, sp, #8\n"
        "pop    {r4, pc}\n");
}
#endif

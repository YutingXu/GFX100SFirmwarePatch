/* SPDX-License-Identifier: GPL-2.0-only
 * BACK in a list brings back the choice that was set when the list was opened, as in the stock lists.
 * Stock only takes its own values back, and our store hook gets no call for BACK.
 *
 * The first choice stored in a list keeps a copy of everything our lists can change. The first question
 * asked from another list tells how this one was left. BACK, and nothing else changed since: restore.
 * Any other way out, or any doubt: drop the copy, and the choice stays.
 *
 * Lists on an Fn key (type 3) close the menu before we are asked anything. Our hook is on the call with which
 * stock itself takes its settings back while such a list is still open.
 *
 * DRIVE on its button closes the menu too, and is handled the same way.
 *
 * The value lists of the Q menu (type 2) have code of their own in stock, for BACK. Our hook is on that call.
 *
 * BACK does NOT cancel here, and a choice of ours stays: SOFT SLEEP, and FILM SIMULATION, where stock's own films stay too.
 * A film list has a copy all the same, for USER .CUBE without its file. */
#if defined(__arm__)
#define CANCEL_LIST  (*(const volatile uint32_t *)0x01B07E7Cu)
#define CANCEL_OPEN  (*(const volatile uint8_t *)0x01B08A24u)
#define CANCEL_EVENT (*(const volatile uint32_t *)0x01CB6B70u)
enum { EV_OK = 1u, EV_BACK = 9u, EV_RIGHT = 0x3Cu, UI_TASK = 1u };

typedef struct {
    uint8_t state[sizeof(ProNativeMenuState) - offsetof(ProNativeMenuState, values)];
    uint8_t movie[4];
    uint8_t rate, rate_play;                /* s_rate_chosen, s_rate_play. The rates themselves are stock's to bring back */
    uint8_t af[AFOPT_COUNT];
    int8_t lens[10];
    uint8_t bank[PRO_BANK_COPY];            /* films of C1 to C6 */
    uint8_t position;                       /* mode dial. Turned meanwhile: nothing is brought back */
    uint8_t base;                           /* stock film under ours, 0 or 1 */
    uint8_t mf_mode, mf_option;
    uint8_t drive[DRIVE_MODES];             /* the values the Drive modes start with */
#ifdef PRO_SAVED_SERIES
    uint8_t ser_mode, ser_option;
#endif
} MenuCopy;
static MenuCopy s_before, s_after;
static uint32_t s_copy_list, s_copy_fn, s_copy_valid, s_store_depth;

#define CP_MODE(m) (offsetof(ProNativeMenuState, m) - offsetof(ProNativeMenuState, values))

/* 0 in an interrupt. */
static uint32_t cancel_task(void) { return ((uint32_t (*)(void))0x00057E58u)(); }

static void cancel_read(MenuCopy *c) {
    for (uint32_t i = 0; i < sizeof c->state; ++i) c->state[i] = __atomic_load_n(&g_pro_menu_state.values[0] + i, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < 4u; ++i) c->movie[i] = PRO_VID_BR_MODE_PTR[i];
    c->rate = s_rate_chosen;
    c->rate_play = s_rate_play;
    for (uint32_t i = 0; i < AFOPT_COUNT; ++i) c->af[i] = (uint8_t)pro_af_option(i);
    pro_lens_values(c->lens, 0u);
    if (pro_bank_copy) pro_bank_copy(c->bank, 0u);
    else for (uint32_t i = 0; i < PRO_BANK_COPY; ++i) c->bank[i] = 0u;
    c->position = *(const volatile uint8_t *)0x01CC0AA7u;
    c->base = *PRO_FSIM_LAST_BASE_PTR;
    for (uint32_t i = 0; i < DRIVE_MODES; ++i) c->drive[i] = s_drive_last[i];
    c->mf_mode = (uint8_t)pro_mf_mode();
    c->mf_option = (uint8_t)pro_mf_option(c->mf_mode);
#ifdef PRO_SAVED_SERIES
    c->ser_mode = (uint8_t)pro_ser_mode();
    c->ser_option = (uint8_t)pro_ser_option(c->ser_mode);
#endif
}

static uint32_t cancel_same(const MenuCopy *a, const MenuCopy *b) {
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    for (uint32_t i = 0; i < sizeof *a; ++i) if (p[i] != q[i]) return 0u;
    return 1u;
}

/* The open list if it is one of those above, else 0. */
static uint32_t cancel_list(void) {
    uint32_t list = CANCEL_LIST;
    if (!CANCEL_OPEN || (list & 3u) || !((list >= 0x00860000u && list < 0x0089F000u) ||
                                         (list >= 0x01000000u && list < 0x04000000u))) return 0u;
    const FujiMenuTable *t = (const FujiMenuTable *)(uintptr_t)list;
    if (pro_af_group(t->disp_grp)) return list;
    /* DRIVE: the open list is the bar of the mode under the cursor. All of them count as one list, the one above them. */
    if (drive_of_group(t->disp_grp) || is_stock_drive_child_dgrp(t->disp_grp) || t->disp_grp == FUJI_DGRP_DRV_PIXEL_SHIFT)
        return (uint32_t)(uintptr_t)t->parent;
    if (t->disp_grp == FUJI_DGRP_DRV_MENU) return list;         /* that one itself, on the way from bar to bar */
    if (fold_of_group(t->disp_grp)) return list;
    if (is_pro_dgrp(t->disp_grp)) {
#ifdef PRO_USB_DIAGNOSTICS
        if (t->disp_grp == PRO_DGRP_BASE + PRO_MENU_USB_DIAG) return 0u;
#endif
        return t->disp_grp == PRO_DGRP_BASE + PRO_MENU_SOFT_SLEEP ? 0u : list;
    }
    switch (t->disp_grp) {
        case FUJI_DGRP_DRANGE: case FUJI_DGRP_DRP: case FUJI_DGRP_SMOOTH_SKIN: case FUJI_DGRP_RAW_REC:
        case FUJI_DGRP_MOVIE_PIXEL: case FUJI_DGRP_MOVIE_FPS: case FUJI_DGRP_MOVIE_BITRATE:
        case FUJI_DGRP_FACE_EYE: case FUJI_DGRP_MOV_FACE_EYE: case FUJI_DGRP_EYE_PRIO: case FUJI_DGRP_MOV_EYE_PRIO:
        case FUJI_DGRP_MF_ASSIST: case FUJI_DGRP_MOV_MF_ASSIST:
        case FUJI_DGRP_FILM_SIM: case FUJI_DGRP_MOV_FILM_SIM: return list;
        default: return 0u;
    }
}

static uint32_t s_asked[PRO_CARD_KINDS];                    /* files on their way when the copy was made */
static uint8_t s_opening;                                   /* the store with which stock opens a list */

/* Before anything of the outermost store is written. OK and RIGHT confirm what was chosen so far. */
static uint32_t s_film;                                     /* stock's own film when the copy was made */
static void cancel_begin(uint16_t disp_grp) {
    MenuCopy now;
    uint32_t list = pro_card_applying() ? 0u : cancel_list();                          /* a finished file is no choice in this list */
    uint32_t type = list ? ((const FujiMenuTable *)(uintptr_t)list)->menu_type : 0u;
    uint32_t event = type == 2u || type == 13u ? 0u : CANCEL_EVENT;                    /* RIGHT is a step in the Q menu and in DRIVE */
    uint32_t had = __atomic_load_n(&s_copy_valid, __ATOMIC_ACQUIRE) && s_copy_list == list;
    s_opening = list && !had && !is_film_sim_group(disp_grp) && (event == EV_OK || event == EV_RIGHT);
    if (!list) { __atomic_store_n(&s_copy_valid, 0u, __ATOMIC_RELEASE); return; }
    cancel_read(&now);
    if (__atomic_load_n(&s_copy_valid, __ATOMIC_ACQUIRE) && s_copy_list == list && event != EV_OK && event != EV_RIGHT &&
        cancel_same(&now, &s_after)) return;
    __atomic_store_n(&s_copy_valid, 0u, __ATOMIC_RELEASE);
    s_before = now;
    if (is_film_sim_group(disp_grp)) s_film = stock_menu_get(disp_grp);
    pro_card_asked(s_asked);
    s_copy_list = list;
    s_copy_fn = is_film_sim_group(disp_grp) ? 3u : type == 3u || list == FUJI_TBL_DRIVE_ADDR ? 1u : type == 2u ? 2u : 0u;
    __atomic_store_n(&s_copy_valid, 1u, __ATOMIC_RELEASE);
}

/* Stock opens a list by storing the row in use. Nothing is read for that. */
static uint32_t card_kept(uint32_t idx, uint32_t v) { return s_opening && s_before.state[idx] == v; }

/* May this build and the camera's present size and rate have the old value? Asked before anything is written. */
static uint32_t cancel_value_ok(uint32_t idx, uint32_t v) {
    if (idx == PRO_MENU_SOFT_SLEEP) return 0u;
#ifdef PRO_USB_DIAGNOSTICS
    if (idx == PRO_MENU_USB_DIAG) return 0u;
#endif
    if (idx == PRO_MENU_ASYNC_CLARITY) {
#ifdef PRO_CLARITY_AHEAD
        if (v == CLARITY_AHEAD_SAVED) return 1u;
#endif
        return v == 0u;
    }
#ifndef PRO_USB_SSD
    if (idx == PRO_MENU_USBC_TETHER_UVC && v > 1u) return 0u;
#endif
    if ((idx == PRO_MENU_PRO_VID_BITRATE || (idx == PRO_MENU_PRO_RECORD_MODE && v == 7u)) &&
        movie_choice_blocked((uint16_t)(PRO_DGRP_BASE + idx), v, 0u)) return 0u;
    return menu_option_available(idx, v);
}

static uint32_t cancel_movie_ok(const MenuCopy *b, const MenuCopy *a) {
    uint32_t br = b->movie[0], pix = b->movie[1], fps = b->movie[2];
    if (b->movie[3] != a->movie[3]) return 0u;                          /* no list of ours sets it */
    if (br != a->movie[0] && br && movie_choice_blocked(FUJI_DGRP_MOVIE_BITRATE, br, 0u)) return 0u;
    if (pix != a->movie[1] && pix) {
        if (!IS_GATE_ROW(pix) || !HAS_GATE_ROW(pix) || FUJI_UI_BLOCK[0] != 44u || FUJI_UI_BLOCK[0x6c] != 8u ||
            FUJI_UI_BLOCK[0x70] != 2u ||
            pro_movie_rate(FUJI_UI_BLOCK) > (uint32_t)(pix == PRO_MOV_PIX_FULL ? PRO_GATE_FULL_LAST : PRO_GATE_43_LAST)) return 0u;
    }
    if (fps != a->movie[2] && fps)
        return fps == PRO_MOV_FPS_VAL_BASE && HAS_75P && fhd_shown() && pro_movie_rate(FUJI_UI_BLOCK) == FUJI_MOV_FPS_5994;
    return 1u;
}

static void cancel_restore(void) {
    const MenuCopy *b = &s_before, *a = &s_after;
    for (uint32_t i = 0; i < PRO_VALUE_COUNT; ++i)
        if (b->state[i] != a->state[i] && !cancel_value_ok(i, b->state[i])) return;
    uint32_t film = b->state[CP_MODE(pro_film_sim_mode)], new_film = film != a->state[CP_MODE(pro_film_sim_mode)];
    if (new_film && film && unsupported_row(FUJI_DGRP_FILM_SIM, film)) return;
    if (!cancel_movie_ok(b, a)) return;
    /* The only step that can refuse, and it writes nothing then. */
    if ((b->mf_mode != a->mf_mode || b->mf_option != a->mf_option) && !pro_mf_select(b->mf_mode, b->mf_option)) return;
#ifdef PRO_SAVED_SERIES
    (void)pro_ser_select(b->ser_mode, b->ser_option);                   /* a pair that was set before: always taken */
#endif

    for (uint32_t i = 0; i < DRIVE_MODES; ++i) s_drive_last[i] = b->drive[i];
    pro_lens_values((int8_t *)(uintptr_t)b->lens, 1u);                  /* before the option that uses it */
    for (uint32_t i = 0; i < AFOPT_COUNT; ++i)
        if (b->af[i] != a->af[i]) __atomic_store_n(g_pro_af_option + i, b->af[i], __ATOMIC_RELEASE);
    s_rate_chosen = b->rate;
    s_rate_play = b->rate_play;
    for (uint32_t i = 0; i < 4u; ++i)
        if (b->movie[i] != a->movie[i]) __atomic_store_n(PRO_VID_BR_MODE_PTR + i, b->movie[i], __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < sizeof b->state; ++i)
        if (b->state[i] != a->state[i]) __atomic_store_n(&g_pro_menu_state.values[0] + i, b->state[i], __ATOMIC_RELEASE);
    if (b->base != a->base) __atomic_store_n(PRO_FSIM_LAST_BASE_PTR, b->base, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_pro_menu_state.commit_count, 1u, __ATOMIC_RELAXED);
    pro_menu_dmb_sy();

    /* What the store hook does after such a choice. */
#define CHANGED(idx) (b->state[idx] != a->state[idx])
    if (CHANGED(PRO_MENU_GLASS_EFFECT)) gfx_pro_ui_set_glass((uint8_t)(b->state[PRO_MENU_GLASS_EFFECT] != 0u));
    if (CHANGED(PRO_MENU_STARLIGHT_MODE)) gfx_pro_ui_set_starlight((uint8_t)(b->state[PRO_MENU_STARLIGHT_MODE] != 0u));
    if (CHANGED(PRO_MENU_TIMECODE) && gfx_pro_tc_set_menu_mode) gfx_pro_tc_set_menu_mode(b->state[PRO_MENU_TIMECODE]);
    if (CHANGED(PRO_MENU_AUDIO_PRO_DSP) && gfx_pro_audio_filter_chosen) gfx_pro_audio_filter_chosen();
    if (CHANGED(PRO_MENU_CUSTOM_3D_LUT) || CHANGED(PRO_MENU_FLOG2_GAMUT) || new_film) {
        if (pro_bank_copy) pro_bank_copy((uint8_t *)(uintptr_t)b->bank, 1u);
        if (pro_bank_rest) pro_bank_rest();
    }
    if (CHANGED(PRO_MENU_CUSTOM_3D_LUT) || CHANGED(PRO_MENU_FLOG2_GAMUT) || CHANGED(PRO_MENU_CUSTOM_RECIPES) || new_film)
        refresh_live_view();                                           /* or the look just taken back stays on the screen */
    /* The movie size and rate are not sent from here. Stock asks the gate about the row in use next (mode 3) and then
     * sends them itself. A second request leaves the menu page empty, or the size just left on the screen. */
#undef CHANGED
}

/* From the get and gate hooks. By then stock has its own values back. */
static void cancel_check(void) {
    if (!__atomic_load_n(&s_copy_valid, __ATOMIC_ACQUIRE)) return;
    if (!CANCEL_OPEN) {                                                 /* the menu is closed: from any task */
        __atomic_store_n(&s_copy_valid, 0u, __ATOMIC_RELEASE);
        return;
    }
    if (cancel_task() != UI_TASK || s_store_depth || cancel_list() == s_copy_list) return;
    MenuCopy now;
    cancel_read(&now);
    uint32_t back = !s_copy_fn && CANCEL_EVENT == EV_BACK && cancel_same(&now, &s_after);
    if (__atomic_exchange_n(&s_copy_valid, 0u, __ATOMIC_ACQ_REL) && back) {
        pro_card_back(s_asked);
        ++s_store_depth;                    /* a store by the stock code called here must not start a copy */
        cancel_restore();
        --s_store_depth;
    }
}

/* 0x0215BCEC, a menu or a list on a key opens (0), and 0x0215BD04, it closes: 0 = stock keeps its settings,
 * 1 = it takes them back. A copy ends here either way, so the same list opened again starts anew. */
void gfx_pro_menu_closing(uint32_t back) {
    ((void (*)(uint32_t))0x0117390Cu)(back);
    if (cancel_task() != UI_TASK || s_store_depth) return;
    if (!__atomic_exchange_n(&s_copy_valid, 0u, __ATOMIC_ACQ_REL) || back != 1u || s_copy_fn != 1u || cancel_list() != s_copy_list) return;
    MenuCopy now;
    cancel_read(&now);
    if (!cancel_same(&now, &s_after)) return;
    pro_card_back(s_asked);
    ++s_store_depth;
    cancel_restore();
    --s_store_depth;
}

/* 0x0215BD44: a value list of the Q menu closes with key 0x22 (BACK) or 0x24, the two with which stock takes its own
 * values back. The tiles are the open list by now. */
void gfx_pro_menu_q_back(void) {
    uint32_t ui = cancel_task() == UI_TASK && !s_store_depth, back = 0u;
    if (ui && __atomic_exchange_n(&s_copy_valid, 0u, __ATOMIC_ACQ_REL) && s_copy_fn == 2u &&
        CANCEL_LIST == (uint32_t)(uintptr_t)((const FujiMenuTable *)(uintptr_t)s_copy_list)->parent) {
        MenuCopy now;
        cancel_read(&now);
        back = cancel_same(&now, &s_after);
    }
    if (ui) ++s_store_depth;
    ((void (*)(void))0x02153ED0u)();                                    /* stock takes its own values back first */
    if (back) {
        pro_card_back(s_asked);
        cancel_restore();
    }
    if (ui) --s_store_depth;
}

/* After cancel_check. A file is complete: the UI task repeats the choice here, unless BACK could still cancel one. */
static void card_check(void) {
    if (!pro_card_due() || cancel_task() != UI_TASK || s_store_depth || __atomic_load_n(&s_copy_valid, __ATOMIC_ACQUIRE)) return;
    pro_card_apply(!CANCEL_OPEN);
}

/* A row that needs a file was stepped on or chosen. Its file is still read, or was refused: what was on when the list was
 * opened is on again, and not the row the cursor came over on its way. A good file is chosen later, by pro_card_apply. */
static uint32_t card_waits(uint16_t disp_grp, uint32_t item_val, uint32_t handled) {
    /* In a film list stock has stored the films on the way itself, so it stores the earlier one now (2 + value). */
    const uint32_t film = is_film_sim_group(disp_grp) && item_val == PRO_FSIM_VAL_USER_CUBE_LUT;
    const uint32_t kind = film ? PRO_CARD_LUT : is_pro_dgrp(disp_grp) ? card_kind((uint32_t)disp_grp - PRO_DGRP_BASE) : PRO_CARD_KINDS;
    if (kind == PRO_CARD_KINDS || s_opening || !s_copy_valid || !pro_card_row(kind)) return handled;
    cancel_read(&s_after);
    cancel_restore();
    return film ? 2u + s_film : handled;
}

/* Stores nest: a movie size can store a rate first. */
uint32_t gfx_pro_hook_menu_commit(uint16_t disp_grp, uint32_t item_val) {
    uint32_t ui = cancel_task() == UI_TASK;
    if (ui && !s_store_depth++) cancel_begin(disp_grp);
    uint32_t handled = menu_store(disp_grp, item_val);
    if (ui && s_store_depth == 1u) handled = card_waits(disp_grp, item_val, handled);
    if (ui && !--s_store_depth) { s_opening = 0u; cancel_read(&s_after); }
    return handled;
}
#define MENU_STORE static uint32_t menu_store
#else
static void cancel_check(void) {}
static void card_check(void) {}
enum { s_opening = 0 };
static uint32_t card_kept(uint32_t idx, uint32_t v) { (void)idx; (void)v; return 0u; }
static uint32_t menu_store(uint16_t disp_grp, uint32_t item_val);
uint32_t gfx_pro_hook_menu_commit(uint16_t disp_grp, uint32_t item_val) { return menu_store(disp_grp, item_val); }
#define MENU_STORE static uint32_t menu_store
#endif

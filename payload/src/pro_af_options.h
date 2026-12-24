/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_AF_OPTIONS_H
#define PRO_AF_OPTIONS_H
#include <stdint.h>

/* Autofocus choices in AF/MF SETTING. Kept in this slot's .bss, so every start
 * and every slot change begins with the stock behaviour (0). */
enum {
    AFOPT_SWEEP,       /* 0 stock, 1 at most 4 samples, 2 at most 3 */
    AFOPT_EYE_RETRY,   /* 0 off, 1 on */
    AFOPT_EYE_CHOICE,  /* 0 stock, 1 near eye, 2 far eye */
    AFOPT_SUBJ_HOLD,   /* 0 off, 1 keep the same subject through crossings */
    AFOPT_PREDICT,     /* 0 stock, 1 newer interval rule */
#ifdef PRO_PEOPLE
    AFOPT_PEOPLE,      /* 0 HUMAN is the stock detector alone, 1 our models help while it finds no face */
#endif
#ifdef PRO_SECOND_LOOK
    AFOPT_LOOK,        /* 0 one look at the whole picture, 1 a second, closer look where the first is not enough */
#endif
    AFOPT_COUNT,
    AFOPT_FIRST = 0x820, AFOPT_PARENT = 0x350, AFOPT_TABLE_BYTES = 320, AFOPT_CHOICES = 3
};
/* g_pro_af_uses, 32-bit words read over USB after a test. */
enum {
    AFCNT_SWEEP, AFCNT_SWEEP_LIMITED, AFCNT_SWEEP_STOCK, AFCNT_SWEEP_USED,  /* calls, ours below stock's, last stock, last returned */
    AFCNT_EYE, AFCNT_EYE_CHOSEN, AFCNT_EYE_OTHER, AFCNT_EYE_LAST,           /* calls, decided by us, other than stock's, last eye */
    AFCNT_RETRY, AFCNT_RETRY_FOUND,                                         /* second searches, second eye found */
    AFCNT_COUNT
};
extern uint32_t g_pro_af_uses[AFCNT_COUNT];
extern uint8_t g_pro_af_option[AFOPT_COUNT];
extern const uint8_t g_pro_af_option_counts[AFOPT_COUNT];

static inline int pro_af_group(uint16_t group) {
    return group >= AFOPT_FIRST && group < AFOPT_FIRST + AFOPT_COUNT;
}
static inline int pro_af_parent(uint32_t item) {
    return item >= AFOPT_PARENT && item < AFOPT_PARENT + AFOPT_COUNT;
}
static inline uint32_t pro_af_option(unsigned k) {
    return __atomic_load_n(g_pro_af_option + k, __ATOMIC_RELAXED);
}
static inline uint32_t pro_af_pred(uint32_t option, uint32_t value) {   /* 0 selectable, 1 grey */
    return option >= AFOPT_COUNT || value >= g_pro_af_option_counts[option];
}
static inline uint32_t pro_af_commit(uint32_t option, uint32_t value) { /* always handled here */
    if (!pro_af_pred(option, value))
        __atomic_store_n(g_pro_af_option + option, (uint8_t)value, __ATOMIC_RELEASE);
    return 1;
}

/* Subject detection (pro_subject.c). */
uint32_t gfx_af_target_owned(void);
#endif

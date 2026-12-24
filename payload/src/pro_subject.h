/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_SUBJECT_H
#define PRO_SUBJECT_H
#include "pro_subject_nn.h"

/* Read by the operator over USB. Plain values, no pointers to follow. */
typedef struct {
    uint32_t magic;          /* "SBJ2" */
    uint32_t mode;           /* menu choice 0..5 */
    uint32_t model;          /* kinds the loaded file finds, bit = kind (2 person 3 bird 4 animal 5 vehicle) */
    uint32_t load_error;     /* 0 none, 1 card gave no answer, 2 no file, 3 damaged or unfit file, 4 memory changed later */
    uint32_t passes, runs;   /* stock face passes seen, finished detections */
    uint32_t run_us;         /* processor time of the last detection, all its parts */
    uint32_t worst_us;       /* longest time taken from one stock pass */
    uint32_t late_ms;        /* age of the last answer when it was used */
    uint32_t skipped;        /* detections saved because nothing moved */
    uint32_t image, width, height, format;
    uint32_t boxes, owns;    /* boxes handed over in this pass, 1 while they are the target */
    SnnBox best;             /* last target: place, margin above cutoff, kind */
    int32_t top[4];          /* best score of each class in the last run, 1/256, minus its cutoff */
    uint32_t why, why_ms;    /* a SUBJ_WHY, why there is no answer of ours, and since when. Written by the face task only */
    uint32_t dropped;        /* detections given up because they took too long */
} SubjReport;
extern SubjReport g_pro_subj_report;
/* No answer always has a reason. 0 and 1 are normal, the others are faults once they last. */
enum {
    SUBJ_WHY_NONE,           /* it works: the last detection is complete, with or without a target */
    SUBJ_WHY_STOCK_FACE,     /* the camera found a face itself, a moment ago at most */
    SUBJ_WHY_NO_FILE,        /* not on card 1 or 2 */
    SUBJ_WHY_BAD_FILE,       /* damaged, wrong kind, or changed in memory */
    SUBJ_WHY_CARD_FAULT,     /* a card call got no answer or a file could not be closed: restart */
    SUBJ_WHY_CARD_BUSY,      /* clip, photos, a place for files taken, or a computer on the USB cable */
    SUBJ_WHY_LOADING,
    SUBJ_WHY_NO_PICTURE,     /* stock's small picture has no usable address or size */
    SUBJ_WHY_TOO_SLOW,       /* detections started, none finished in time */
    SUBJ_WHY_STARTING        /* loaded, first detection not finished yet */
};
#ifdef PRO_SECOND_LOOK
/* SECOND LOOK, read over USB. Written by the face task only, and only while the setting is on. Counts run since the start. */
enum { LOOK_AT_TARGET, LOOK_AT_BOX, LOOK_AT_GUESS, LOOK_PLACES };
typedef struct {
    uint32_t magic;          /* "SBL1" */
    uint32_t usable;         /* 1 the loaded file has cutoffs for it, 2 paused after three that took too long */
    uint32_t first;          /* finished first looks */
    uint32_t enough;         /* of those: the followed subject was seen, nothing more to do */
    uint32_t low;            /* of those: score under the file's limit, a closer look could not help */
    uint32_t looks[LOOK_PLACES], hits[LOOK_PLACES];   /* finished closer looks by place, and those that found a subject */
    uint32_t dropped;        /* closer looks given up because they took longer than LOOK_MS */
    uint32_t passes;         /* stock face passes that worked on a closer look */
    uint32_t pass_us, pass_worst_us;   /* time taken from such a pass: last, longest */
    uint32_t crop_us, crop_worst_us;   /* cutting out the picture, part of pass_us */
    uint32_t first_us, look_us;        /* processor time of the last first look and of the last closer look */
    uint32_t look_ms, look_worst_ms;   /* from the start of a closer look to its answer: last, longest */
    uint32_t gap_ms, gap_worst_ms;     /* between two stock passes while a detection ran: last, longest */
    int32_t part, sum, cutoff;         /* last closer look: score taken over from the first look, sum, its cutoff */
    uint32_t place;                    /* where it looked, LOOK_AT_ */
    uint16_t crop[4];                  /* left, top, width, height in preview pixels */
    uint8_t af[8];                     /* stock's bytes, unchanged: AF mode, X, Y, width, height, picture format, 0, 0 */
} SubjLook;
extern SubjLook g_pro_subj_look;
#endif
enum { SUBJ_BADGE_LOOKING, SUBJ_BADGE_FOUND, SUBJ_BADGE_NO_MODEL, SUBJ_BADGE_STOPPED };
/* For the badge: state in the low byte, kind found in the next. */
uint32_t gfx_subj_badge(void);
#ifdef PRO_SUBJECT_BENCH
void gfx_subject_bench(SnnWork *w);
#endif
#endif

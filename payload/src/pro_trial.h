/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_TRIAL_H
#define PRO_TRIAL_H
#include <stdint.h>

/* These are action groups, independent of the 56 camera settings. */
enum {
    TRIAL_MOVIE, TRIAL_RAW, TRIAL_STILLS, TRIAL_ASSIST, TRIAL_MEDIA, TRIAL_SYSTEM,
    TRIAL_STACK, TRIAL_CONTROL,
    TRIAL_BURST, TRIAL_ROUTE, TRIAL_CODEC, TRIAL_EXTRA, TRIAL_LSRAW, TRIAL_ALL, TRIAL_GROUPS,
    TRIAL_FIRST = 0x811, TRIAL_PARENT = 0x338,
    TRIAL_ACTIONS = 8, TRIAL_DETAIL = 8, TRIAL_TABLE_BYTES = 768,
    TRIAL_VERSION = 4
};
typedef struct {
    uint32_t sequence, version, group, count;
    uint32_t tested, passed, last, result;
    uint32_t detail[TRIAL_ACTIONS][TRIAL_DETAIL];
} ProTrialRecord;

extern ProTrialRecord g_pro_trial_results[TRIAL_GROUPS];
uint32_t pro_trial_cinema(uint32_t, uint32_t *);
uint32_t pro_trial_nd(uint32_t, uint32_t *);
uint32_t pro_trial_stills(uint32_t, uint32_t *);
uint32_t pro_trial_assist(uint32_t, uint32_t *);
uint32_t pro_trial_media(uint32_t, uint32_t *);
uint32_t pro_trial_system(uint32_t, uint32_t *);
uint32_t pro_trial_stack(uint32_t, uint32_t *);
uint32_t pro_trial_monitor(uint32_t, uint32_t *);
uint32_t pro_trial_control(uint32_t, uint32_t *);
uint32_t pro_trial_image_extra(uint32_t, uint32_t *);
uint32_t pro_trial_burst(uint32_t, uint32_t *);
uint32_t pro_trial_route(uint32_t, uint32_t *);
uint32_t pro_trial_codec(uint32_t, uint32_t *);
uint32_t pro_trial_extra(uint32_t, uint32_t *);
uint32_t pro_trial_lsraw(uint32_t, uint32_t *);
uint32_t pro_trial_pred(uint32_t group, uint32_t selection);
uint32_t pro_trial_get(uint32_t group);
uint32_t pro_trial_commit(uint32_t group, uint32_t selection);

static inline int pro_trial_group(uint16_t disp_grp) {
    return disp_grp >= TRIAL_FIRST && disp_grp < TRIAL_FIRST + TRIAL_GROUPS;
}
#endif

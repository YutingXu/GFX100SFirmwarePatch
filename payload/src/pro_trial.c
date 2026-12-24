/* SPDX-License-Identifier: GPL-2.0-only
 * Explicit Playback commands run fixed fixtures. No live setting is written
 * and no capture, card or connection is required by the tests. */
#include "pro_trial.h"
#include "pro_native_menus.h"

_Static_assert(TRIAL_PARENT == PRO_ITEM_VAL_LAST+1, "parent ID overlap");
_Static_assert(TRIAL_FIRST+TRIAL_GROUPS <= FUJI_DISP_GRP_LIMIT, "menu group overflow");
_Static_assert(sizeof(ProTrialRecord) == 288, "feature test record");
_Static_assert(TRIAL_ALL <= TRIAL_ACTIONS * 2 && TRIAL_DETAIL == 8, "aggregate record overflow");
_Static_assert(32 + (TRIAL_ACTIONS+5)*56 <= TRIAL_TABLE_BYTES, "menu storage");

/* The packer fills these tables with permanent, shared menu strings. */
#ifdef __arm__
__attribute__((used, section(".pro_menu_tables"), aligned(8)))
uint8_t g_pro_trial_tables[TRIAL_GROUPS][TRIAL_TABLE_BYTES];
#endif
const uint8_t g_pro_trial_counts_v4[TRIAL_GROUPS] = {8,8,6,8,8,5,8,8,8,8,8,8,8,0};
ProTrialRecord g_pro_trial_results[TRIAL_GROUPS];
static uint32_t trial_busy;

/* 0 clears the last result. Items 1..N are actions. N+1 runs the group.
 * N+2 and N+3 display PASS and FAIL. They cannot initiate work. */
uint32_t pro_trial_pred(uint32_t group, uint32_t selection) {
    if (group>=TRIAL_GROUPS) return 3;
    unsigned n=g_pro_trial_counts_v4[group];
    if (selection > n+3) return 3;
    return (selection>n+1 || __atomic_load_n(&trial_busy,__ATOMIC_ACQUIRE)) ? 1 : 0;
}

uint32_t pro_trial_get(uint32_t group) {
    if (group>=TRIAL_GROUPS) return 0;
    unsigned result=__atomic_load_n(&g_pro_trial_results[group].result,__ATOMIC_ACQUIRE);
    return result && result<=2 ? g_pro_trial_counts_v4[group]+1+result : 0;
}

static uint32_t invoke(unsigned group, unsigned opt, uint32_t *detail) {
    switch (group) {
        case TRIAL_MOVIE:  return opt<=5 ? pro_trial_cinema(opt,detail) : pro_trial_monitor(opt-5,detail);
        case TRIAL_RAW:    return pro_trial_nd(opt,detail);
        case TRIAL_STILLS: return opt<=3 ? pro_trial_stills(opt,detail) : pro_trial_image_extra(opt-3,detail);
        case TRIAL_ASSIST: return opt<=6 ? pro_trial_assist(opt,detail) : pro_trial_monitor(opt-1,detail);
        case TRIAL_MEDIA:  return opt<=5 ? pro_trial_media(opt,detail) : pro_trial_monitor(opt==8 ? 8 : opt-2,detail);
        case TRIAL_SYSTEM: return pro_trial_system(opt,detail);
        case TRIAL_STACK:  return pro_trial_stack(opt,detail);
        case TRIAL_CONTROL:return pro_trial_control(opt,detail);
        case TRIAL_BURST:  return pro_trial_burst(opt,detail);
        case TRIAL_ROUTE:  return pro_trial_route(opt,detail);
        case TRIAL_CODEC:  return pro_trial_codec(opt,detail);
        case TRIAL_EXTRA:  return pro_trial_extra(opt,detail);
        case TRIAL_LSRAW:  return pro_trial_lsraw(opt,detail);
        default: return 0;
    }
}

static ProTrialRecord *begin(unsigned group, unsigned selection) {
    ProTrialRecord *r=&g_pro_trial_results[group];
    __atomic_fetch_add(&r->sequence,1,__ATOMIC_ACQ_REL);
    __atomic_store_n(&r->result,0,__ATOMIC_RELEASE);
    r->version=TRIAL_VERSION;
    r->group=group;
    r->count=group==TRIAL_ALL ? TRIAL_ALL : g_pro_trial_counts_v4[group];
    r->last=selection;
    if (!selection || group==TRIAL_ALL || selection>r->count) {
        r->tested=r->passed=0;
        for (unsigned i=0;i<TRIAL_ACTIONS;++i)
            for (unsigned j=0;j<TRIAL_DETAIL;++j) r->detail[i][j]=0;
    }
    return r;
}

static unsigned finish(ProTrialRecord *r, unsigned mask) {
    unsigned result=mask ? ((r->passed & mask)==mask ? 1u : 2u) : 0u;
    __atomic_store_n(&r->result,result,__ATOMIC_RELEASE);
    __atomic_fetch_add(&r->sequence,1,__ATOMIC_RELEASE);
    return result;
}

static unsigned run(unsigned group, unsigned selection) {
    ProTrialRecord *r=begin(group,selection);
    if (!selection) return finish(r,0);
    unsigned mask=selection>r->count ? (1u<<r->count)-1u : 1u<<(selection-1);
    for (unsigned i=0;i<r->count;++i) {
        if (!(mask & (1u<<i))) continue;
        for (unsigned j=0;j<TRIAL_DETAIL;++j) r->detail[i][j]=0;
        r->passed &= ~(1u<<i);
        if (invoke(group,i+1,r->detail[i])==1) r->passed |= 1u<<i;
        r->tested |= 1u<<i;
    }
    return finish(r,mask);
}

uint32_t pro_trial_commit(uint32_t group, uint32_t selection) {
    /* Always consume trial IDs. A busy, disabled or out-of-range item
     * must never fall through to the native settings writer. */
    if (pro_trial_pred(group,selection) || __atomic_exchange_n(&trial_busy,1,__ATOMIC_ACQUIRE))
        return 1;
    if (group==TRIAL_ALL) {
        ProTrialRecord *all=begin(group,selection);
        for (unsigned i=0;i<TRIAL_ALL;++i) {
            unsigned result=run(i,selection ? g_pro_trial_counts_v4[i]+1u : 0u);
            if (result==1) all->passed |= 1u<<i;
            if (selection) {
                all->tested |= 1u<<i;
                /* Two child references per row. The fourth word stays zero. */
                uint32_t *ref=&all->detail[i/2][(i%2)*4];
                ref[0]=g_pro_trial_results[i].sequence;
                ref[1]=g_pro_trial_results[i].tested;
                ref[2]=g_pro_trial_results[i].passed;
            }
        }
        finish(all,all->tested);
    } else {
        /* A new single result invalidates the previous aggregate. */
        if (pro_trial_get(TRIAL_ALL)) finish(begin(TRIAL_ALL,0),0);
        run(group,selection);
    }
    __atomic_store_n(&trial_busy,0,__ATOMIC_RELEASE);
    return 1;
}

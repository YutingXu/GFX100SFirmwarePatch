/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_trial.h"
#include <assert.h>
#include <string.h>

static unsigned visits, fail = 1;
static uint32_t action(uint32_t group, uint32_t option, uint32_t *d) {
    ProTrialRecord *record=&g_pro_trial_results[group];
    assert(record->sequence&1u);
    assert(!record->result && record->group==group);
    assert(option && option<=record->count && !d[0]);
    /* A nested menu event must never reset the run in progress. */
    unsigned seq=record->sequence;
    assert(pro_trial_pred(group,option)==1);
    assert(pro_trial_commit(TRIAL_ALL,0));
    assert(record->sequence==seq);
    d[0]=++visits;
    return fail && group==TRIAL_MOVIE && option==2 ? 0 : 1;
}
#define STUB(fn,group) uint32_t pro_trial_##fn(uint32_t n,uint32_t *d) {return action(group,n,d);}
STUB(cinema,TRIAL_MOVIE)
STUB(nd,TRIAL_RAW)
STUB(stills,TRIAL_STILLS)
STUB(assist,TRIAL_ASSIST)
STUB(media,TRIAL_MEDIA)
STUB(system,TRIAL_SYSTEM)
STUB(stack,TRIAL_STACK)
STUB(control,TRIAL_CONTROL)
STUB(burst,TRIAL_BURST)
STUB(route,TRIAL_ROUTE)
STUB(codec,TRIAL_CODEC)
STUB(extra,TRIAL_EXTRA)
STUB(lsraw,TRIAL_LSRAW)
uint32_t pro_trial_image_extra(uint32_t n,uint32_t *d) {
    return action(TRIAL_STILLS,n+3,d);
}
uint32_t pro_trial_monitor(uint32_t n,uint32_t *d) {
    assert(n>=1 && n<=8);
    unsigned group=n<=3 ? TRIAL_MOVIE : n==6 || n==7 ? TRIAL_ASSIST : TRIAL_MEDIA;
    return action(group,n<=3 ? n+5 : n<=5 ? n+2 : n==8 ? 8 : n+1,d);
}

int main(void) {
    ProTrialRecord *a=&g_pro_trial_results[TRIAL_ALL], *m=&g_pro_trial_results[TRIAL_MOVIE];
    assert(!pro_trial_get(TRIAL_GROUPS) && pro_trial_pred(TRIAL_GROUPS,0)==3);
    assert(pro_trial_commit(UINT32_MAX,UINT32_MAX));
    assert(pro_trial_commit(TRIAL_ALL,1));
    const unsigned complete=(1u<<TRIAL_ALL)-1u;
    assert(visits==99 && a->sequence==2 && a->result==2 && pro_trial_get(TRIAL_ALL)==3);
    assert(a->tested==complete && a->passed==complete-1 && a->detail[0][2]==253);
    assert(m->tested==255 && m->passed==253 && m->result==2 && pro_trial_get(TRIAL_MOVIE)==11);
    assert(m->detail[1][0]==2 && m->detail[4][0]==5);
    ProTrialRecord previous[TRIAL_GROUPS];
    memcpy(previous,g_pro_trial_results,sizeof previous);
    assert(pro_trial_commit(TRIAL_ALL,2) && pro_trial_commit(TRIAL_ALL,3));
    assert(pro_trial_commit(TRIAL_MOVIE,10) && pro_trial_commit(TRIAL_MOVIE,11));
    assert(pro_trial_commit(TRIAL_MOVIE,UINT32_MAX));
    assert(!memcmp(previous,g_pro_trial_results,sizeof previous));
    assert(pro_trial_commit(TRIAL_MOVIE,1));
    assert(!pro_trial_get(TRIAL_ALL) && !a->tested && !a->passed && !a->detail[0][2]);
    assert(m->passed==253 && m->last==1 && m->result==1 && m->detail[1][0]==2);
    assert(pro_trial_commit(TRIAL_MOVIE,2));
    assert(m->result==2 && m->detail[1][0]==101);
    fail=0;
    assert(pro_trial_commit(TRIAL_MOVIE,2));
    assert(m->passed==255 && m->result==1 && m->detail[1][0]==102);
    assert(pro_trial_commit(TRIAL_ALL,1));
    assert(a->tested==complete && a->passed==complete && pro_trial_get(TRIAL_ALL)==2);
    assert(pro_trial_commit(TRIAL_ALL,0));
    for (unsigned i=0;i<TRIAL_GROUPS;++i) {
        ProTrialRecord *r=&g_pro_trial_results[i];
        assert(!(r->sequence&1) && !r->last && !r->tested && !r->passed && !r->result);
        for (unsigned j=0;j<TRIAL_ACTIONS;++j)
            for (unsigned k=0;k<TRIAL_DETAIL;++k) assert(!r->detail[j][k]);
    }
    return 0;
}

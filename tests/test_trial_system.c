/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <string.h>
#include "pro_trial.h"

int main(void) {
    static const uint32_t expected[5][8]={
        {1,1,2048,0,1,0,0,0},
        {15728960,31457920,70780800,78644800,141561600,4325380,6160388,4325380},
        {2,12,1024,2,1012,0,1,2036},
        {1051180,1049896,2101120,1,1051180,1049896,2101120,1},
        {5184,3888,10368,0,560,1712,0,0}
    };
    for (unsigned i=1;i<=5;++i) {
        uint32_t d[8]={0};
        assert(pro_trial_system(i,d)==1);
        assert(!memcmp(d,expected[i-1],sizeof d));
        assert(!pro_trial_system(0,d) && !pro_trial_system(6,d) && !pro_trial_system(i,0));
        assert(!memcmp(d,expected[i-1],sizeof d));
    }
    return 0;
}

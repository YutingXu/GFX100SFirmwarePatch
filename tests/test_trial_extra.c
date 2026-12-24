/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_trial.h"
#define PRO_PRECAPTURE_RING_IMPL
#include "pro_precapture.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    static const int32_t answers[8][8]={
        {-1181,-1182,-491,-1181,1500,1400,1200,1200},
        {0,1,3,4,4,4,3,2},
        {1,4096,1,1,0,0,0,2},
        {0,15,127,112,0,128,0,0},
        {256,256,256,513,514,515,516,514},
        {0,1,2,1,0,3,3,3},
        {4,6,5,55,38080,27408,31403,3484},
        {960,-38,3678,-384,-669,-346,-3831,384}
    };
    uint32_t words[10]={0};
    assert(!pro_trial_extra(0,words+1));
    assert(!pro_trial_extra(9,words+1));
    assert(!pro_trial_extra(UINT32_MAX,words+1));
    assert(!pro_trial_extra(1,0));
    for (unsigned i=0;i<10;++i) assert(!words[i]);
    for (unsigned pass=0;pass<2;++pass) {
        for (unsigned i=0;i<8;++i) {
            unsigned row=pass ? 7-i : i;
            for (unsigned j=0;j<10;++j) words[j]=pass ? 0x55555555u : 0;
            assert(pro_trial_extra(row+1,words+1)==1);
            assert(words[0]==(pass ? 0x55555555u : 0) && words[9]==words[0]);
            for (unsigned j=0;j<8;++j) assert(words[j+1]==(uint32_t)answers[row][j]);
        }
    }
    puts("EXTRA TEST passed 8 actions in both directions and rejected invalid selections.");
}

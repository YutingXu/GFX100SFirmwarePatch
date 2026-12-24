/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint32_t pro_trial_assist(uint32_t option, uint32_t detail[8]);

int main(void) {
    static const uint32_t expected[6][8] = {
        {10,25,40,60,250,5,350,0},
        {960,400,11648,4872,9318,6212,8736,0},
        {50,60,3000,1,3,2,0,0},
        {1799,1800,2,1026,16381,17982,0,0},
        {1800,1728,900,1798,3600,1,1800,0},
        {515,517,536,552,9731,6661,4,0}
    };
    uint32_t record[10];
    memset(record, 0xa5, sizeof record);
    assert(!pro_trial_assist(1, 0));
    assert(!pro_trial_assist(0, record+1));
    assert(!pro_trial_assist(7, record+1));
    assert(!pro_trial_assist(UINT32_MAX, record+1));
    for (unsigned i = 0; i < 10; ++i) assert(record[i] == 0xa5a5a5a5);
    int failed = 0;
    for (unsigned trial = 0; trial < 12; ++trial) {
        unsigned k = (trial*5) % 6;
        uint32_t ok = pro_trial_assist(k+1, record+1);
        if (!ok || memcmp(record+1, expected[k], sizeof expected[k])) {
            fprintf(stderr, "option %u returned %u\n", k+1, ok);
            for (unsigned i = 0; i < 8; ++i)
                if (record[i+1] != expected[k][i])
                    fprintf(stderr, "field %u got %u expected %u\n", i, record[i+1], expected[k][i]);
            failed = 1;
        }
        assert(record[0] == 0xa5a5a5a5 && record[9] == 0xa5a5a5a5);
    }
    if (failed) return 1;
    puts("Pixel shift, framing, level, timecode, shutter angle and eye pair self-tests passed");
    return 0;
}

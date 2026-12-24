/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint32_t pro_trial_nd(uint32_t option, uint32_t detail[8]);

int main(void) {
    static const uint32_t fields[8][8] = {
        { 2, 9, 1025, 4098, 32768, 65534,  131070, 0},
        { 4, 9, 1026, 4101, 32768, 65531,  262140, 0},
        { 8, 9, 1028, 4107, 32768, 65525,  524280, 0},
        {16, 9, 1032, 4119, 32768, 65513, 1048560, 0},
        {32, 9, 1040, 4143, 32768, 65489, 2097120, 0},
        {64, 9, 1056, 4191, 32768, 65441, 4194240, 0},
        { 3, 2024, 4096, 4284, 3, 8016, 17176, 0},
        {40, 18944, 12032, 8576, 8192, 4096, 700, 0}
    };
    uint32_t record[10];
    memset(record, 0x55, sizeof record);
    assert(!pro_trial_nd(1, 0));
    assert(!pro_trial_nd(0, record+1));
    assert(!pro_trial_nd(9, record+1));
    assert(!pro_trial_nd(UINT32_MAX, record+1));
    for (unsigned i = 0; i < 10; ++i) assert(record[i] == 0x55555555);
    for (unsigned trial = 0; trial < 16; ++trial) {
        unsigned k = (trial*5) % 8;
        uint32_t ok = pro_trial_nd(k+1, record+1);
        if (!ok || memcmp(record+1, fields[k], sizeof fields[k])) {
            fprintf(stderr, "option %u returned %u\n", k+1, ok);
            for (unsigned i = 0; i < 8; ++i)
                fprintf(stderr, "field %u got %u expected %u\n", i, record[i+1], fields[k][i]);
            return 1;
        }
        assert(record[0] == 0x55555555 && record[9] == 0x55555555);
    }
    puts("Live ND2–64, paired 14/16-bit dual gain and all five GND self-tests passed");
    return 0;
}

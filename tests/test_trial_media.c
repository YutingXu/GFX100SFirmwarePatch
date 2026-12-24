/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pro_trial.h"
#include "pro_raw_mjpeg_rec.h"
#include "pro_audio_wm8962_dsp.h"

static void rows(void) {
    uint16_t pair[2], out[4];
    uint8_t data[5];
    for (unsigned i = 0; i < 4096; ++i) {
        pair[0] = i;
        pair[1] = 4095 - i;
        memset(data, 0xa5, sizeof data);
        memset(out, 0xa5, sizeof out);
        assert(pro_raw12_pack_row(pair, 2, data+1, 3) == 3);
        unsigned value = (data[1]<<16) | (data[2]<<8) | data[3];
        assert(value == i*4096 + (4095-i));
        assert(data[0] == 0xa5 && data[4] == 0xa5);
        assert(pro_raw12_unpack_row(data+1, 3, out+1, 2) == 2);
        assert(out[0] == 0xa5a5 && out[3] == 0xa5a5);
        assert(out[1] == pair[0] && out[2] == pair[1]);
    }
    uint16_t bad[] = {1,2,3,4096};
    uint8_t guard[6];
    memset(guard, 0xa5, sizeof guard);
    memset(out, 0xa5, sizeof out);
    assert(!pro_raw12_pack_row(bad, 4, guard, sizeof guard));
    assert(!pro_raw12_pack_row(pair, 2, guard, 2));
    assert(!pro_raw12_pack_row(pair, 1, guard, 3));
    assert(!pro_raw12_pack_row(pair, UINT32_MAX - 1, guard, UINT32_MAX));
    assert(!pro_raw12_pack_row(0, 2, guard, 3));
    assert(!pro_raw12_pack_row(pair, 2, 0, 3));
    assert(!pro_raw12_unpack_row(guard, 5, out, 4));
    assert(!pro_raw12_unpack_row(guard, 6, out, 3));
    assert(!pro_raw12_unpack_row(guard, UINT32_MAX, out, UINT32_MAX-1));
    assert(!pro_raw12_unpack_row(0, 3, out, 2));
    assert(!pro_raw12_unpack_row(guard, 3, 0, 2));
    for (unsigned i = 0; i < 6; ++i) assert(guard[i] == 0xa5);
    for (unsigned i = 0; i < 4; ++i) assert(out[i] == 0xa5a5);
}

static void envelope(void) {
    uint8_t dst[18];
    const uint8_t ref[16] = {
        'M','J','P','G', 0x78,0x56,0x34,0x12, 0xef,0xcd,0xab,0x00, 0x00,0x0f,0x70,0x08
    };
    memset(dst, 0xa5, sizeof dst);
    assert(!pro_mjpeg_write_frame_hdr(NULL, 16, 1, 42, 42, 42));
    assert(!pro_mjpeg_write_frame_hdr(dst, 15, 1, 42, 42, 42));
    assert(!pro_mjpeg_write_frame_hdr(dst, 16, 1, 0, 42, 42));
    assert(!pro_mjpeg_write_frame_hdr(dst, 16, 1, UINT32_MAX, 42, 42));
    assert(!pro_mjpeg_write_frame_hdr(dst, 16, 1, 42, 0, 42));
    assert(!pro_mjpeg_write_frame_hdr(dst, 16, 1, 42, 42, 0));
    for (unsigned i = 0; i < 18; ++i) assert(dst[i] == 0xa5);
    assert(pro_mjpeg_write_frame_hdr(dst+1, 16, 0x12345678, 0xabcdef, 3840, 2160) == 16);
    assert(!memcmp(dst+1, ref, 16) && dst[0] == 0xa5 && dst[17] == 0xa5);
}

int main(void) {
    static const uint32_t expected[5][8] = {
        {0x474e4443,8,12,0xabff0f00,0x180023c1,0x55f07f00,746,933},
        {0x30315246,0x04380780,16,1620000,972,1,1555,1},
        {0x47504a4d,16,4160,2,8320,720,1080,1350},
        {0x020202,0x091209,0x090209,0x020202,0x010201,0x090209,0,0},
        {960,960,400,0x10190,0xb00b5,0x11003c,0x140000,0x140000}
    };
    uint32_t data[10];
    assert(!pro_trial_media(1, NULL));
    assert(!pro_trial_media(0, data) && !pro_trial_media(6, data) &&
           !pro_trial_media(UINT32_MAX, data));
    rows();
    envelope();
    for (unsigned pass = 0; pass < 2; ++pass) {
        unsigned char marker = pass ? 0x5a : 0;
        memset((void *)&g_pro_rec_raw_mjpeg_telem, marker, sizeof g_pro_rec_raw_mjpeg_telem);
        memset((void *)&g_pro_audio_live_telem, marker, sizeof g_pro_audio_live_telem);
        for (unsigned i = 0; i < 5; ++i) {
            memset(data, 0xa5, sizeof data);
            assert(pro_trial_media(i+1, data+1) == 1);
            assert(data[0] == 0xa5a5a5a5 && data[9] == data[0]);
            assert(!memcmp(data+1, expected[i], sizeof expected[i]));
            for (unsigned j = 0; j < sizeof g_pro_rec_raw_mjpeg_telem; ++j)
                assert(((volatile unsigned char *)&g_pro_rec_raw_mjpeg_telem)[j] == marker);
            for (unsigned j = 0; j < sizeof g_pro_audio_live_telem; ++j)
                assert(((volatile unsigned char *)&g_pro_audio_live_telem)[j] == marker);
            if (pass) {
                printf("media %u", i+1);
                for (unsigned j = 1; j <= 8; ++j) printf(" %08x", data[j]);
                putchar('\n');
            }
        }
    }
    puts("DNG12 rows, FR10 metadata, inactive MJPEG ring, log VUI and monitor passed");
}

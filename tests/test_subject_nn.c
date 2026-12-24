/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <string.h>
#include "pro_subject_nn.h"

static uint32_t file[SNN_FILE_MAX / 4];
static SnnWork work;
static uint32_t crc(const uint8_t *p, unsigned n) {
    uint32_t c = ~0u;
    while (n--) for (int k = (c ^= *p++, 8); k--;) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    return ~c;
}

int main(void) {
    static const uint8_t layer[9][4] = {{24,3,2},{24,3,1},{24,3,1},{80,3,2},{80,5,1},{80,3,1},{80,5,1},{80,3,1},{96,5,1}};
    SnnHeader *h = (void *)file;
    uint8_t *b = (void *)file;
    const uint32_t outs = 8, words = 24916, bytes = SNN_HEADER + 4*(words + outs*50);
    *h = (SnnHeader){0x32435347, 2, bytes, 0, 256, 144, 16, 9, 8, 4, {4, 3, 5, 2}, {10, 20, 30, 40}, {{0}}, {0}};
    memcpy(h->layer, layer, sizeof layer);
    int32_t *head = (int32_t *)(void *)(b + SNN_HEADER) + words;
    for (uint32_t i = 0; i < outs; ++i) head[outs + i] = 0x40000000;      /* a quarter of the bias, everywhere */
    for (int32_t *p = (void *)(b + SNN_HEADER); p < head; ++p) *p = 0;
    head[1] = 400; head[6] = 4*512; head[7] = 4*256;                      /* bird 100, box 4 x 2 cells */
    h->crc = crc(b + 16, bytes - 16);
    if (!gfx_snn_check(file, bytes)) return 2;
    assert(!gfx_snn_check(file, bytes - 4) && !gfx_snn_check(file, 0) && !gfx_snn_check(file, SNN_FILE_MAX + 4));
    for (uint32_t at = 0; at < bytes; at += 97) {
        if (at >= 12 && at < 16) continue;
        b[at] ^= 16; assert(!gfx_snn_check(file, bytes)); b[at] ^= 16;
    }
    for (uint32_t at = 16; at < 92; ++at) {        /* a wrong shape with a right CRC must be refused or stay in bounds */
        const uint8_t old = b[at];
        for (uint32_t v = 0; v < 256; v += 51) {
            b[at] = (uint8_t)v; h->crc = crc(b + 16, bytes - 16);
            if (!gfx_snn_check(file, bytes)) continue;
            memset(&work, 0xA5, sizeof work); gfx_snn_begin(file, &work);
            while (!gfx_snn_step(file, &work)) {}
        }
        b[at] = old;
    }
    h->crc = crc(b + 16, bytes - 16);
    memset(&work, 0xA5, sizeof work);
    gfx_snn_begin(file, &work);
    uint32_t steps = 1;
    while (!gfx_snn_step(file, &work)) assert(++steps < 200);
    SnnBox out[8];
    assert(gfx_snn_boxes(file, &work, 1u << 4 | 1u << 5, 0, out, 8) == 0);  /* other kinds say nothing */
    gfx_snn_begin(file, &work);
    while (!gfx_snn_step(file, &work)) {}
    uint32_t n = gfx_snn_boxes(file, &work, 1u << 3, 0, out, 8);
    assert(n && n <= 8 && out[0].kind == 3 && out[0].score == 80);
    for (uint32_t i = 0; i < n; ++i)
        assert(out[i].x >= 0 && out[i].y >= 0 && out[i].x + out[i].w <= SNN_UNIT && out[i].y + out[i].h <= SNN_UNIT);
    return 0;
}

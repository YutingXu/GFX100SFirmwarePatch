/* SPDX-License-Identifier: GPL-2.0-only
 * AUDIO FILTER, LIMIT and VOICE: each chip value equals what stock would build from a parameter copy that
 * holds the limiter bytes. The model below is stock's own arithmetic at 0x01292B10, 0x01294934, 0x01293060
 * and 0x01293B58. The real code runs in replay_audio_filter.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pro_audio_wm8962_dsp.h"

enum { INT = 0x14521, MIC = 0x14576, LINE = 0x14484, SIZE = 0x146C0 };
static u8 stock[SIZE], filled[SIZE];

static void fill(u32 mode) {
    static const u8 bytes[10] = {4, 0x8D, 0, 4, 0x55, 0, 0x10, 0, 0, 0};
    static const u32 block[3] = {INT, MIC, LINE};
    memcpy(filled, stock, SIZE);
    if (mode < 2) return;
    for (unsigned b = 0; b < 3; b++) {
        for (unsigned i = 0; i < 10; i++) if (i != 5) filled[block[b] + i] = bytes[i];
        memset(filled + block[b] - 25, 4, 25);
    }
    if (mode == 3) for (int i = 0; i < 25; i++)
        filled[0x14532 + i] = (u8)(stock[0x1454A] >= stock[0x14532] ? 19 + i : 43 - i);
}

static u16 built(const u8 *c, const ProAudChipState *s, u32 reg) {
    u32 b = s->external ? s->line ? LINE : MIC : INT;
    int l = s->level;
    switch (reg) {
    case 0x114: return (u16)(c[b + 2] << 8 | c[b + 1]);
    case 0x115: return (u16)(c[b + 4] << 5 | c[b + 3]);
    case 0x116: return (u16)(l == -1 ? 0x1234 : c[b + 7] << 8 | c[b + (s->limiter ? 6 : 5)]);
    case 0x117: return (u16)(l == -1 ? 0x2345 : c[!l && !s->external ? 0x1454A : b - 25 + (l ? l - 1 : 0)] << 5 | c[b]);
    case 0x118: return (u16)(c[b + 9] << 5 | c[b + 8]);
    default: return (u16)(c[(s->line ? 0x14440 : 0x14532) + (l == -1 ? 20 : l ? l - 1 : 0)] | (reg ? 0x100 : 0));
    }
}

int main(void) {
    static const u32 regs[] = {0x114, 0x115, 0x116, 0x117, 0x118, 0, 1};
    unsigned n = 0;
    for (unsigned round = 0; round < 40; round++) {
        for (unsigned i = 0; i < SIZE; i++) stock[i] = (u8)rand();
        for (u32 mode = 0; mode < 4; mode++) {
            fill(mode);
            for (unsigned input = 0; input < 3; input++) for (int level = -1; level <= 25; level++)
                for (unsigned limiter = 0; limiter < 2; limiter++) for (unsigned r = 0; r < 7; r++) {
                    ProAudChipState s = {stock, level, (u8)mode, input != 0, input == 2, (u8)limiter};
                    if (!input && regs[r] < 2) continue;
                    assert(pro_audio_chip_value(&s, regs[r], built(stock, &s, regs[r])) == built(filled, &s, regs[r]));
                    n++;
                }
        }
    }
    ProAudChipState s = {stock, 5, 3, 1, 0, 1};
    assert(pro_audio_chip_value(&s, 0x4005, 0x5a5a) == 0x5a5a);
    printf("audio chip values: %u equal stock's arithmetic on a filled copy\n", n);
}

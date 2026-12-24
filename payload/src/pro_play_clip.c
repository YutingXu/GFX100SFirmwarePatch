/* SPDX-License-Identifier: GPL-2.0-only
 * Clips the camera can't play: our MJPEG and RAW clips in Playback, GFX100S 2.13. See docs/PLAY_CLIP.md.
 *
 * Stock's clip reader knows "hvc1" and "avc1" and raises a system error for any other picture codec. Without that
 * error alone the clip would go to the video unit as H.264. So two things are needed:
 *   0x011AD18C, the error      -> "jpeg" and "gfrw" go past it. Every other name still raises it.
 *   0x044E4B8C, Playback's jump to the reader -> such a clip gets a width that is in no table of stock's.
 *                                 Its own check for a size it can't play then shows the small picture and refuses PLAY.
 * The reader's other callers, for the pictures sent over USB and to a phone, get the true size. */
#include <stdint.h>

#define FN(ret, addr, ...) ((ret (*)(__VA_ARGS__))(uintptr_t)(addr))
#define stock_read FN(int32_t, 0x011ADD58u, const uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t)
enum { PLAYBACK = 0x04300000u, PLAYBACK_END = 0x04379000u };
enum { VIDEO = 0xC / 4, WIDTH = 0xEC / 2 };      /* in the reader's answer, and in its picture track */

static volatile uint32_t g_ours;        /* the reader met one of our names. Its own state is global as well */

__attribute__((used)) uint32_t pro_play_clip_ours(const uint8_t *n, uint8_t *reader) {
    uint32_t name = (uint32_t)n[0] << 24 | (uint32_t)n[1] << 16 | (uint32_t)n[2] << 8 | n[3];
    if (name != 0x6A706567u && name != 0x67667277u) return 0;       /* jpeg, gfrw */
    g_ours = 1;
    reader[0xD] = 2;    /* as after "hvc1". With 0 the sound and timecode tracks that follow raise the error too */
    return 1;
}

/* In place of the call that raises the error. r4: the reader's state. r5: the stsd atom, the codec's name is
 * at +0x14. For a foreign name
 * the error routine finds every register as stock left it: it reports the return address. */
__asm__(".arm\n.section .text.pro_play_clip_codec,\"ax\",%progbits\n.global pro_play_clip_codec\n"
        ".type pro_play_clip_codec,%function\n.balign 4\npro_play_clip_codec:\n"
        "push {r0-r3, r12, lr}\n add r0, r5, #0x14\n mov r1, r4\n bl pro_play_clip_ours\n cmp r0, #0\n"
        "pop {r0-r3, r12, lr}\n bxne lr\n ldr pc, 1f\n1: .word 0x0115A540\n"
        ".size pro_play_clip_codec, .-pro_play_clip_codec\n.text\n");

int32_t pro_play_clip_read(const uint8_t *file, uint32_t out, uint32_t length, uint32_t limit, uint32_t mode) {
    const uint32_t from = (uint32_t)(uintptr_t)__builtin_return_address(0);
    g_ours = 0;
    const int32_t r = stock_read(file, out, length, limit, mode);
    if (g_ours && from >= PLAYBACK && from < PLAYBACK_END) {
        volatile uint16_t *t = (volatile uint16_t *)(uintptr_t)((volatile uint32_t *)(uintptr_t)out)[VIDEO];
        t[WIDTH] |= 2u;                 /* 3840 becomes 3842: every width in stock's table is a multiple of 16 */
    }
    return r;
}

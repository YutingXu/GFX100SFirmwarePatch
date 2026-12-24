/* SPDX-License-Identifier: GPL-2.0-only
 * cc -DPRO_HOST_TEST -I<tree>/payload/src test_message.c pro_message.c && ./a.out */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pro_message.h"
static void is(uint32_t kind, const char *mode, uint32_t f, uint32_t t, const char *want) {
    char o[32];
    uint32_t n = pro_msg_text(o, kind, mode, 0, f, t);
    assert(!strcmp(o, want) && n == strlen(want));
}
static void fn(const char *name, const char *option, const char *want) {
    char o[32];
    uint32_t n = pro_msg_text(o, PRO_MSG_FN, name, option, 1, 0);
    assert(!strcmp(o, want) && n == strlen(want));
}
int main(void) {
    is(PRO_MSG_LOST, 0, 4, 9, "PHOTO 4 OF 9 LOST");
    is(PRO_MSG_LOST, 0, 4, 0, "PHOTO 4 LOST");
    is(PRO_MSG_LOST, 0, 4, 128, "PHOTO 4 LOST");
    is(PRO_MSG_LOST, 0, 5, 4, "PHOTO 5 LOST");      /* a total that cannot be right */
    is(PRO_MSG_LOST, 0, 999, 0, "PHOTO 999 LOST");
    is(PRO_MSG_LOST, 0, 0, 9, "");
    is(PRO_MSG_LOST, 0, 1000, 0, "");
    is(PRO_MSG_NOT_READY, "LIVE ND", 0, 0, "LIVE ND NOT READY");
    is(PRO_MSG_NOT_READY, "", 0, 0, "");
    is(PRO_MSG_NOT_READY, 0, 0, 0, "");
    is(PRO_MSG_NOT_READY, "A NAME OF THIRTY-ONE LETTERS XX", 0, 0, "A NAME OF THIRTY-ONE LETTERS XX");
    is(PRO_MSG_RESTART, 0, 0, 0, "RESTART THE CAMERA");
    is(PRO_MSG_14_BIT, 0, 0, 0, "ND64: USE 14-BIT RAW");
    is(PRO_MSG_ONE_MORE, 0, 0, 0, "ONE MORE PHOTO");
    is(PRO_MSG_COUNT, 0, 0, 0, "CHANGE FRAME COUNT");
    is(PRO_MSG_STOPPED, "FOCUS STACK", 7, 9, "FOCUS STACK STOPPED");
    is(PRO_MSG_STOPPED, 0, 7, 9, "");
    is(PRO_MSG_STOPPED, "LIVE ND", 0, 0, "LIVE ND STOPPED");
    is(PRO_MSG_SKIPPED, "LIVE GND", 0, 0, "LIVE GND SKIPPED");
    is(PRO_MSG_SKIPPED, 0, 0, 0, "");
    is(PRO_MSG_INCOMPLETE, "LIVE GND", 0, 0, "LIVE GND INCOMPLETE");
    is(PRO_MSG_INCOMPLETE, 0, 0, 0, "");
    fn("STARLIGHT MODE", "ON", "STARLIGHT MODE: ON");
    fn("SURROUND VIEW", "2.39:1", "SURROUND VIEW: 2.39:1");
    fn("STARLIGHT MODE", 0, "");
    fn(0, "ON", "");
    is(PRO_MSG_SHOT, 0, 1, 0, "SCREENSHOT SAVED");
    is(PRO_MSG_SHOT, 0, 0, 0, "SCREENSHOT NOT SAVED");
    is(PRO_MSG_HDR_DARK, 0, 0, 0, "HDR: NO HIGHLIGHTS");
    is(PRO_MSG_HDR_SKIPPED, 0, 0, 0, "HDR JPEG SKIPPED");
    is(PRO_MSG_UNFINISHED, 0, 0, 0, "PHOTO UNFINISHED");
    is(PRO_MSG_HEIF_SKIPPED, 0, 0, 0, "HDR HEIF SKIPPED");
    is(PRO_MSG_NONE, "LIVE ND", 4, 9, "");
    puts("message text OK");
}

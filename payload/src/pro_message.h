/* SPDX-License-Identifier: GPL-2.0-only
 * Short messages of ours over the shooting view, stills and movie. */
#ifndef PRO_MESSAGE_H
#define PRO_MESSAGE_H
#include <stdint.h>

/* PRO_MSG_FRAMES: messages of the frame modes. apply_message.py turns it on when the tree has their codes. */

/* Drawing side: the place where stock has no warning of its own to show. */
void gfx_pro_msg_draw(void);
/* UI task, after an Fn1 press that changed one of our settings, or tried a screenshot (menu 0). */
void gfx_pro_msg_fn(uint32_t menu_id, uint32_t value);
/* UI task: a series during capture goes on. Asks stock for a new picture. */
void gfx_pro_msg_refresh(void);
/* UI task, Fn1 screenshot. 1: our box is on the screen, so this press does nothing. */
uint32_t gfx_pro_msg_box_shown(void);

/* Text for one message, pure and tested on the host. Returns 0 if nothing may be shown. */
enum { PRO_MSG_NONE, PRO_MSG_LOST, PRO_MSG_NOT_READY, PRO_MSG_RESTART, PRO_MSG_14_BIT, PRO_MSG_STOPPED,
       PRO_MSG_FN, PRO_MSG_SHOT, PRO_MSG_ONE_MORE, PRO_MSG_COUNT, PRO_MSG_SKIPPED, PRO_MSG_INCOMPLETE, PRO_MSG_HDR_DARK, PRO_MSG_HDR_SKIPPED,
       PRO_MSG_NOT_RAW, PRO_MSG_UNFINISHED, PRO_MSG_HEIF_SKIPPED,
       PRO_MSG_TAKING, PRO_MSG_MERGING, PRO_MSG_TO_STOP, PRO_MSG_DONE, PRO_MSG_WHY };   /* UNFINISHED has a second row, RESTART THE CAMERA */
/* TAKING: frame of total. MERGING: frame is the percentage. WHY: frame is PRO_SER_SAY_ or PRO_CAP_. */
/* name: the mode or setting. FN: option is its value. SHOT: frame 1 = saved. */
uint32_t pro_msg_text(char out[32], uint32_t kind, const char *name, const char *option, uint32_t frame, uint32_t total);
#endif

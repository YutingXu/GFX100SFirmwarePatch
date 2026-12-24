/* SPDX-License-Identifier: GPL-2.0-only
 * LIVE ND, STAR TRAILS and HDR at the moment of capture, GFX100S 2.13.
 *
 * One press takes the frames of the series and one more. Stock saves each frame before the next one starts.
 * While stock develops the extra frame, the saved RAWs are read back from the card and merged, and the result
 * takes the place of the extra frame's RAW. Stock then makes its JPEG and its RAF from that. So the card holds
 * every original, and one last photo with the result.
 *
 * No memory is held between photos. The work memory has the extra photo's own tag and goes back before stock
 * goes on. Until the merge is complete the extra photo is untouched, so any failure or stop leaves an ordinary one.
 *
 * HDR uses stock's exposure bracket with 3 frames: the first two are merged, the third carries the result. */
#ifndef PRO_CAPTURE_H
#define PRO_CAPTURE_H
#include <stdint.h>

/* ARMED: the next photo is the extra one. */
enum { PRO_CAP_IDLE, PRO_CAP_TAKING, PRO_CAP_ARMED, PRO_CAP_MERGING };
/* Why a series has no result. The numbers of PRO_SER_SAY_ below 32. */
enum { PRO_CAP_OK = 0, PRO_CAP_STOPPED = 32, PRO_CAP_NEEDS_ES, PRO_CAP_NEEDS_RAW, PRO_CAP_NEEDS_3, PRO_CAP_LOST, PRO_CAP_NEEDS_CONT, PRO_CAP_NEEDS_BOTH };

typedef struct {
    volatile uint32_t state, ended;     /* ended counts finished series, with or without a result */
    uint32_t mode, option, count;       /* as pro_ser_select, and the frames to merge */
    volatile uint32_t taken;            /* RAFs of this series on the card */
    volatile uint32_t shown;            /* frame now being taken, for the display */
    uint32_t why, result, code;         /* of the last series. result: StkResult, or ProMfResult + 64 */
    uint32_t open;                      /* the originals are complete and not merged: Playback may do it */
    uint32_t first, number, packed, broken, frames, wrote, start, stop, stack;
    char name[40];                      /* the first original */
    volatile uint32_t halt;             /* the owner wants no result. Set by the shutter gate, read by the merge */
    uint32_t reading, swap;             /* pro_stack_series.c: it works for a capture, and has the second photo first */
} ProCapture;
extern ProCapture g_pro_cap;

/* UI task, at a full press that goes to stock. How many times to press in all, 0: an ordinary photo. */
uint32_t pro_cap_start(uint32_t drive, uint32_t shutter_type, uint32_t quiet);
void pro_cap_arm(void);
void pro_cap_shown(uint32_t frame);
/* Ends a series that has no result yet. A merge that has begun stops at its next look. */
void pro_cap_refuse(uint32_t why);      /* no photo is taken: only the reason for the screen */
void pro_cap_stop(uint32_t why);
/* UI task, all photos of the press are saved. Closes a series that never got its extra photo. */
void pro_cap_quiet(void);

/* Photo worker. */
void pro_cap_saved(const uint8_t *job, uint32_t part, uint32_t ok);
void pro_cap_frame(const uint8_t *job, const uint32_t *d, const uint32_t *stack, uint32_t lr);

/* Playback: 1 when the photo it opens starts the last series, and that has no result. */
uint32_t pro_cap_open(const volatile char *name, uint32_t mode, uint32_t option);
void pro_cap_merged(void);              /* Playback has made the result */
#endif

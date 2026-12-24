/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_MULTIFRAME_H
#define PRO_MULTIFRAME_H
#include <stdint.h>

/* One capture mode at a time. OFF leaves every stock frame untouched. */
enum ProMfMode { PRO_MF_OFF, PRO_MF_ND, PRO_MF_DGO, PRO_MF_GND, PRO_MF_STAR, PRO_MF_FOCUS };

/* All but LIVE GND keep frames in buffers borrowed from stock. Without that build group
 * they cannot be chosen, a saved choice reads as OFF, and no buffer is ever asked for. */
#ifdef PRO_HELD_FRAMES
#define PRO_MF_OFFERED(mode) 1
#elif defined(PRO_LIVE_GND)
#define PRO_MF_OFFERED(mode) ((mode) == PRO_MF_OFF || (mode) == PRO_MF_GND)
#else
#define PRO_MF_OFFERED(mode) ((mode) == PRO_MF_OFF)
#endif

enum ProMfResult {
    PRO_MF_NONE, PRO_MF_HELD, PRO_MF_MERGED, PRO_MF_SKIPPED,
    PRO_MF_BAD_CALL, PRO_MF_BAD_DRIVE, PRO_MF_BAD_JOB, PRO_MF_BAD_SHAPE,
    PRO_MF_BAD_POOL, PRO_MF_BAD_MAP, PRO_MF_NO_MEMORY, PRO_MF_NO_WINDOW,
    PRO_MF_BAD_PAIR, PRO_MF_BUSY
};

/* Slot-local record of the last RAW frame seen while a mode was selected.
 * Accept it only between equal, even sequence reads. HELD means the frame
 * was stored and left unchanged. MERGED means its RAW was replaced. */
typedef struct ProMfTrace {
    uint32_t sequence, mode, option, result;
    uint32_t count, target, drive, tag;
    uint32_t va, pa_lo, pa_hi, handle, flags, depth, kind;
    uint32_t plane[2];       /* scratch PA >> 24 */
    uint32_t gain_q8, changed;
    uint32_t start, stop;    /* 10 ms ticks around the pixel work */
} ProMfTrace;
extern ProMfTrace g_pro_mf_trace;

uint32_t pro_mf_select(uint32_t mode, uint32_t option);
uint32_t pro_mf_mode(void);
uint32_t pro_mf_option(uint32_t mode);
uint32_t pro_mf_gnd_drive(void);
uint32_t pro_mf_gnd_armed(void);
void pro_mf_ui(uint32_t event, uint32_t modifiers);
void pro_mf_tramp_owned(void);
#ifdef PRO_CAPTURE_MERGE
/* For pro_capture.c, with the arguments of the hook. file: a whole stored RAW, STK_FILE_H rows. Its picture takes the place
 * of this photo's, moved up by `up` bits to the 16-bit scale and to the black level of this photo. black: that of the file.
 * file 0 only checks the photo. 0: fine, else enum ProMfResult. *wrote: rows changed before it stopped. */
uint32_t pro_mf_put(const uint8_t *job, const uint32_t *d, const uint32_t *stack, uint32_t lr,
                    const uint16_t *file, uint32_t up, const uint32_t black[4], uint32_t *wrote);
#endif
uint32_t pro_mf_pool_mode(uint32_t mode);

/* Pixel and mapping helpers shared with pro_live_nd_dgo_hook.c. */
void lnd_finish(uint16_t *raw, const uint32_t *sum, uint32_t n, uint32_t shift);
uint32_t lnd_nd_stock_span(uint32_t va, uint64_t pa, uint32_t bytes,
                           uint32_t handle, uint32_t mode);
#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX_PRO_TRIAL_SCRATCH_H
#define GFX_PRO_TRIAL_SCRATCH_H
#include "pro_clarity_async.h"
#include "pro_extended_iq.h"
#include "pro_still_export.h"

typedef struct {
    /* The sensor view has expired before the SDR input is generated.
     * Both have expired before packaging starts. */
    union {
        uint16_t sensor[18*16];
        uint8_t gray[16*16];
        uint8_t package[2048];
    } temp;
    uint8_t base[352], gain[384], codes[4];
    uint16_t grid[4];
    ProUhdrMap map;
    ProStillFile files[2];
} JpegWork;

typedef struct {
    uint8_t src[16*12*3], dst[16*12*3], mask[16*12];
    ProIqGrid grid;
    ProClarityYcDesc yc;
    ProClarityAsyncState pool;
    uint16_t linear[3];
} IqWork;

typedef union {
    JpegWork jpeg;
    IqWork iq;
    struct {
        uint16_t y[8], uv[4];
        uint8_t package[672];
    } heif;
} ProTrialStillWork;

/* Only the Playback trial dispatcher calls these tests. It holds
 * trial_busy throughout each action and runs groups sequentially.
 * No descriptor here may outlive its action or be used by capture. */
typedef union {
    ProTrialStillWork still;
} ProTrialScratch;
extern ProTrialScratch g_pro_trial_scratch;
#endif

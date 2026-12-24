/* SPDX-License-Identifier: GPL-2.0-only
 * HLG and PQ .HIF photos made from a saved RAW in Playback. */
#ifndef PRO_HDR_STILL_H
#define PRO_HDR_STILL_H
#include <stdint.h>

enum { PRO_HDR_STILL_OFF, PRO_HDR_STILL_HLG, PRO_HDR_STILL_PQ,
       PRO_HDR_STILL_HLG_JPG, PRO_HDR_STILL_PQ_JPG };

/* Written into cfg +142 of a marked job. Stock acts on 1 and 2 only. */
#define PRO_HDR_STILL_MARK 0x40u
static inline uint32_t pro_hdr_still_cfg(const uint8_t *cfg) {
    return cfg && (cfg[0x142] & 0xFCu) == PRO_HDR_STILL_MARK ? cfg[0x142] & 3u : 0u;
}

/* ISP stages for a marked job, called by the NATURAL hooks. */
void pro_hdr_still_ccm(uint8_t *out, const int16_t m709_q10[9]);
void pro_hdr_still_tone(uint8_t *out, uint32_t pq, uint32_t gain_pct);

/* Result of the last job. Lives in shared state, so a slot switch keeps it. */
typedef struct {
    uint32_t marked;        /* job address, 0 = none */
    uint32_t mode;
    uint32_t job;           /* last converted job. Its RGB buffer holds the HIF if error is 0 */
    uint32_t work_lo, work_hi, meta_bytes, tile_bytes, jpeg_bytes;
    uint32_t error;         /* PRO_HDR_ERR_* of the last job */
    uint32_t tiles;         /* goes up while the encoder works */
    uint32_t layout, files;
    uint32_t matches;       /* of 1,024 pixels, 768 needed */
    uint32_t wait_picture, wait_reply;      /* longest waits for the encoder in the last job, in 10 ms steps */
    uint32_t late_close;    /* since the start of the camera: the unit was still busy after stock closed it */
    uint32_t reset_close;   /* and 100 ms later as well, so it was reset */
    uint32_t skipped;       /* since the start: photos that became a TIFF or nothing */
    uint32_t stuck;         /* no proof that the unit had stopped. No HDR HEIF until the next start */
    uint32_t elsewhere;     /* conversions that Playback did not start: ordinary TIFFs */
} ProHdrStillState;
extern ProHdrStillState g_pro_hdr_still;

enum { PRO_HDR_ERR_NONE, PRO_HDR_ERR_FORMAT, PRO_HDR_ERR_MAP, PRO_HDR_ERR_LAYOUT,
       PRO_HDR_ERR_BUSY, PRO_HDR_ERR_INIT, PRO_HDR_ERR_FRAME, PRO_HDR_ERR_STREAM,
       PRO_HDR_ERR_CONFIG, PRO_HDR_ERR_SPACE, PRO_HDR_ERR_META,
       PRO_HDR_ERR_NO_IMAGE,    /* the save shows the stock error, no file */
       PRO_HDR_ERR_TIME };      /* the whole conversion took too long */

#endif

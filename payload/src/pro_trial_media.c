/* SPDX-License-Identifier: GPL-2.0-only
 * Local row, envelope, capacity, video metadata and audio meter checks.
 * Never start a ring or submit a frame. No file, DMA or telemetry access. */
#include "pro_trial.h"
#include "pro_raw_mjpeg_rec.h"
#include "pro_cinema_log_luts.h"
#include "pro_audio_wm8962_dsp.h"

#ifdef PRO_FEATURE_TESTS
#if defined(__arm__) && defined(__clang__)
#define MEDIA_SCALAR __attribute__((target("no-neon,no-d32")))
#else
#define MEDIA_SCALAR
#endif
/* Preserve calls to the actual row and header routines in optimized builds. */
#define MEDIA_CHECK MEDIA_SCALAR __attribute__((noinline))

/* Scalar implementations of the row interface in pro_video_modes_accel.h.
 * Disjoint buffers. Return bytes packed or pixels unpacked. Reject a bad
 * sample before writing any part of a row. */
MEDIA_CHECK
uint32_t pro_raw12_pack_row(const uint16_t *src, uint32_t width,
                            uint8_t *dst, uint32_t capacity) {
    if (!src || !dst || !width || width > UINT32_MAX / 2u ||
        (width & 1u) || width / 2 > capacity / 3)
        return 0;
    for (uint32_t i = 0; i < width; ++i)
        if (src[i] > 4095u) return 0;
    for (uint32_t i = 0; i < width; i += 2) {
        uint32_t a = src[i], b = src[i + 1];
        *dst++ = (uint8_t)(a >> 4);
        *dst++ = (uint8_t)((a << 4) | (b >> 8));
        *dst++ = (uint8_t)b;
    }
    return width / 2 * 3;
}

MEDIA_CHECK
uint32_t pro_raw12_unpack_row(const uint8_t *src, uint32_t bytes,
                              uint16_t *dst, uint32_t width) {
    if (!src || !dst || !width || width > UINT32_MAX / 2u ||
        (width & 1u) || width / 2 > bytes / 3)
        return 0;
    for (uint32_t i = 0; i < width; i += 2) {
        dst[i]     = (uint16_t)((src[0] << 4) | (src[1] >> 4));
        dst[i + 1] = (uint16_t)(((src[1] & 15u) << 8) | src[2]);
        src += 3;
    }
    return width;
}

static uint32_t read_le32(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_le32(uint8_t *p, uint32_t value) {
    for (uint32_t i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (8 * i));
}

/* Same 16-byte little-endian envelope as the recorder's CDNG path. */
MEDIA_CHECK
uint32_t pro_mjpeg_write_frame_hdr(uint8_t *dst, uint32_t capacity,
                                    uint32_t index, uint32_t bytes,
                                    uint16_t width, uint16_t height) {
    if (!dst || capacity < 16 || !bytes || !width || !height ||
        bytes > UINT32_MAX - 16u) return 0;
    write_le32(dst, PRO_REC_MAGIC_MJPG);
    write_le32(dst + 4, index);
    write_le32(dst + 8, bytes);
    write_le32(dst + 12, width | ((uint32_t)height << 16));
    return 16;
}

static MEDIA_CHECK uint32_t trial_dng(uint32_t *d) {
    static const uint16_t pixels[8] = {
        0x000, 0xfff, 0xabc, 0x123, 0x001, 0x800, 0x7ff, 0x055
    };
    uint16_t recovered[8];
    uint8_t data[13];
    uint32_t dual24, dual30;
    data[12] = 0x5a;
    if (pro_raw12_pack_row(pixels, 7, data, 12) ||
        pro_raw12_pack_row(pixels, 8, data, 11)) return 0;
    d[0] = PRO_REC_MAGIC_CDNG;
    d[2] = pro_raw12_pack_row(pixels, 8, data, 12);
    if (d[2] != 12 || data[12] != 0x5a ||
        pro_raw12_unpack_row(data, 11, recovered, 8)) return 0;
    d[1] = pro_raw12_unpack_row(data, d[2], recovered, 8);
    if (d[1] != 8) return 0;
    for (uint32_t i = 0; i < 8; ++i)
        if (recovered[i] != pixels[i]) return 0;
    for (uint32_t i = 0; i < 3; ++i) d[3 + i] = read_le32(data + 4 * i);
    d[6] = pro_rec_mode_mbps_x10(PRO_REC_MODE_CDNG12_1080P24, &dual24);
    d[7] = pro_rec_mode_mbps_x10(PRO_REC_MODE_CDNG12_1080P30, &dual30);
    return d[0] == 0x474e4443u && d[3] == 0xabff0f00u && d[4] == 0x180023c1u &&
           d[5] == 0x55f07f00u && d[6] == 746 && !dual24 && d[7] == 933 && dual30 == 1;
}

/* Validate recorder metadata against the documented FR10 header and slot.
 * The bitstream syntax and flags are unspecified. No compressed pixels here. */
static MEDIA_CHECK uint32_t valid_fr10(const ProRecSlotDesc *s, uint32_t payload, uint32_t stride) {
    return s->magic == PRO_RAW10_MAGIC && s->width && !(s->width & 1u) &&
           s->height && s->bytes <= stride && s->bytes > PRO_RAW10_HDR_BYTES &&
           s->bytes - PRO_RAW10_HDR_BYTES == payload;
}

static MEDIA_CHECK uint32_t trial_fr10(uint32_t *d) {
    ProRecSlotDesc s;
    s.magic = PRO_REC_MAGIC_R10L;
    s.width = 1920;
    s.height = 1080;
    s.bytes = 1620000u + PRO_REC_ENV_HDR_BYTES;
    d[0] = s.magic;
    d[1] = s.width | ((uint32_t)s.height << 16);
    d[2] = PRO_RAW10_HDR_BYTES;
    d[3] = s.bytes - d[2];
    d[4] = pro_rec_mode_mbps_x10(PRO_REC_MODE_RAW10L_1080P60, &d[5]);
    d[6] = pro_rec_mode_mbps_x10(PRO_REC_MODE_RAW10L_38K24, &d[7]);
    if (!valid_fr10(&s, 1620000, s.bytes) ||
        valid_fr10(&s, 1620000, s.bytes - 1) || valid_fr10(&s, UINT32_MAX, s.bytes))
        return 0;
    s.width--;
    if (valid_fr10(&s, 1620000, s.bytes)) return 0;
    s.width++;
    s.magic = PRO_REC_MAGIC_CDNG;
    return !valid_fr10(&s, 1620000, s.bytes) && d[0] == 0x30315246u &&
           d[2] == 16 && d[3] == 1620000 && d[4] == 972 && d[5] == 1 &&
           d[6] == 1555 && d[7] == 1;
}

/* pro_rec_ring_init records the address and validates a proposed byte count.
 * It never accesses the arena. The aligned tag is only a local address for
 * that metadata check. It must never reach a start, frame or DMA operation. */
static MEDIA_CHECK uint32_t trial_capacity(uint32_t *d) {
    _Alignas(16) uint8_t tag[16];
    ProRecRing ring;
    const uint8_t mode = PRO_REC_MODE_MJPEG_1080P60;
    if (pro_rec_ring_init(&ring, tag, 8319, 4112, 2, mode, 1) ||
        pro_rec_ring_init(&ring, tag, 8320, 4096, 2, mode, 1) ||
        pro_rec_ring_init(&ring, tag, 12480, 4112, 3, mode, 1) ||
        !pro_rec_ring_init(&ring, tag, 8320, 4112, 2, mode, 1)) return 0;
    d[2] = ring.slot_stride;
    d[3] = ring.slot_count;
    d[4] = ring.arena_bytes;
    return ring.arena == tag && !ring.active && ring.mode == mode &&
           ring.dual_stripe == 1 && !ring.head && !ring.tail && !ring.next_frame &&
           d[2] == 4160 && d[3] == 2 && ring.mask == 1 && d[4] == 8320 &&
           !ring.slots[0].offset && ring.slots[1].offset == 4160 &&
           !ring.slots[0].bytes && !ring.slots[1].bytes;
}

static MEDIA_CHECK uint32_t trial_mjpeg(uint32_t *d) {
    uint8_t hdr[17];
    uint32_t a,b,c;
    hdr[16] = 0x5a;
    if (pro_mjpeg_write_frame_hdr(hdr, 15, 42, 4096, 1920, 1080)) return 0;
    d[1] = pro_mjpeg_write_frame_hdr(hdr, 16, 42, 4096, 1920, 1080);
    if (d[1] != 16 || hdr[16] != 0x5a) return 0;
    d[0] = read_le32(hdr);
    d[5] = pro_rec_mode_mbps_x10(PRO_REC_MODE_MJPEG_1080P30, &a);
    d[6] = pro_rec_mode_mbps_x10(PRO_REC_MODE_MJPEG_1080P60, &b);
    d[7] = pro_rec_mode_mbps_x10(PRO_REC_MODE_MJPEG_4K30_Q88, &c);
    return d[0] == 0x47504a4du && read_le32(hdr+4) == 42 &&
           read_le32(hdr+8) == 4096 && read_le32(hdr+12) == 0x04380780u &&
           d[5] == 720 && d[6] == 1080 && d[7] == 1350 && !a && b == 1 && c == 1;
}

static MEDIA_CHECK uint32_t trial_vui(uint32_t *d) {
    static const uint32_t expected[6] = {
        0x020202, 0x091209, 0x090209, 0x020202, 0x010201, 0x090209
    };
    if (PRO_LOG_COUNT != 7) return 0;
    for (uint32_t i = 0; i < 6; ++i) {
        uint8_t prim, xfer, mat;
        if (pro_log_get_vui((ProCinemaLogProfile)(i+1), &prim, &xfer, &mat) != 1)
            return 0;
        d[i] = prim | ((uint32_t)xfer << 8) | ((uint32_t)mat << 16);
        if (d[i] != expected[i]) return 0;
    }
    d[6] = pro_log_get_vui(PRO_LOG_NONE, 0, 0, 0);
    d[7] = pro_log_get_vui(PRO_LOG_COUNT, 0, 0, 0);
    return !d[6] && !d[7];
}

static MEDIA_CHECK uint32_t trial_monitor(uint32_t *d) {
    static const uint32_t input[8] = {
        0, 1, (328u<<8)-1, 328u<<8, 1u<<20, 1u<<22, (1u<<23)-1, 1u<<23
    };
    static const uint16_t minus_db10[8] = {960,960,400,400,181,60,0,0};
    static const uint8_t bars[8] = {0,0,0,1,11,17,20,20};
    for (uint32_t i = 0; i < 8; ++i) {
        int32_t att = -pro_audio_lin24_to_dbfs_x10(input[i]);
        uint32_t bar = pro_audio_lin24_to_ui_bar(input[i]);
        d[i] = (uint16_t)att | (bar << 16);
        if (att != minus_db10[i] || bar != bars[i]) return 0;
    }
    return 1;
}

MEDIA_SCALAR
uint32_t pro_trial_media(uint32_t option, uint32_t detail[8]) {
    if (!detail) return 0;
    switch (option) {
    case 1: return trial_dng(detail);
    case 2: return trial_fr10(detail);
    case 3:
        if (!trial_mjpeg(detail)) return 0;
        return trial_capacity(detail);
    case 4: return trial_vui(detail);
    case 5: return trial_monitor(detail);
    default: return 0;
    }
}
#endif

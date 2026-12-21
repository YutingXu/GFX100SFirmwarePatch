/* SPDX-License-Identifier: GPL-3.0-only
 * Run from the repository root using Clang with AddressSanitizer.
 * clang -DGFX_HOST_BUILD -O1 -g -fsanitize=address,undefined -Ipayload/src \
 *   tests/test_eye5_picker.c payload/src/pro_stock_cdaf_eye5_neon.c -o /tmp/test_eye5_picker
 */
#include "pro_stock_cdaf_eye5_neon.h"
#include <assert.h>

/* The 2.13 picker initializes both candidates even when the caller
 * consumes only the first. Use distinct coordinates to catch a swap. */
static i32 pick(i16 *scores, u16 *points, const u16 *roi, u16 thr, u8 *blobs) {
    (void)roi;
    (void)thr;
    (void)blobs;
    scores[0] = 20;
    scores[1] = 16384;
    points[0] = 25;
    points[1] = 21;
    points[2] = 12;
    points[3] = 15;
    return 1;
}

static void score(i16 *out, const u8 *blob, const u16 *roi, u16 thr) {
    (void)blob;
    (void)roi;
    (void)thr;
    *out = 95;
}

static u32 threshold(u32 address) {
    assert(address == 0x5e15);
    return 80;
}

/* Satisfy the unrelated face smoothing dependency on host linkers. */
u32 gfx_chase_subject_cnn_inject_face_list(u8 *list, u32 w, u32 h) {
    (void)list;
    (void)w;
    (void)h;
    return 0;
}

int main(void) {
    static const i16 cosine[24] = { [12] = 4096 };
    static const i16 sine[24] = { 0 };
    static u16 labels[40 * 40] = { [21 * 40 + 25] = 1 };
    u8 blob[28] = { [0] = 1, [12] = 1 };
    const u16 center[2] = { 277, 148 };
    const u16 roi[5] = { 160, 40, 40, 40, 40 };
    const i16 cfg[4] = { 0 };
    u16 point[2] = { 0 };
    g_pro_cdaf_eye5_host_hooks = (ProCdafEye5HostHooks){
        .eye5_pick_best = pick, .eye5_score_blob = score,
        .param_get_u8 = threshold, .eye5_label_map = labels,
        .cos_q12_lut = cosine, .sin_q12_lut = sine,
    };
    i32 ok = gfx_eye5_refine_validate_neon(point, center, 1024, roi, 0, 9, cfg, blob);
    assert(ok == 1 && point[0] == 282 && point[1] == 149);
    return 0;
}

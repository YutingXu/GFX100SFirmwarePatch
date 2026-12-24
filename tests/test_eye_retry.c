/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_eye_retry.h"
#include "pro_af_options.h"
#include <assert.h>
#include <string.h>

volatile uint8_t eye_cancel;
uint32_t g_pro_af_uses[AFCNT_COUNT];
static uint16_t primary[4], candidate[2];
static unsigned calls, expected_eye;
static int status, found, cancel_during_search;
static uint8_t face[20] = { [12] = 100, [19] = 1 };
static const uint8_t image[1] = {0};

int stock_pair(const uint8_t *f, const uint8_t *img, uint32_t w, uint32_t h, uint16_t *out) {
    assert(f == face && img == image && w == 320 && h == 240);
    memcpy(out, primary, sizeof(primary));
    return status;
}

int gfx_eye_search_candidate(uint16_t *point, const uint8_t *img, uint32_t w, uint32_t h,
                             uint32_t span, const uint16_t *params, uint32_t roll, uint32_t eye) {
    assert(++calls == 1 && eye == expected_eye);
    assert(img == image && w == 320 && h == 240 && span == face[12] * 35u / 100u && roll == 30);
    assert(params[0] == 160 && params[1] == 40 && params[2] == 40 &&
           params[3] == 40 && params[4] == 40);
    assert(point[0] == (eye == 9 ? 100 : 150) && point[1] == 120);
    memcpy(point, candidate, sizeof(candidate));
    if (cancel_during_search) eye_cancel = 1;
    return found;
}

static void check(unsigned attempts, uint16_t x, uint16_t y) {
    uint16_t points[4] = {100, 120, 150, 120};
    uint16_t expected[4];
    memcpy(expected, primary, sizeof(expected));
    if (x || y) {
        unsigned i = expected_eye == 9 ? 0 : 2;
        expected[i] = x;
        expected[i+1] = y;
    }
    calls = 0;
    uint32_t before[AFCNT_COUNT];
    memcpy(before, g_pro_af_uses, sizeof before);
    assert(gfx_eye_pair_retry(face, image, 320, 240, points) == status);
    assert(calls == attempts && !memcmp(points, expected, sizeof(points)));
    before[AFCNT_RETRY] += attempts; before[AFCNT_RETRY_FOUND] += x || y;
    assert(!memcmp(before, g_pro_af_uses, sizeof before));
}

int main(void) {
    status = found = 1;
    check(0, 0, 0); /* no confirmed eye */
    primary[2] = 149; primary[3] = 121;
    expected_eye = 9;
    candidate[0] = 102; candidate[1] = 118;
    check(1, 102, 118);
    status = 0;
    check(0, 0, 0);
    status = 1;
    found = 0;
    check(1, 0, 0);
    found = 1;
    cancel_during_search = 1;
    check(1, 0, 0);
    check(0, 0, 0);
    cancel_during_search = eye_cancel = 0;
    face[19] = 12;
    check(0, 0, 0);
    face[19] = 1;
    candidate[0] = 320;
    check(1, 0, 0);
    candidate[0] = 112; /* excessive drift */
    check(1, 0, 0);
    candidate[0] = 102;
    primary[2] = 110; /* too close to partner */
    check(1, 0, 0);
    primary[0] = 98; primary[1] = 121;
    check(0, 0, 0); /* both present */
    primary[2] = primary[3] = 0;
    candidate[0] = 149;
    expected_eye = 10;
    check(1, 149, 118);
    face[12] = 19; /* 20% is 3.8 px. */
    candidate[0] = 150; candidate[1] = 120;
    primary[0] = 147; primary[1] = 120;
    check(1, 0, 0);
    primary[1] = 123; /* diagonal separation exceeds 3.8 px */
    check(1, 150, 120);
    return 0;
}

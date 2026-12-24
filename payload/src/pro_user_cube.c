/* SPDX-License-Identifier: GPL-2.0-only */
/* Empty assets for ordinary builds. The packer substitutes a generated
 * translation unit when the user supplies a look. */
#include <stdint.h>

const uint32_t g_pro_user_cube_present = 0;
const uint16_t g_pro_user_cube[1] __attribute__((aligned(64))) = {0};
const uint32_t g_pro_user_flog_size = 0;
const uint8_t g_pro_user_flog[2080] = {0};

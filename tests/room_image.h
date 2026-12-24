/* SPDX-License-Identifier: GPL-2.0-only
 * Find the extra-room image that belongs to a slot image. See docs/ROOM.md. */
#ifndef ROOM_IMAGE_H
#define ROOM_IMAGE_H
#include <stdio.h>
#include <string.h>
#include <unistd.h>
/* ".../gfx100s_pro_slot_a.bin" at 0x00E80000 gives ".../gfx100s_pro_room_a.bin".
 * Returns its load address, or 0 when this build has no room. */
static inline unsigned room_image(const char *slot_file, unsigned slot_base, char *path, size_t size) {
    int n = snprintf(path, size, "%s", slot_file);
    char *at = n > 0 && (size_t)n < size ? strstr(path, "pro_slot_") : NULL;
    if (!at) return 0;
    memcpy(at, "pro_room_", 9);
    return access(path, R_OK) ? 0 : slot_base == 0xe80000 ? 0xda0000 : 0xde0000;
}
#endif

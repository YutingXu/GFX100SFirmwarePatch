/* SPDX-License-Identifier: GPL-2.0-only
 * Built with the changed pro_shoot_gate.c of the tree, on the host. */
#include <assert.h>
#include <stdio.h>
#include "pro_shoot_gate.h"
int main(void) {
    assert(pro_shoot_bulb_left(60000u, 0u) == 60u);
    assert(pro_shoot_bulb_left(60000u, 1u) == 60u);
    assert(pro_shoot_bulb_left(60000u, 100u) == 59u);
    assert(pro_shoot_bulb_left(60000u, 5999u) == 1u);
    assert(pro_shoot_bulb_left(60000u, 6000u) == 0u);
    assert(pro_shoot_bulb_left(60000u, 0xFFFFFFFFu) == 0u);
    assert(pro_shoot_bulb_left(3600000u, 0u) == 3600u);
    assert(pro_shoot_bulb_left(3600000u, 359999u) == 1u);
    puts("bulb clock OK");
}

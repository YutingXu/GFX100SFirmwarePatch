/* SPDX-License-Identifier: GPL-2.0-only
 * The heap uiMPL001, made and filled by stock's own code as the interface does it at start. Used by the replays of
 * FALSE COLOR and EV ZONES. `call` runs one stock function in the emulator and returns r0. */
#ifndef STOCK_HEAP_H
#define STOCK_HEAP_H
enum { HEAP = 0x01b232bc, HEAP_ID = HEAP + 0xbb800, HEAP_CTRL = 0x0007c130, HEAP_FREE = HEAP_CTRL + 8, HEAP_SIZE = 768000 };
static uint32_t heap_take(uint32_t (*call)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), uint32_t bytes) {
    assert(!call(0x0004f568, 1, bytes, 0x00495000, 0));
    return get(0x00495000);
}
static void heap_make(uint32_t (*call)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)) {
    assert(!call(0x00040f50, HEAP_CTRL, 0x0007c164, HEAP, HEAP_SIZE));
    put(0x0007bd00, HEAP_CTRL); put(HEAP_ID, 1); put(0x0005b610, 16);
    for (int i = 0; i < 133; i++) { heap_take(call, 192); heap_take(call, 3084); }      /* 133 mailboxes, two pieces each */
    assert(get(HEAP_FREE) > 320000 && get(HEAP_FREE) < 340000);
}
#endif

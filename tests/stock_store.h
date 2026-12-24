/* SPDX-License-Identifier: GPL-2.0-only
 * Stand-in for stock's store 0x0215DEBC in replays that have no kernel for it: it asks our hook first, as on the camera, and
 * checks what our code gives stock. Under LIVE ND and STAR TRAILS that is STILL IMAGE (0x5F3, 0), under HDR MERGE AE BKT
 * (0x609, 0), and under a 4:3 movie size UHD (0x406, 0). Any other group, value or mode stops the test. The including file has cpu and the Unicorn header. */
static uint32_t store_group, store_value;     /* what our menu hook was last asked to store, by the test */
static unsigned store_told, store_inside;     /* how often stock was told; the hook is entered from the store */
static void store_on_menu(uc_engine *uc, uint64_t at, uint32_t size, void *user) {
    (void)at; (void)size; (void)user;
    if (store_inside) { store_inside = 0; return; }
    uc_reg_read(uc, UC_ARM_REG_R0, &store_group); uc_reg_read(uc, UC_ARM_REG_R1, &store_value);
    store_group &= 0xffffu;
}
static uint32_t store_wanted(uint32_t group, uint32_t v) {
    if ((group == 0x7d5u && v) || (group == 0x608u && v == 0x20u)) return 0x5f3u;           /* LIVE ND */
    if ((group == 0x7e9u && v) || (group == 0x5e0u && v >= 0x62u)) return 0x5f3u;           /* STAR TRAILS */
    if ((group == 0x7deu && v) || (group == 0x609u && v == 0x61u)) return 0x609u;           /* HDR MERGE */
    if (group == 0x406u && (v == 0x20u || v == 0x21u)) return 0x406u;                        /* a 4:3 size: UHD */
    return 0u;
}
static void store_on_stock(uc_engine *uc, uint64_t at, uint32_t size, void *user) {
    uint32_t g, v, want = store_wanted(store_group, store_value);
    (void)at; (void)size; (void)user;
    uc_reg_read(uc, UC_ARM_REG_R0, &g); uc_reg_read(uc, UC_ARM_REG_R1, &v);
    if (!want || g != want || v) {
        fprintf(stderr, "stock's store got %x, %x after the choice %x, %x, wanted %x, 0\n", g, v, store_group, store_value, want);
        exit(1);
    }
    store_inside = 1; ++store_told;
}
/* hook: our menu_commit in this slot. Call again for the other slot. */
static void store_stand_in(uint32_t hook) {
    static uc_hook stock, ours[2]; static unsigned n;
    const uint32_t code[2] = {0xe51ff004u, hook};
    if (uc_mem_write(cpu, 0x0215debcu, code, sizeof code) || n >= 2 ||
        (!n && uc_hook_add(cpu, &stock, UC_HOOK_CODE, store_on_stock, NULL, 0x0215debcul, 0x0215debcul)) ||
        uc_hook_add(cpu, &ours[n++], UC_HOOK_CODE, store_on_menu, NULL, (uint64_t)hook, (uint64_t)hook)) { fprintf(stderr, "no stand-in for stock's store\n"); exit(1); }
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Run the real HYB2 boot code of a built card over stock RAM and compare all of
 * RAM with the expected result, for a sound room and for a damaged one.
 * Offline Cortex-A7 guest. No camera access. Driven by trace_room_boot.py.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #x); abort(); } } while (0)
#define U(x) CHECK((x) == UC_ERR_OK)
enum { RAM = 0x466c000, LOW = 0x85520, LINES = RAM / 32 };
/* What the mod areas hold at power-on. Real DRAM starts with noise, not zero. */
static const char *const starts[] = {"zero", "a5", "ff", "camera"};
static uint8_t noise_room[0x80000], noise_shared[0x20000];
static uint8_t stock[RAM], modded[RAM], plain[RAM], got[RAM], boot[0x1e0000], cleaned[LINES];
static uc_engine *vm;
static unsigned icache;
static void reg(int id, uint32_t v) { U(uc_reg_write(vm, id, &v)); }
static uint32_t get(int id) { uint32_t v; U(uc_reg_read(vm, id, &v)); return v; }
static uint32_t w(uint32_t a) { uint32_t v; U(uc_mem_read(vm, a, &v, 4)); return v; }
static void code(uc_engine *uc, uint64_t pc, uint32_t n, void *arg) {
    (void)uc; (void)n; (void)arg;
    uint32_t op = w((uint32_t)pc);
    if (op == 0xee070f3a) { uint32_t a = get(UC_ARM_REG_R0); if (a < RAM) cleaned[a / 32] = 1; }
    if (op == 0xee070f15) ++icache;
}
static void led(uc_engine *uc, uc_mem_type t, uint64_t a, int n, int64_t v, void *arg) {
    (void)uc; (void)t; (void)n; (void)arg;
    if (a == 0xfff41380 && (uint32_t)v == 0xc0004) { fprintf(stderr, "halt with red LED\n"); abort(); }
}
static uint64_t steps;
static void block(uc_engine *uc, uint64_t pc, uint32_t n, void *arg) { (void)uc; (void)pc; (void)arg; steps += n / 4; }
static uint64_t stage(uint32_t a, uint32_t b) {
    steps = 0; U(uc_emu_start(vm, a, b, 0, 0)); CHECK(get(UC_ARM_REG_PC) == b); return steps;
}
static void run(const char *name, unsigned dirty, unsigned n, uint32_t at, uint32_t bytes, uint32_t swap) {
    U(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &vm));
    U(uc_ctl_set_cpu_model(vm, UC_CPU_ARM_CORTEX_A7));
    U(uc_mem_map_ptr(vm, 0, RAM, UC_PROT_ALL, got));
    U(uc_mem_map(vm, 0xfff41000, 4096, UC_PROT_READ | UC_PROT_WRITE));
    U(uc_mem_map(vm, 0xfff3c000, 4096, UC_PROT_READ));   /* timer 7, for --start-marks */
    memcpy(got, stock, RAM);
    static const uint32_t cold[][2] = {{LOW, 0x1e0000}, {0x860000, 0x8a0000}, {0x983ec0, 0x9a0000},
        {0xda0000, 0xe20000}, {0xe80000, 0xf20000}, {0xf80000, 0x1000000}};
    for (unsigned i = 0; i < sizeof cold / sizeof *cold; i++)
        memset(got + cold[i][0], dirty == 1 ? 0xa5 : dirty ? 0xff : 0, cold[i][1] - cold[i][0]);
    if (dirty == 3) {
        /* The dumps cover the rooms and the shared area. Spread the same noise over the slots and the arena. */
        memcpy(got + 0xda0000, noise_room, sizeof noise_room);
        memcpy(got + 0xe80000, noise_room, sizeof noise_room);
        memcpy(got + 0xf00000, noise_shared, sizeof noise_shared);
        memcpy(got + 0xf80000, noise_room, sizeof noise_room);
        memcpy(got + 0x860000, noise_room, 0x40000);
    }
    memcpy(got, boot, n);
    memset(cleaned, 0, sizeof cleaned); icache = 0;
    uc_hook h1, h2, h3, h4;
    /* Maintenance instructions only occur in the stub and its helpers. */
    U(uc_hook_add(vm, &h1, UC_HOOK_CODE, code, NULL, 0x2066c, 0x2066c));
    U(uc_hook_add(vm, &h2, UC_HOOK_CODE, code, NULL, 0x20538, 0x205dc));
    U(uc_hook_add(vm, &h3, UC_HOOK_MEM_WRITE, led, NULL, 0xfff41000, 0xfff41fff));
    U(uc_hook_add(vm, &h4, UC_HOOK_BLOCK, block, NULL, 1, 0));
    reg(UC_ARM_REG_SP, 0x1e000); reg(UC_ARM_REG_LR, 0x158);
    uint64_t early = stage(0x20000, 0x15dc);
    CHECK(get(UC_ARM_REG_LR) == 0x158 && get(UC_ARM_REG_R0) == 0);
    /* The NOR load puts stock code back over the low part of the card image. */
    memcpy(got + 0x40000, stock + 0x40000, LOW - 0x40000);
    memset(got + LOW, dirty == 1 ? 0xa5 : dirty ? 0xff : 0, 0x1e0000 - LOW);
    if (swap) { uint32_t t = w(at), u = w(swap); CHECK(t != u);
        U(uc_mem_write(vm, at, &u, 4)); U(uc_mem_write(vm, swap, &t, 4)); }
    else for (uint32_t i = 0; i < bytes; i++) got[at + i] ^= bytes < 16 ? 1 : got[at + i];
    reg(UC_ARM_REG_R0, 0x1111); reg(UC_ARM_REG_R1, 0x2222); reg(UC_ARM_REG_R3, 0x57950);
    uint64_t late = stage(0x180, 0x57950);
    CHECK(get(UC_ARM_REG_R0) == 0x1111 && get(UC_ARM_REG_R1) == 0x2222 && get(UC_ARM_REG_SP) == 0x1e000);
    CHECK(w(0x206fc) == 1 && icache == 1);
    const uint8_t *want = bytes || swap ? plain : modded;
    for (uint32_t i = LOW; i < RAM; i++) if (got[i] != want[i]) {
        fprintf(stderr, "%s: %08x has %02x, expected %02x\n", name, i, got[i], want[i]); abort(); }
    static const uint32_t clean[][2] = {{0x860000, 0x8a0000}, {0xda0000, 0xe20000},
        {0xe80000, 0xf00000}, {0xf80000, 0x1000000}};
    for (unsigned i = 0; i < 4; i++) for (uint32_t a = clean[i][0]; a < clean[i][1]; a += 32) CHECK(cleaned[a / 32]);
    if (want == modded) for (uint32_t i = 0x1e0000; i < RAM; i += 32)
        if ((i < 0x860000 || i >= 0x1000000) && memcmp(stock + i, got + i, 32)) CHECK(cleaned[i / 32]);
    /* A second core arriving later sees the release flag and drops its own I-cache. */
    reg(UC_ARM_REG_R10, 0x57950); reg(UC_ARM_REG_R8, 1); reg(UC_ARM_REG_R9, 2);
    stage(0x205b4, 0x57950); CHECK(icache == 2);
    printf("PASS %-26s start %-6s stage %llu, verify/apply %llu instructions -> %s\n", name,
           starts[dirty], (unsigned long long)early, (unsigned long long)late,
           want == plain ? "plain stock RAM, no patch, slots and rooms empty" : "all RAM as built");
    U(uc_close(vm));
}
int main(int argc, char **argv) {
    CHECK(argc >= 3 && fread(stock, 1, RAM, stdin) == RAM && fread(modded, 1, RAM, stdin) == RAM &&
          fread(plain, 1, RAM, stdin) == RAM);
    FILE *f = fopen(argv[1], "rb"); CHECK(f);
    size_t n = fread(boot, 1, sizeof boot, f); CHECK(n > 0x40060 && feof(f)); fclose(f);
    setbuf(stdout, NULL);
    unsigned kinds = atoi(argv[2]);
    CHECK(kinds == 3 || kinds == 4);
    if (kinds == 4) CHECK(fread(noise_room, 1, sizeof noise_room, stdin) == sizeof noise_room &&
                          fread(noise_shared, 1, sizeof noise_shared, stdin) == sizeof noise_shared);
    for (unsigned dirty = 0; dirty < kinds; dirty++) {
        run("sound card", dirty, n, 0, 0, 0);
        for (int i = 3; i + 3 < argc; i += 4)
            run(argv[i], dirty, n, strtoul(argv[i+1], 0, 0), strtoul(argv[i+2], 0, 0), strtoul(argv[i+3], 0, 0));
    }
    return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only
 * Native UHD crop experiment. Reuse the exact 2.13 ARM controls, services
 * and device boundaries used by the Open Gate tests. The renamed entry
 * point is never called. Only main has an implicit return in C. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreturn-type"
#define main trace_open_gate_main
#include "trace_open_gate.c"
#undef main
#pragma clang diagnostic pop

enum {
    GEOM2 = 0x0275b60c + 2*58, STRIP = 0x06000000,
    STRIDE = 11776*2, LINES = 2208, SPAN = LINES*STRIDE,
    WIDTH = 3840, HEIGHT = 2160, LEFT = 24, TOP = 24,
    SLOT = 0xbaf9c000, SLOT_BYTES = 0x12de000, OFFSET = 0x84080,
    RAW_PITCH = 8192, RAW_WIDTH = 3887, CROP = ROW4+0x100
};

static int captured;
static uint8_t first_notice[32], first_raw[48];

static void uhd_notice(void) {
    if (captured)
        check(uc_mem_write(cpu, INFO, first_notice, sizeof first_notice));
    recorder_input(91, 0);
    if (captured) {
        uint8_t notice[32], raw[48];
        check(uc_mem_read(cpu, INFO, notice, sizeof notice));
        check(uc_mem_read(cpu, RAW, raw, sizeof raw));
        assert(!memcmp(notice, first_notice, sizeof notice));
        assert(!memcmp(raw, first_raw, sizeof raw));
        puts("captured 32-byte notice retained, ARM-generated 48-byte RAW descriptor matches");
    }
}

static void source_controls(void) {
    Geometry s = geometry(61);
    assert(s.kind == 0 && s.geom == 2 && s.secondary == 23);
    assert(call(0x25097c0, 61, 0, 0, 0) == 3*510);
    assert(call(0x25097c0, 91, 0, 0, 0) == 5*510);
    expect_rect(s.input, 11776, 6472, 0, 0);
    expect_rect(s.source, 11664, 6454, 48, 18);
    expect_rect(s.window, 11760, 6456, 0, 16);
    expect_rect(s.active, 9534, 6356, 1112, 112);
    expect_rect(s.relative, 3178, 2118, 354, 31);
    call(0x239a484, 61, 0, SCRATCH, 0);
    expect_rect(rectangle(SCRATCH+4), 11760, 6456, 0, 16);
    expect_rect(crop(61, WIDE), 3176, 1786, 355, 197);
    assert(call(0x2398f98, 61, 0, 0, 0) == 3 && call(0x2399000, 61, 0, 0, 0) == 3);
    expect_rect(centered(61, WIDE, 10000, 10000), 3178, 1787, 0, 165);
    assert(!call(0x220809c, STRIP, 0, 61, SCRATCH));
    assert(word(SCRATCH+16) == STRIDE && word(SCRATCH+24) == STRIDE*6472);
    printf("S03 61 class 0 geometry 2 pitch %u span %u, active 9534x6356, "
           "relative 3178x2118, 16:9 3176x1786\n", word(SCRATCH+16), word(SCRATCH+24));
    const unsigned slot = SLOTS+3*2040;
    for (unsigned i = 5; i <= 8; ++i) assert(word(slot+8*i) == i+1);
    unsigned start = word(slot+0x2c) | word(slot+0x34)<<8;
    unsigned lines = word(slot+0x3c) | word(slot+0x44)<<8;
    assert(start == 1273 && lines == 6364 && word(slot+12) == 0x80);
    unsigned skip = (lines-LINES)/2;
    assert(skip == 2078 && start+skip == 3351 && !(skip&1));
    /* The 6364-line pair in the geometry table differs from the 6456
     * lines reported by 0x239a0d0. Use it only as a coordinate hypothesis. */
    unsigned y0 = word(GEOM2+22)&65535, rows = word(GEOM2+26)&65535;
    assert(y0 == 108 && rows == lines && y0+rows/2 == s.active.y+s.active.h/2);
    printf("S03 1273+%u=3351, 2208 within 6364, hypothesized y=%u, "
           "final 2160 begins at %u\n", skip, y0+skip, y0+skip+TOP);
    assert((word(GEOM2+0x2f)&65535) == 0x0104);
    /* Private removal of both divisors only for the centering probe. */
    store(GEOM2+0x30, 0, 1);
    expect_rect(geometry(61).relative, 9534, 2118, 1064, 31);
    store(GEOM2+0x2f, 0, 1);
    expect_rect(geometry(61).relative, 9534, 6356, 1064, 94);
    Rect r = centered(61, WIDE, (WIDTH*10000+9533)/9534, (HEIGHT*10000+6355)/6356);
    expect_rect(r, WIDTH, HEIGHT, 2847, 2098);
    assert(s.active.x+r.x == 3959 && s.active.y+r.y == y0+skip+TOP);
    store(GEOM2+0x2f, 4, 1);
    store(GEOM2+0x30, 1, 1);
    expect_rect(geometry(61).relative, 3178, 2118, 354, 31);
    for (unsigned id = 61; id <= 91; id += 30) {
        call(0x2399ed0, id, 1, SCRATCH, SCRATCH+4);
        assert((word(SCRATCH)&65535) == 1 && (word(SCRATCH+4)&65535) == 1);
    }
    printf("x centers active %u, reported window %u, padded input %u. "
           "Stock request 61 and 91 phase halfwords both 1/1\n",
           s.active.x+r.x, (s.window.w-WIDTH)/2, (s.input.w-WIDTH)/2);
}

static void unsupported_row(void) {
    assert(call(0x2296420, 0, 61, 0, 0) == 2);
    assert(call(0x22965ac, 61, 0, 0, 0) == 11);
    store(SCRATCH, SLOT, 4);
    store(SCRATCH+4, 0, 4);
    assert(invoke(0x22964c4, 0x2295d1c, 61, SCRATCH, 0, 0) == 2);
    assert(resume(0x2295d1c, 0x2295d64) == 0x027372bc);
    assert(address64(SCRATCH) == SLOT);
    /* Reuse the preceding good 0x126e notice with just its ID changed.
     * Stop at the logger, before using the invalid fallback row. */
    store(INFO+0xdd, 61, 1);
    invoke(0x232df88, 0x2313d20, REC, MESSAGE, 0, 0);
    uc_context *saved = save_regs();
    resume(0x2313d20, 0x2313d44);
    set_reg(UC_ARM_REG_R6, REC+0x4000);
    resume(0x2314f24, 0x2314f64);
    assert(word(REC+0xe8c) == 2 && word(REC+0xe90) == 61 && word(REC+0xe94) == 11);
    restore_regs(saved);
    assert(resume(0x232e104, 0x2295d64) == 0x027372bc);
    puts("61 selects mode 2 case 11. Both address and 0x126e paths reach "
         "the row error at 02295d64 before descriptor generation");
}

/* Feed the real ARM field converter a private full-width strip and
 * obtain a view into it. A view retains the producer's stride. */
static uint32_t strip_view(unsigned x) {
    enum { SRC = WORK+0x180, VIEW = SRC+64, FIELD = ROW4+0x58 };
    uint32_t original[6];
    check(uc_mem_read(cpu, FIELD, original, sizeof original));
    assert(x >= LEFT && x-LEFT+RAW_WIDTH <= STRIDE/2);
    unsigned left = x-LEFT+word(ROW4+0x30);
    uint32_t field[] = {STRIDE/2, LINES, left, STRIDE/2-left-3868, 16, 16};
    check(uc_mem_write(cpu, FIELD, field, sizeof field));
    uint32_t src[] = {1, STRIP, STRIP, 0, STRIP, 0, SPAN, STRIDE, STRIDE, LINES, 0x20001, 0};
    check(uc_mem_write(cpu, SRC, src, sizeof src));
    store(FRAME_FP, VIEW, 4);
    store(FRAME_FP+4, 0, 4);
    call(0x2296dc4, REC, 3, 1, SRC);
    check(uc_mem_write(cpu, FIELD, original, sizeof original));
    assert(address64(VIEW+8) == STRIP+2*(x-LEFT));
    assert(word(VIEW+0x18) == SPAN && word(VIEW+0x1c) == STRIDE);
    assert(word(VIEW+0x20) == 2*RAW_WIDTH && word(VIEW+0x24) == LINES);
    uint32_t addr = word(VIEW+8);
    assert(addr+(LINES-1)*STRIDE+2*RAW_WIDTH <= STRIP+SPAN);
    assert(addr+word(VIEW+0x18) > STRIP+SPAN);
    assert(SPAN > word(POOL+8) && word(POOL+8) == SLOT_BYTES-OFFSET);
    printf("ARM view x=%u index=%u phase delta %u pitch %u, full stride "
           "span exceeds type 25 by %u\n", x, (addr-STRIP)/2, x&1,
           word(VIEW+0x1c), SPAN-word(POOL+8));
    return addr;
}

/* Synthetic unpacked 12-bit coordinate ramp. Stock memcpy executes
 * once per row under host control. No camera copy task is implied. */
static unsigned sample(unsigned x, unsigned y) {
    return (x+137*y+(x>>12)*211)&4095;
}

static void copy_strip(unsigned x) {
    assert(!(x&1));
    unsigned view = strip_view(x);
    unsigned out = word(POOL);
    assert(address64(POOL) == SLOT+OFFSET && OFFSET+RAW_PITCH*LINES <= SLOT_BYTES);
    assert((view&7) == 0 && (out&7) == 0);
    check(uc_mem_map(cpu, STRIP, SPAN, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mem_map(cpu, SLOT, SLOT_BYTES, UC_PROT_READ | UC_PROT_WRITE));
    uint16_t row[STRIDE/2], dst[RAW_PITCH/2];
    memset(dst, 0xa5, sizeof dst);
    for (unsigned y = 0; y < LINES; ++y) {
        for (unsigned i = 0; i < STRIDE/2; ++i) row[i] = sample(i, y);
        check(uc_mem_write(cpu, STRIP+y*STRIDE, row, sizeof row));
        check(uc_mem_write(cpu, out+y*RAW_PITCH, dst, sizeof dst));
    }
    store(out-4, 0xdeadbeef, 4);
    store(out+LINES*RAW_PITCH, 0xdeadbeef, 4);
    for (unsigned y = 0; y < LINES; ++y)
        call(0x12b9fbc, out+y*RAW_PITCH, view+y*STRIDE, 2*RAW_WIDTH, 0);
    for (unsigned y = 0; y < LINES; ++y) {
        check(uc_mem_read(cpu, out+y*RAW_PITCH, dst, sizeof dst));
        for (unsigned i = 0; i < RAW_WIDTH; ++i)
            assert(dst[i] == sample(x-LEFT+i, y));
        for (unsigned i = RAW_WIDTH; i < RAW_PITCH/2; ++i) assert(dst[i] == 0xa5a5);
    }
    assert(word(out-4) == 0xdeadbeef && word(out+LINES*RAW_PITCH) == 0xdeadbeef);
    printf("guest copies x=%u verified %u synthetic samples, %u padding bytes "
           "per row untouched, %u bytes left\n", x, RAW_WIDTH*LINES,
           RAW_PITCH-2*RAW_WIDTH, SLOT_BYTES-OFFSET-LINES*RAW_PITCH);
}

static void release_strip(void) {
    check(uc_mem_unmap(cpu, STRIP, SPAN));
    check(uc_mem_unmap(cpu, SLOT, SLOT_BYTES));
}

static void identity_job(unsigned x) {
    Rect center = centered(91, WIDE, (WIDTH*10000+3867)/3868, (HEIGHT*10000+2175)/2176);
    expect_rect(center, WIDTH, HEIGHT, 14, 8);
    assert(word(ROW4+0x30)+center.x == LEFT && word(ROW4+0x38)+center.y == TOP);
    uint32_t old[6];
    check(uc_mem_read(cpu, CROP, old, sizeof old));
    uint32_t crop[] = {WIDTH, HEIGHT, 2*LEFT, 2*(RAW_WIDTH-WIDTH-LEFT),
                       2*TOP, 2*(LINES-HEIGHT-TOP)};
    check(uc_mem_write(cpu, CROP, crop, sizeof crop));
    uhd_notice();
    assert(word(REC+0xe94) == 12 && address64(RAW+8) == SLOT+OFFSET);
    assert(word(RAW+0x18) == LINES*RAW_PITCH && word(RAW+0x1c) == RAW_PITCH);
    store(FRAME_FP, WORK+0xb00, 4);
    call(0x2297034, REC, RAW, WORK+0xb40, WORK+0xb08);
    assert(word(WORK+0xb00) == 10 && word(WORK+0xb04) == 16);
    assert(word(WORK+0xb08) == 1 && word(WORK+0xb0c) == 0);
    assert(!((center.x|center.y|x)&1));
    process_frame(LINES);
    assert(word(PICTURE+0x18) >= LINES*18432 && word(OUTPUT+0x18) == HEIGHT*11008);
    /* Negative control: a 3840-wide crop starting at column 96 cannot
     * fit the actual 3888-wide processing descriptor. */
    store(CROP+8, 2*96, 4);
    movie_task();
    resume(movie_handler(9, 0x129f, 0x2339044), 0x2339080);
    assert(resume(0x2339094, 0x229e6bc) == 0x02737380);
    puts("malformed 3840x2160+96+24 -> RSZ_RANGE_ERROR");
    store(CROP+8, 2*LEFT, 4);
    movie_task();
    resume(movie_handler(9, 0x129f, 0x2339044), 0x2339080);
    assert(resume(0x2339094, 0x229f6a0) == 1);
    resume(0x229f6a0, 0x23391c4);
    assert(word(SCALE+8) == 4096 && word(SCALE+12) == 4096);
    assert(word(OUTPUT+0x1c) == 11008 && word(OUTPUT+0x18) == 11008*HEIGHT);
    assert(word(OUTPUT+0x20) == WIDTH*2 && word(OUTPUT+0x24) == HEIGHT);
    resume(movie_handler(10, 0x12a0, 0x2339228), 0x2339248);
    resume(0x233924c, 0x23392a4);
    resume(0x23392fc, 0x22b7fd8);
    unsigned src = reg(UC_ARM_REG_R2);
    assert(address64(src+8) == address64(PROC+8));
    assert(word(src+0x30) == 2*LEFT && word(src+0x34) == 2*TOP);
    assert(word(src+0x38) == WIDTH && word(src+0x3c) == HEIGHT);
    assert(reg(UC_ARM_REG_R3) == OUTPUT && word(reg(UC_ARM_REG_SP)) == RESZ);
    uc_context *saved = save_regs();
    resume(0x22b7fd8, 0x128f474);
    set_reg(UC_ARM_REG_R0, 0);
    assert(resume(0x22b8040, 0x12904f8) == RESZ);
    assert(word(RESZ+0x48) == SCALE);
    assert(word(RESZ+0x10)+1 == 3888 && word(RESZ+0x14)+1 == LINES);
    assert(word(RESZ+0x28)+1 == WIDTH && word(RESZ+0x2c)+1 == HEIGHT);
    assert(word(RESZ+0x38) == 2*18432 && word(RESZ+0x3c) == 2*11008);
    restore_regs(saved);
    /* Bridge device completion only. Stop at the encoder queue. */
    set_reg(UC_ARM_REG_R0, 1);
    resume(0x229fcc0, 0x2339360);
    assert(address64(PICTURE+8) == address64(OUTPUT+8));
    resume(movie_handler(18, 0x12ac, 0x2339cc4), 0x2339cd4);
    unsigned arg = resume(0x2339cd8, 0x1202154);
    assert(word(arg) == REC && address64(arg+8) == address64(OUTPUT+8));
    printf("guest x=%u: 3888x2208 -> 3840x2160+24+24, phase 1,0, Q12 4096/4096, "
           "pitches 8192/18432/11008, bytes %u, queue 0x%llx\n", x, word(OUTPUT+0x18),
           (unsigned long long)address64(arg+8));
    check(uc_mem_write(cpu, CROP, old, sizeof old));
}

/* Stay on the observed type-directory mode 6 for both cases. */
static void uhd_pools(void) {
    store(POOL_MODE, 6, 1);
    allocate(25, 10, WORK+8, RAW_PITCH, SLOT_BYTES);
    allocate(27, 8, PROC, 18432, 0x4968000);
    allocate(28, 22, OUTPUT, 11008, 0x16ad000);
    assert(address64(OUTPUT+8) == 0x2e6c5000);
    recorder_addresses(91);
}

static void uhd_control(void) {
    uhd_pools();
    uhd_notice();
    recorder_phase(91);
    direct_uhd();
    process_frame(LINES);
    movie_resize(WIDTH, HEIGHT, GENERATED_CONTROL, 0);
    assert(word(SCALE+8) == 4125 && word(SCALE+12) == 4126);
}

int main(int argc, char **argv) {
    assert(argc == 2 || argc == 3 || argc == 4);
    setbuf(stdout, NULL);
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
#if UC_API_MAJOR > 2 || UC_API_MINOR >= 1
    /* Packed aspect at 0x03515b5a requires unaligned DDR word loads. */
    uc_arm_cp_reg control = {.cp = 15, .crn = 1};
    check(uc_reg_read(cpu, UC_ARM_REG_CP_REG, &control));
    control.val |= 1;
    check(uc_ctl_tlb_mode(cpu, UC_TLB_VIRTUAL));
    check(uc_reg_write(cpu, UC_ARM_REG_CP_REG, &control));
#endif
    FILE *file = fopen(argv[1], "rb");
    assert(file);
    uint8_t buffer[65536];
    for (unsigned i = 0; i < 0x2a00000; i += sizeof buffer) {
        assert(fread(buffer, 1, sizeof buffer, file) == sizeof buffer);
        check(uc_mem_write(cpu, i, buffer, sizeof buffer));
    }
    fclose(file);
    store(0x18c3cf0, EEPROM, 4);
    if (argc >= 3) {
        file = fopen(argv[2], "rb");
        assert(file);
        if (fread(buffer, 1, 196, file) == 196) {
            check(uc_mem_write(cpu, EEPROM+0x25f40, buffer, 196));
            have_correction = 1;
        } else assert(ftell(file) == 0);
        assert(fgetc(file) == EOF);
        fclose(file);
    }
    if (argc == 4) {
        file = fopen(argv[3], "rb");
        assert(file && fread(first_notice, 1, sizeof first_notice, file) == sizeof first_notice);
        assert(fread(first_raw, 1, sizeof first_raw, file) == sizeof first_raw && fgetc(file) == EOF);
        fclose(file);
        captured = 1;
    }
    /* Omit logging. Stop before the row error service is invoked. */
    store(0x25b52b8, 0xe12fff1e, 4);
    store(0x2311548, 0xe12fff1e, 4);
    store(0x23221c8, 0xe12fff1e, 4);
    source_controls();
    live_view_control();
    store(REC+0x8cc, 0x2c, 1);
    store(REC+0x8d9, 8, 1);
    store(REC+0x8da, 2, 1);
    store(REC+0xd46, 8, 1);
    uhd_pools();
    uhd_notice();
    unsupported_row();
    uhd_control();
    unsigned odd = strip_view(3959);
    assert(((odd-STRIP)/2)&1);
    puts("x=3959 would invert horizontal parity, no copy attempted");
    uint8_t row[0x120], restored[0x120];
    check(uc_mem_read(cpu, ROW4, row, sizeof row));
    for (unsigned x = 3960; x <= 3968; x += 8) {
        uhd_pools();
        copy_strip(x);
        identity_job(x);
        release_strip();
        check(uc_mem_read(cpu, ROW4, restored, sizeof restored));
        assert(!memcmp(row, restored, sizeof row));
        uhd_control();
    }
    check(uc_close(cpu));
    return 0;
}

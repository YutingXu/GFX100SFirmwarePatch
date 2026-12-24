// SPDX-License-Identifier: GPL-2.0-only
// Offline guest only. Run via trace_jpeg_writer.py to verify the RAM fingerprint.
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "room_image.h"
#include "pro_still_export.h"
#include "pro_format_hooks.h"
#include "pro_native_menus.h"

#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d failed %s\n", __LINE__, #expr); exit(1); \
} } while (0)

u32 gfx_pro_native_menus_get_jpeg_hdr(void) { return PRO_UHDR_MENU_VAL_ULTRA_HDR; }

enum {
    RAM_SIZE = 0x466c000, JOB = 0x4800000, MEDIA = JOB + 0x10000,
    ERROR_BYTE = MEDIA + 0x100, CONTROL = MEDIA + 0x200, CPU_IMAGE = MEDIA + 0x10000,
    STACK = 0x4f00000, END = STACK + 0x10000, DRIVER = END + 0x10000,
    FIRST = DRIVER + 0x1000, APPEND = FIRST + 16, COMPLETE = APPEND + 16,
    PUBLISH = COMPLETE + 16, RELEASE = PUBLISH + 16, LEASE = MEDIA + 0x400,
    MAP = LEASE + 0x80, GAIN = 0x4b00000,
    WRITER = 0x229951c, TASK = 17, COUNT = 65539, SOURCE = 0x23456000
};

static uc_engine *cpu;
static unsigned kind, route, fragments, fail_mask, bad_eoi, name_failure;
static unsigned calls, waits, events, diagnoses, names, driver_lr, checks;
static char slots[3];
static const char *base = "A:\\DCIM\\TEST";
static const ProStillFile *prepared;
static unsigned file_id, first_size;
enum { CAPACITY = 8192, SPACING = 0x20000 };
static unsigned cpu_image = CPU_IMAGE, spacing = SPACING;
static unsigned adapter, stock_entry, stock_index, job_index;
static unsigned leased, published, released, use_output, large;
enum fault {
    NORMAL, UNBOUND, WRONG_CAPTURE, WRONG_RENDER, WRONG_GEOMETRY, WRONG_JOB,
    WRONG_SOURCE, WRONG_CPU, WRONG_SIZE, ALIAS_SOURCE, ALIAS_BASE, ALIAS_JOB,
    ALIAS_STATUS, ALIAS_MAP, SHORT_JOB, SHORT_OUTPUT, BAD_MEDIA, BAD_CONTROL,
    NEXT_LO, NEXT_HI, NEXT_SIZE, SPECIAL_JOB, NO_PUBLISH, PUBLISH_ERROR,
    CHANGED_DURING_PUBLISH, LAST_FAULT,
    RAW_ID=LAST_FAULT, FIT_RENDER, STALE_BLACK, WHITE_MISSING, WHITE_OVERFLOW,
    RAW_TRUNCATED, RAW_PHASE, FIT_OUTSIDE, GRID_SHORT, GRAY_SHORT, GAIN_SHORT,
    GRID_BASE_ALIAS, GRID_RAW_ALIAS, GRAY_GRID_ALIAS, GAIN_JOB_ALIAS,
    RAW_RESULT_ALIAS, BOTH_INPUTS, LAST_BAYER_FAULT, CANCEL_OFFER, SAVED_ROUTE
};
static enum fault fault;
static u32 writer_fields[(MAP-LEASE+56)/4];
#ifdef HDR_CALL
enum { JPEG_CALL = 0x022fa6f4, PRODUCED = MEDIA+0x800, STACK_TEST = 8192,
       PARENT = 0x023072c4, CONTEXT = MEDIA-0x1c, LOCAL_STATUS = STACK+7 };
static const struct entries { unsigned produce, offer, cancel, acquire; } handoff_slots[]={
    {HDR_A}, {HDR_B}
};
static const struct entries *provider;
static unsigned handoff, producer_stack, writer_stack;
static void produce_map(void);
static void offer_map(void);
static void after_save(unsigned result);
#endif
/* Each destination holds an independent snapshot at submit time. */
static struct {
    char name[32];
    u8 bytes[CAPACITY];
    unsigned length;
} received[2][2];

static void check(uc_err status) {
    if (status != UC_ERR_OK) {
        fprintf(stderr, "Unicorn error %s\n", uc_strerror(status));
        exit(1);
    }
}

static uint32_t reg(int id) {
    uint32_t v;
    check(uc_reg_read(cpu, id, &v));
    return v;
}
static void set(int id, uint32_t v) { check(uc_reg_write(cpu, id, &v)); }
static void put(uint32_t addr, uint32_t v) { check(uc_mem_write(cpu, addr, &v, 4)); }
static void byte(uint32_t addr, uint8_t v) { check(uc_mem_write(cpu, addr, &v, 1)); }
static uint32_t get(uint32_t addr) {
    uint32_t v;
    check(uc_mem_read(cpu, addr, &v, 4));
    return v;
}

static void check_file(unsigned index) {
    REQUIRE(get(JOB+0x41a8) == cpu_image + index*spacing);
    REQUIRE(get(JOB+0x41b0) == SOURCE + index*spacing);
    REQUIRE(get(JOB+0x41b4) == (index ? 1u : 7u));
    REQUIRE(get(JOB+0x41b8) == prepared[index].bytes.length);
}

static const char *desktop_hdr;
static unsigned compared_submissions;

static void compare_guest(unsigned address, const ProUhdrFragment *expected, const char *file) {
    FILE *reference = file ? fopen(file,"rb") : NULL;
    REQUIRE(!file || reference);
    u8 block[CAPACITY];
    for (unsigned i=0; i<expected->length; i+=CAPACITY) {
        unsigned n=expected->length-i;
        if (n>CAPACITY) n=CAPACITY;
        check(uc_mem_read(cpu,address+i,block,n));
        REQUIRE(!memcmp(block,expected->data+i,n));
        if (reference) {
            u8 sample[CAPACITY];
            REQUIRE(fread(sample,1,n,reference)==n && !memcmp(block,sample,n));
        }
    }
    if (reference) {
        REQUIRE(fgetc(reference)==EOF && !ferror(reference));
        REQUIRE(!fclose(reference));
        ++compared_submissions;
    }
}

static void match_bytes(unsigned address, const ProUhdrFragment *expected) {
    compare_guest(address,expected,NULL);
}

static void submit(unsigned pc, unsigned filename, unsigned lo, unsigned hi) {
    unsigned sp = reg(UC_ARM_REG_SP), i = calls / strlen(slots);
    unsigned slot = slots[calls % strlen(slots)] - 'A';
    char path[32] = {0};
    check(uc_mem_read(cpu, filename, path, sizeof(path) - 1));
    REQUIRE(filename == JOB + kind * 624 + 0x4330);
    REQUIRE((unsigned)path[0] == 'A' + slot && pc == (i ? APPEND : FIRST) + 4*slot);
    REQUIRE(!strncmp(path+1, base+1, strlen(base)-1));
    REQUIRE(!strcmp(path+strlen(base), kind == 2 ? ".RAF" : ".JPG"));
    REQUIRE(i < fragments);
    REQUIRE(lo == SOURCE + spacing * (file_id+i));
    REQUIRE(hi == (adapter && use_output ? 7 : 1 + i));
    REQUIRE(get(sp) == first_size + i && get(sp+4) == 0);
    if (prepared) {
        // Synthetic source mapping, private to this fixture. The source value,
        // rather than the file index or host buffer, selects the guest bytes.
        unsigned address = cpu_image + (lo - SOURCE);
        REQUIRE(!i && get(JOB+624*kind+0x41a8) == address);
        if (adapter && !kind) {
            check_file(file_id);
            REQUIRE(use_output ? published && !released : released == leased);
        }
        REQUIRE(!received[file_id][slot].length);
        if (large) compare_guest(address,&prepared[file_id].bytes,desktop_hdr);
        else {
            REQUIRE(get(sp) <= CAPACITY);
            check(uc_mem_read(cpu, address, received[file_id][slot].bytes, get(sp)));
        }
        strcpy(received[file_id][slot].name, path);
        received[file_id][slot].length = get(sp);
    }
    unsigned cb = sp + (i ? 8 : 16);
    REQUIRE(get(cb+4) == CONTROL);
    REQUIRE(get(cb) == (slot ? 0x2295be8 : 0x2295b78));
    calls++;
    // Complete synchronously, running the stock callback with a synthetic status.
    driver_lr = reg(UC_ARM_REG_LR);
    set(UC_ARM_REG_R0, CONTROL);
    set(UC_ARM_REG_R1, 2);
    set(UC_ARM_REG_R2, fail_mask & (1u << slot) ? (slot ? 7 : 3) : 0);
    set(UC_ARM_REG_LR, COMPLETE);
    set(UC_ARM_REG_PC, get(cb));
}

static void trace(uc_engine *uc, uint64_t pc, uint32_t size, void *arg) {
    (void)uc; (void)size; (void)arg;
#ifdef HDR_CALL
    if (handoff) {
        if ((pc>=0x23072c4 && pc<=0x23072d0) || (pc>=0x22fa598 && pc<0x22fa7e8) ||
            (pc>=0x22f2750 && pc<0x22f27c8) || (pc>=0x22f3aac && pc<0x22f3c80) ||
            (pc>=0x22f479c && pc<=0x22f47dc) || (pc>=0x22f4828 && pc<0x22f4960) ||
            (pc>=0x22f4a00 && pc<=0x22f4c3c) || (pc>=0x22f36b4 && pc<=0x22f36f4) ||
            (pc>=0x229a5b0 && pc<0x229a5f0) || (pc>=0x22963fc && pc<=0x229641c) ||
            (pc>=0x2295254 && pc<=0x229528c)) return;
        /* Scheduler, notification, clock and diagnostic service boundaries. */
        if (pc==0x22f4330 || pc==0x22f4450 || pc==0x23120c8 || pc==0x23120d8 ||
            pc==0x12e4138) {
            set(UC_ARM_REG_R0,0);
            set(UC_ARM_REG_PC,reg(UC_ARM_REG_LR));
            return;
        }
    }
#endif
    if (pc == 0x229a0b8) {
        checks++;
        if (adapter && !kind) {
            check_file(file_id);
            REQUIRE(reg(UC_ARM_REG_R5)==cpu_image+file_id*spacing+first_size-2);
        }
    }
    if ((pc >= WRITER && pc <= 0x229a4c0) ||
        (pc >= 0x2295b78 && pc <= 0x2295c54) ||
        (pc >= 0x12b1acc && pc <= 0x12b1b28) ||
        (pc >= 0x12b3f0c && pc <= 0x12b3fd4) ||
        (pc >= 0x12b40a8 && pc <= 0x12b4120)) return;
    unsigned a = reg(UC_ARM_REG_R0), b = reg(UC_ARM_REG_R1), c = reg(UC_ARM_REG_R2);
    unsigned result = 0;
    char buf[256];
    switch (pc) {
    case PUBLISH:
        REQUIRE(a==LEASE && leased && !published && !released && !calls && !names);
        REQUIRE(b==prepared[0].bytes.length);
        check_file(1);
        match_bytes(cpu_image,&prepared[0].bytes);
        if (fault==CHANGED_DURING_PUBLISH) put(JOB+0x3fd4,1);
        published++;
        result=fault!=PUBLISH_ERROR;
        break;
    case RELEASE:
        REQUIRE(a==LEASE && leased && !released);
        check_file(1);
        REQUIRE(!events && names==use_output && waits==(use_output && !name_failure));
        released++;
        break;
    case FIRST: case FIRST+4: case APPEND: case APPEND+4:
        submit(pc, a, c, reg(UC_ARM_REG_R3)); return;
    case COMPLETE: set(UC_ARM_REG_LR, driver_lr); break;
    case 0x12ba1b4:
        REQUIRE(c <= sizeof(buf));
        memset(buf, b, c);
        check(uc_mem_write(cpu, a, buf, c));
        result = a;
        break;
    case 0x12b9fbc:
        if (fault==SAVED_ROUTE && b==JOB+0x5141) {
            REQUIRE(a==JOB+0x4330 && c==48);
            names++;
        }
        REQUIRE(c <= sizeof(buf));
        check(uc_mem_read(cpu, b, buf, c));
        check(uc_mem_write(cpu, a, buf, c));
        result = a;
        break;
    case 0x12b4594:
        REQUIRE(fault!=SAVED_ROUTE);
        REQUIRE(a == (route < 2 ? 'A'+route : UINT32_MAX));
        names++;
        check(uc_mem_write(cpu, b, base, strlen(base)+1));
        result = name_failure;
        break;
    case 0x12b99b0:
        REQUIRE(c == 5);
        check(uc_mem_read(cpu, b, buf, c));
        check(uc_mem_write(cpu, a + strlen(base), buf, c));
        result = a;
        break;
    case 0x12b6094: result = TASK; break;
    case 0x12b65ac:
        REQUIRE(a == TASK && (b == 16 || b == 32) && !(events & b));
        events |= b;
        break;
    case 0x12b6534:
        REQUIRE(a == events && c == UINT32_MAX);
        REQUIRE(a == (slots[1] ? 48u : slots[0] == 'A' ? 16u : 32u));
        if (adapter && !kind) check_file(file_id);
        put(b, events);
        events = 0;
        waits++;
        break;
    case 0x2311548:
        REQUIRE(a == 0x273745c && b == 5 && waits > 0);
        REQUIRE(get(c) == CPU_IMAGE + COUNT - 2 && get(c+4) == CPU_IMAGE);
        REQUIRE(get(c+8) == 1 && get(c+12) == SOURCE && get(c+16) == COUNT);
        diagnoses++;
        break;
    case 0x12b1c9c: result = 1; break;
    /* The photo's memory list. No HDR JPEG block is there, so the photo has to stay ordinary. */
    case 0x2291b7c: REQUIRE(adapter && b == 0x2b && c == 0x5f); result = 0; break;
    case 0x2295254: case 0x12e40f4: case 0x2312128:
    case 0x12b6624: case 0x129d2d8: break;
    default:
        fprintf(stderr, "Unknown PC %08x LR %08x args %08x %08x %08x\n",
                (unsigned)pc, reg(UC_ARM_REG_LR), a, b, c);
        exit(1);
    }
    set(UC_ARM_REG_R0, result);
    set(UC_ARM_REG_PC, reg(UC_ARM_REG_LR));
}

static void run(unsigned k, unsigned r, unsigned n, unsigned errors, unsigned bad, unsigned no_name) {
    static const uint8_t zeros[0x11000];
    kind = k; route = r; fragments = n; fail_mask = errors; bad_eoi = bad; name_failure = no_name;
    calls = waits = events = diagnoses = names = checks = leased = released = published = 0;
    strcpy(slots, r == 2 ? "AB" : r == 0 || (r == 3 && k == 2) ? "A" : "B");
    check(uc_mem_write(cpu, JOB, zeros, sizeof(zeros)));
#ifdef HDR_CALL
    /* No JPEG descriptor exists yet. The producer has sole use of RAW. */
    if (handoff) produce_map();
#endif
    byte(JOB+0x4195, r);
    put(MEDIA+4, CONTROL);
    byte(ERROR_BYTE, 0xff);
    unsigned entry = JOB + 624*k;
    first_size = prepared ? prepared[file_id].bytes.length : COUNT;
    unsigned input_id = adapter ? 1 : file_id;
    put(entry+0x41a8, cpu_image + spacing*input_id);
    if (!prepared) {
        put(CPU_IMAGE, 0xd8ff);
        put(CPU_IMAGE+COUNT-2, bad_eoi ? 0 : 0xd9ff);
    }
    for (unsigned i = 0; i < n; i++) {
        unsigned d = entry+0x41b0+24*i;
        put(d, SOURCE + (i+input_id)*spacing);
        put(d+4, i+1);
        put(d+8, adapter ? prepared[input_id].bytes.length : first_size+i);
    }
    if (adapter) {
        if (fault>=NEXT_LO && fault<=NEXT_SIZE) put(JOB+0x41c8+4*(fault-NEXT_LO),1);
        if (fault==SPECIAL_JOB) byte(JOB+0xcd9,1);
        if (fault==BAD_MEDIA) byte(MEDIA,1);
        /* The job reset also clears the lease area. */
        check(uc_mem_write(cpu, LEASE, writer_fields, sizeof writer_fields));
        leased=!kind && fault!=UNBOUND && fault!=SAVED_ROUTE;
        put(STACK,leased ? LEASE : 0);
    }
    set(UC_ARM_REG_R0, JOB); set(UC_ARM_REG_R1, k);
    set(UC_ARM_REG_R2, MEDIA); set(UC_ARM_REG_R3, ERROR_BYTE);
    set(UC_ARM_REG_SP, STACK); set(UC_ARM_REG_LR, END);
    unsigned start=adapter ? (leased ? adapter : stock_entry) : WRITER, stop=END;
#ifdef HDR_CALL
    if (handoff) { offer_map(); start=JPEG_CALL; stop=JPEG_CALL+4; }
#endif
    check(uc_emu_start(cpu, start, stop, 0, large ? 0 : adapter ? 2000000 : 20000));
    REQUIRE(reg(UC_ARM_REG_PC) == stop && reg(UC_ARM_REG_SP) == STACK);
    unsigned out = get(ERROR_BYTE)&255, ret = reg(UC_ARM_REG_R0);
#ifdef HDR_CALL
    if (handoff) {
        out=get(LOCAL_STATUS)&255;
        after_save(out);
    }
#endif
    if (!adapter) printf("kind=%u route=%u slots=%s parts=%u fail=%u badEOI=%u noName=%u calls=%u waits=%u EOI=%u logs=%u return=%u status=%u\n",
           k, r, slots, n, errors, bad, no_name, calls, waits, checks, diagnoses, ret, out);
    REQUIRE(names == 1 && ret == !no_name);
    REQUIRE(waits == (no_name ? 0 : errors ? 1 : n));
    REQUIRE(calls == waits*strlen(slots) && !events);
    REQUIRE(out == (no_name ? 2 : errors & 1 ? 1 : errors ? 2 : 0));
    REQUIRE(checks == (!no_name && k != 2) && diagnoses == checks * bad);
    if (adapter) {
        REQUIRE(leased==(!kind && fault!=UNBOUND && fault!=SAVED_ROUTE) && released==leased);
        REQUIRE(published==(use_output || fault==PUBLISH_ERROR || fault==CHANGED_DURING_PUBLISH));
        if (!kind) check_file(1);
        match_bytes(cpu_image+spacing,&prepared[1].bytes);
    }
}

static void mirror_exports(void) {
    enum { W = 32, H = 24 };
    u16 linear[W*H];
    u8 pixels[W*H], sdr[2048], gray[W*H/64], jpeg[1024], packaged[CAPACITY];
    ProUhdrSource src = {{5, 11, W, H}, linear, sizeof linear, 2*W, 4096, 1};
    ProUhdrMap map;
    for (unsigned i = 0; i < W*H; ++i) {
        pixels[i] = (i%W)*8;
        linear[i] = 4096u << ((i%W)/8);
    }
    unsigned size = gfx_ultrahdr_encode_gray_jpeg(pixels, W, H, sdr, sizeof sdr);
    REQUIRE(size && gfx_pro_uhdr_prepare(&src, gray, sizeof gray, jpeg, sizeof jpeg, &map));
    ProStillInput input = {.frame=src.frame, .sdr={sdr,size}, .map=&map};
    ProStillFile files[2];
    REQUIRE(pro_still_export(&input, PRO_RAWCONV_EXPORT_ULTRAHDR, 1,
                             packaged, sizeof packaged, files) == 2);
    REQUIRE(files[0].mode == PRO_RAWCONV_EXPORT_ULTRAHDR && files[0].bytes.data == packaged);
    REQUIRE(files[0].bytes.length > size + map.length && files[0].bytes.length <= CAPACITY);
    REQUIRE(files[1].mode == PRO_RAWCONV_EXPORT_STD_JPG && files[1].bytes.data == sdr &&
            files[1].bytes.length == size);
    for (unsigned i = 0; i < 2; ++i)
        check(uc_mem_write(cpu, CPU_IMAGE + i*SPACING, files[i].bytes.data, files[i].bytes.length));
    prepared = files;
    // A separate SDR file is a second ordinary JPEG job, never an append.
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        file_id = attempt == 1;
        base = file_id ? "A:\\DCIM\\100_FUJI\\DSCF0002" : "A:\\DCIM\\100_FUJI\\DSCF0001";
        memset(received[file_id], 0, sizeof received[file_id]);
        run(0, 2, 1, attempt == 2 ? 2 : 0, 0, 0);
        for (unsigned slot = 0; slot < 2; ++slot) {
            REQUIRE(received[file_id][slot].length == files[file_id].bytes.length);
            REQUIRE(!memcmp(received[file_id][slot].bytes, files[file_id].bytes.data, first_size));
            REQUIRE(!memcmp(received[file_id][slot].bytes, received[file_id][0].bytes, first_size));
            if (attempt == 1)
                REQUIRE(strcmp(received[0][slot].name, received[1][slot].name));
        }
        printf("Mirrored submissions %s and %s, %u identical bytes per slot\n",
               received[file_id][0].name, received[file_id][1].name, first_size);
    }
    prepared = NULL;
}

/* Mirror the 32-bit ARM lease, including the separate 64-bit writer values.
 * Host pointers are wider and must never be copied into guest descriptors. */
static unsigned transactions;
enum {
    BAYER=0xe000000, FIT=BAYER+32,
    GRID=0xe100000, GRAY=0xe500000, PLANE=0x10000000
};
static struct {
    u32 desc[8];
    ProUhdrRegistration fit;
    const u16 *linear;
    const u8 *gray;
    u32 cells, white, active;
} pair;

#ifdef HDR_CALL
/* The optional producer runs before the JPEG is registered. Then revoke
 * access to RAW, registration, grid and gray pages. Only the encoded gain
 * JPEG and its metadata survive across the handoff. */
static unsigned provider_call(unsigned entry, unsigned a, unsigned b, unsigned c) {
    set(UC_ARM_REG_R0,a); set(UC_ARM_REG_R1,b); set(UC_ARM_REG_R2,c);
    set(UC_ARM_REG_SP,STACK); set(UC_ARM_REG_LR,END);
    check(uc_emu_start(cpu,entry,END,0,large ? 0 : 2000000));
    REQUIRE(reg(UC_ARM_REG_PC)==END && reg(UC_ARM_REG_SP)==STACK);
    return reg(UC_ARM_REG_R0);
}

static void stack_mark(void) {
    u8 data[STACK_TEST];
    memset(data,0xa5,sizeof data);
    check(uc_mem_write(cpu,STACK-STACK_TEST,data,sizeof data));
}

static void stack_extent(unsigned *peak) {
    u8 data[STACK_TEST];
    check(uc_mem_read(cpu,STACK-STACK_TEST,data,sizeof data));
    unsigned i=0;
    while (i<sizeof data && data[i]==0xa5) ++i;
    REQUIRE(i>0 && i<sizeof data);
    if (sizeof data-i>*peak) *peak=sizeof data-i;
}

static unsigned bayer_span(void) {
    return PLANE-BAYER+((pair.desc[2]+4095u)&~4095u);
}

static void produce_map(void) {
    REQUIRE(provider && !kind && pair.active && !get(JOB+0x41a8));
    REQUIRE(!provider_call(provider->produce,BAYER,GRID,0)); /* metadata alias */
    REQUIRE(!provider_call(provider->produce,BAYER,PLANE,0));
    put(BAYER+68,pair.desc[0]+1);
    REQUIRE(!provider_call(provider->produce,BAYER,PRODUCED,0)); /* stale black levels */
    put(BAYER+68,pair.desc[0]);
    REQUIRE(!get(PRODUCED+52) && !get(GAIN));
    stack_mark();
    REQUIRE(provider_call(provider->produce,BAYER,PRODUCED,0)==get(BAYER+96));
    stack_extent(&producer_stack);
    REQUIRE(get(PRODUCED)==pair.desc[0] && get(PRODUCED+4)==pair.fit.frame.render_id);
    REQUIRE(get(PRODUCED+48)==GAIN && get(PRODUCED+52)==get(BAYER+96));
    check(uc_mem_protect(cpu,BAYER,bayer_span(),UC_PROT_NONE));
    writer_fields[11]=PRODUCED;
    writer_fields[1]=0x7000; /* The enclosing save context is separate. */
    writer_fields[20]=0;
}

static void caller_to(unsigned stop) {
    put(CONTEXT,JOB);
    byte(CONTEXT+0x38,TASK);
    byte(CONTEXT+0x46,1); /* scheduler fixture */
    put(STACK,0);
    put(STACK+4,0);
    set(UC_ARM_REG_R5,CONTEXT);
    set(UC_ARM_REG_SP,STACK+32);
    check(uc_ctl_flush_tb(cpu));
    check(uc_emu_start(cpu,PARENT,stop,0,20000));
    REQUIRE(reg(UC_ARM_REG_PC)==stop);
}

static void check_offer(void);
static void offer_map(void) {
    /* Start at the real kind-zero dispatch, including the caller's own
     * stack frame and task row. A blank job does not reach the writer.
     * These flags are controlled branch inputs, not a sampled capture. */
    caller_to(PARENT+12);
    REQUIRE(reg(UC_ARM_REG_SP)==STACK+32 && !calls && !names);
    byte(JOB+0x935,1);
    byte(JOB+0x4194,1);
    byte(JOB+0x5424,1);
    byte(JOB+0x4171,1);
    caller_to(JPEG_CALL);
    REQUIRE(reg(UC_ARM_REG_R3)==LOCAL_STATUS);
    put(LEASE+84,reg(UC_ARM_REG_R3));
    REQUIRE(!provider_call(provider->offer,LEASE,0,0));
    /* The independent +0x5e6a route reaches the same stock call with
     * +0x4171 clear. Preserve the firmware's strict lease eligibility. */
    byte(JOB+0x4171,0);
    byte(JOB+0x5e6a,1);
#ifdef HDR_RECEIPT
    if (fault==SAVED_ROUTE) {
        static const unsigned flags[][2]={HDR_RECEIPT};
        for (unsigned i=0; i<sizeof flags/sizeof *flags; ++i)
            byte(JOB+flags[i][0],flags[i][1]);
        put(JOB+0x53f4,1);
        put(JOB+0x3fd4,0x66660000);
        check(uc_mem_write(cpu,JOB+0x5141,base,strlen(base)+1));
    }
#endif
    caller_to(JPEG_CALL);
    REQUIRE(reg(UC_ARM_REG_R0)==JOB && !reg(UC_ARM_REG_R1));
    REQUIRE(reg(UC_ARM_REG_R2)==MEDIA && reg(UC_ARM_REG_R3)==LOCAL_STATUS);
    REQUIRE(reg(UC_ARM_REG_R11)-0x15==LOCAL_STATUS && reg(UC_ARM_REG_SP)==STACK);
    REQUIRE(reg(UC_ARM_REG_R6)==0x027413dc && !(get(LOCAL_STATUS)&255));
    uc_context *caller;
    check(uc_context_alloc(cpu,&caller));
    check(uc_context_save(cpu,caller));
    if (fault==SAVED_ROUTE) {
        REQUIRE(!provider_call(provider->offer,LEASE,0,0) && !released && !published);
    } else check_offer();
    /* Temporary guest call-site substitution. The actual four arguments
     * reach the packaged A/B trampoline. No hidden fifth argument. */
    REQUIRE(get(JPEG_CALL)==0xebfe7b88);
    check(uc_context_restore(cpu,caller));
    check(uc_context_free(caller));
    put(JPEG_CALL,HDR_CALL);
    REQUIRE(!get(STACK));
    stack_mark();
    check(uc_ctl_flush_tb(cpu));
}

static void check_offer(void) {
    REQUIRE(!provider_call(provider->offer,0,0,0));
    const unsigned fields[]={LEASE+24,LEASE+28,LEASE+32,JOB+0x41a8,JOB+0x41b4,JOB+0x41c8};
    for (unsigned i=0; i<sizeof fields/sizeof *fields; ++i) {
        unsigned before=get(fields[i]);
        put(fields[i],before^1);
        REQUIRE(!provider_call(provider->offer,LEASE,0,0));
        put(fields[i],before);
    }
    put(LEASE+84,LEASE);
    REQUIRE(!provider_call(provider->offer,LEASE,0,0));
    put(LEASE+84,LOCAL_STATUS);
    REQUIRE(provider_call(provider->offer,LEASE,0,0)==1);
    REQUIRE(!provider_call(provider->offer,LEASE,0,0));
    REQUIRE(!provider_call(provider->cancel,LEASE+8,0,0));
    REQUIRE(!provider_call(provider->acquire,JOB+4,MEDIA,LOCAL_STATUS));
    REQUIRE(!provider_call(provider->acquire,JOB,MEDIA+4,LOCAL_STATUS));
    REQUIRE(!provider_call(provider->acquire,JOB,MEDIA,LOCAL_STATUS+1));
    REQUIRE(!released && !published);
    if (fault==CANCEL_OFFER) {
        REQUIRE(provider_call(provider->cancel,LEASE,0,0)==1);
        REQUIRE(released==1 && !provider_call(provider->cancel,LEASE,0,0));
    }
}

static void after_save(unsigned result) {
    stack_extent(&writer_stack);
    REQUIRE(!get(STACK));
    check(uc_emu_start(cpu,JPEG_CALL+4,PARENT+12,0,20000));
    REQUIRE(reg(UC_ARM_REG_PC)==PARENT+12 && reg(UC_ARM_REG_SP)==STACK+32);
    REQUIRE(reg(UC_ARM_REG_R0)==result);
    REQUIRE(released==leased && !provider_call(provider->acquire,JOB,MEDIA,LOCAL_STATUS));
    REQUIRE(!provider_call(provider->cancel,LEASE,0,0));
    put(JPEG_CALL,0xebfe7b88);
    check(uc_ctl_flush_tb(cpu));
    check(uc_mem_protect(cpu,BAYER,bayer_span(),UC_PROT_ALL));
}
#endif

static void bayer_lease(const ProUhdrMap *map, enum fault issue) {
    const u32 n=pair.cells;
    writer_fields[11]=issue==BOTH_INPUTS ? MAP : 0;
    writer_fields[20]=BAYER;
    check(uc_mem_write(cpu,BAYER,pair.desc,sizeof pair.desc));
    check(uc_mem_write(cpu,FIT,&pair.fit,sizeof pair.fit));
    put(BAYER+68,pair.desc[0]);
    put(BAYER+72,pair.white);
    put(BAYER+76,GRID); put(BAYER+80,n*2);
    put(BAYER+84,GRAY); put(BAYER+88,n);
    put(BAYER+92,GAIN); put(BAYER+96,map->length);
    /* No precomputed map is handed to the guest. Leave canaries around
     * the exact-size buffers and invalidate the output from the last job. */
    put(GRID,0xffffffff); put(GRID+n*2,0x8811cc44);
    put(GRAY,0xffffffff); put(GRAY+n,0x8811cc44);
    put(GAIN,0); put(GAIN+map->length,0x8811cc44);
    switch (issue) {
    case RAW_ID: put(BAYER,pair.desc[0]+1); break;
    case FIT_RENDER: put(FIT+4,pair.fit.frame.render_id+1); break;
    case STALE_BLACK: put(BAYER+68,pair.desc[0]+1); break;
    case WHITE_MISSING: put(BAYER+72,0); break;
    case WHITE_OVERFLOW: put(BAYER+72,65536); break;
    case RAW_TRUNCATED: put(BAYER+8,pair.desc[2]-1); break;
    case RAW_PHASE: put(BAYER+28,2); break;
    case FIT_OUTSIDE: put(FIT+16,0x100); break;
    case GRID_SHORT: put(BAYER+80,n*2-1); break;
    case GRAY_SHORT: put(BAYER+88,n-1); break;
    case GAIN_SHORT: put(BAYER+96,map->length-1); break;
    case GRID_BASE_ALIAS: put(BAYER+76,cpu_image+spacing); break;
    case GRID_RAW_ALIAS: put(BAYER+76,PLANE+2); break;
    case GRAY_GRID_ALIAS: put(BAYER+84,GRID+1); break;
    case GAIN_JOB_ALIAS: put(BAYER+92,JOB+0x41a8); break;
    case RAW_RESULT_ALIAS: writer_fields[16]=PLANE+2; break;
    default: break;
    }
}

static void transaction(const ProUhdrMap *map, enum fault issue, unsigned k,
                        unsigned r, unsigned errors, unsigned no_name) {
    fault=issue;
    use_output=!k && issue==NORMAL;
    file_id=!use_output;
    memset(received,0,sizeof received);
    u32 *w=writer_fields;
    memset(w,0,sizeof writer_fields);
    w[0]=JOB; w[1]=0x10000;
    w[2]=MEDIA; w[3]=8;
    w[4]=CONTROL; w[5]=64;
    memcpy(w+6,&map->frame,sizeof map->frame);
    w[9]=cpu_image+spacing; w[10]=prepared[1].bytes.length;
    w[11]=MAP;
    w[12]=SOURCE+spacing; w[13]=1;
    w[14]=SOURCE; w[15]=7;
    w[16]=cpu_image; w[17]=prepared[0].bytes.length;
    w[18]=PUBLISH; w[19]=RELEASE;
    u32 *m=w+(MAP-LEASE)/4;
    _Static_assert(sizeof(ProUhdrFrame)==12 && sizeof(UltraHdrGainMapMeta)==36,
                   "ARM map layout");
    if (pair.active) bayer_lease(map,issue);
    else {
        memcpy(m,&map->frame,sizeof map->frame);
        memcpy(m+3,&map->meta,sizeof map->meta);
        m[12]=GAIN; m[13]=map->length;
    }
    switch (issue) {
    case WRONG_CAPTURE: w[6]++; break;
    case WRONG_RENDER: w[7]++; break;
    case WRONG_GEOMETRY: w[8]++; break;
    case WRONG_JOB: w[0]++; break;
    case WRONG_SOURCE: w[13]++; break;
    case WRONG_CPU: w[9]++; break;
    case WRONG_SIZE: w[10]--; break;
    case ALIAS_SOURCE: w[14]=w[12]; w[15]=w[13]; break;
    case ALIAS_BASE: w[16]=w[9]+1; break;
    case ALIAS_JOB: w[16]=JOB+0x41a8; break;
    case ALIAS_STATUS: w[16]=ERROR_BYTE; break;
    case ALIAS_MAP: w[16]=GAIN; break;
    case SHORT_JOB: w[1]=0x41a8; break;
    case SHORT_OUTPUT: w[17]--; break;
    case BAD_CONTROL: w[4]++; break;
    case NO_PUBLISH: w[18]=0; break;
    default: break;
    }
    byte(cpu_image,0);
    byte(cpu_image+prepared[0].bytes.length,0x5a);
    run(k,r,1,errors,0,no_name);
    if (pair.active) {
        REQUIRE(get(GRID+2*pair.cells)==0x8811cc44 && get(GRAY+pair.cells)==0x8811cc44);
        REQUIRE(get(GAIN+map->length)==0x8811cc44);
        if (published) {
            match_bytes(GRID,&(ProUhdrFragment){(const u8 *)pair.linear,2*pair.cells});
            match_bytes(GRAY,&(ProUhdrFragment){pair.gray,pair.cells});
            match_bytes(GAIN,&(ProUhdrFragment){map->jpeg,map->length});
        }
    }
    REQUIRE((get(cpu_image+prepared[0].bytes.length)&255)==0x5a);
    if (!published) REQUIRE((get(cpu_image)&255)==0);
    for (unsigned i=0;i<2;++i) {
        unsigned expected=!no_name && strchr(slots,'A'+i) ? prepared[file_id].bytes.length : 0;
        REQUIRE(received[file_id][i].length==expected);
        if (expected && !large)
            REQUIRE(!memcmp(received[file_id][i].bytes,prepared[file_id].bytes.data,expected));
    }
    transactions++;
}

static ProUhdrFrame load_pair(char **args, unsigned w, unsigned h, u16 *linear, u8 *gray) {
    FILE *f=fopen(args[0],"rb");
    u32 desc[8];
    ProUhdrRegistration fit;
    _Static_assert(sizeof fit==36,"ARM registration layout");
    REQUIRE(f && fread(desc,1,sizeof desc,f)==sizeof desc);
    REQUIRE(fread(&fit,1,sizeof fit,f)==sizeof fit && fread(&pair.white,4,1,f)==1);
    REQUIRE(fit.frame.width==w && fit.frame.height==h && !((w|h)&7));
    REQUIRE(desc[0]==fit.frame.capture_id && desc[1]==0 && desc[2] && desc[2]<=0x10000000);
    REQUIRE(pair.white && pair.white<=65535);
    pair.active=1;
    pair.cells=(w/8)*(h/8);
    pair.linear=linear;
    pair.gray=gray;
    check(uc_mem_map(cpu,BAYER,PLANE-BAYER+((desc[2]+4095u)&~4095u),UC_PROT_ALL));
    desc[1]=PLANE;
    memcpy(pair.desc,desc,sizeof desc);
    pair.fit=fit;
    u8 block[65536];
    for (u32 i=0;i<desc[2];i+=sizeof block) {
        u32 n=desc[2]-i;
        if (n>sizeof block) n=sizeof block;
        REQUIRE(fread(block,1,n,f)==n);
        check(uc_mem_write(cpu,PLANE+i,block,n));
    }
    REQUIRE(fread(linear,2,pair.cells,f)==pair.cells && fgetc(f)==EOF);
    fclose(f);
    return fit.frame;
}

/* Exercise the production Bayer path even without local photos. The two
 * black-level sets and both CFA phases should yield the same linear image. */
static void synthetic_bayer(const ProUhdrMap *map, const u16 *linear, const u8 *gray,
                            unsigned phase) {
    enum { PITCH=40, H=24, W=32 };
    const u16 levels[2][4]={{4112,4113,4108,4107},{3945,3945,3947,3943}};
    u16 pixels[PITCH*H];
    memset(pixels,0xff,sizeof pixels);
    for (unsigned y=0;y<H;y++) for (unsigned x=0;x<W;x++) {
        if (((x+y)&1)==phase)
            pixels[y*PITCH+x]=levels[phase][2*(y%2)+x%2]+linear[y/8*(W/8)+x/8];
    }
    pair.desc[0]=map->frame.capture_id;
    pair.desc[1]=PLANE;
    pair.desc[2]=2*((H-1)*PITCH+W);
    pair.desc[3]=PITCH*2;
    pair.desc[4]=(H<<16)|W;
    memcpy(pair.desc+5,levels[phase],8);
    pair.desc[7]=phase;
    pair.fit=(ProUhdrRegistration){.frame=map->frame};
    pair.cells=W*H/64;
    pair.white=4096;
    pair.linear=linear;
    pair.gray=gray;
    pair.active=1;
    check(uc_mem_write(cpu,PLANE,pixels,sizeof pixels));
    transaction(map,NORMAL,0,2,0,0);
#ifdef HDR_CALL
    handoff=1;
    transaction(map,NORMAL,0,2,0,0);
    if (phase) {
        transaction(map,NORMAL,0,2,2,0);
        transaction(map,NORMAL,0,2,0,1);
        transaction(map,PUBLISH_ERROR,0,2,0,0);
        transaction(map,CHANGED_DURING_PUBLISH,0,2,0,0);
        transaction(map,CANCEL_OFFER,0,2,0,0);
#ifdef HDR_RECEIPT
        transaction(map,SAVED_ROUTE,0,1,0,0);
        printf("Post-save flags declined, alias copied, single original JPEG matched on B\n");
#endif
    }
    handoff=0;
#endif
    if (phase) {
        transaction(map,NORMAL,0,2,2,0);
        transaction(map,NORMAL,0,2,0,1);
        transaction(map,PUBLISH_ERROR,0,2,0,0);
        for (enum fault f=LAST_FAULT;f<LAST_BAYER_FAULT;f++)
            transaction(map,f,0,2,0,0);
    }
    u16 after[PITCH*H];
    check(uc_mem_read(cpu,PLANE,after,sizeof after));
    REQUIRE(!memcmp(pixels,after,sizeof pixels));
    pair.active=0;
}

static unsigned load_slot(char **slot) {
    FILE *image=fopen(slot[0],"rb");
    unsigned char *buf=malloc(0x80000);
    REQUIRE(image && buf);
    size_t n=fread(buf,1,0x80000,image);
    REQUIRE(n && feof(image));
    fclose(image);
    unsigned start=(unsigned)strtoul(slot[1],0,0);
    check(uc_mem_write(cpu,start,buf,n));
    char path[4096];
    unsigned room=room_image(slot[0],start,path,sizeof path);
    if (room) {
        image=fopen(path,"rb");
        REQUIRE(image);
        n=fread(buf,1,0x40000,image);
        REQUIRE(n && fgetc(image)==EOF);
        fclose(image);
        check(uc_mem_write(cpu,room,buf,n));
    }
    free(buf);
    unsigned table=start==0xe80000 ? 0x899000 : 0x899400;
    put(0x898ff8,table);
    return table;
}

static void replay(char **slot, const ProUhdrMap *map, const ProStillFile files[2]) {
    unsigned table=load_slot(slot);
#ifdef HDR_CALL
    provider=handoff_slots+(table==0x899400);
    producer_stack=writer_stack=0;
#endif
    REQUIRE(get(table+stock_index*4)==strtoul(slot[2],0,0));
    REQUIRE(get(table+job_index*4)==strtoul(slot[3],0,0));
    stock_entry=0x898000+8*stock_index;
    adapter=0x898000+8*job_index;
    REQUIRE(map->length<STACK-GAIN && files[0].bytes.length+4<spacing);
    if (!pair.active) check(uc_mem_write(cpu,GAIN,map->jpeg,map->length));
    check(uc_mem_write(cpu,cpu_image+spacing,files[1].bytes.data,files[1].bytes.length));
    prepared=files;
    transactions=0;
    transaction(map,NORMAL,0,2,0,0);
    if (!large) {
        for (unsigned r=0; r<4; ++r) if (r!=2) transaction(map,NORMAL,0,r,0,0);
        for (unsigned e=1; e<=3; ++e) transaction(map,NORMAL,0,2,e,0);
        transaction(map,NORMAL,0,2,0,1);
        transaction(map,NORMAL,1,2,0,0);
        transaction(map,NORMAL,2,2,0,0);
        for (enum fault f=UNBOUND; f<LAST_FAULT; ++f) {
            /* Stop malformed jobs at naming, before an invalid append. */
            unsigned stop=f==BAD_MEDIA || (f>=NEXT_LO && f<=SPECIAL_JOB);
            transaction(map,f,0,2,0,stop);
        }
        synthetic_bayer(map,pair.linear,pair.gray,0);
        synthetic_bayer(map,pair.linear,pair.gray,1);
    } else if (pair.active) {
        printf("ARM slot %c dispatch %u registered Bayer %u cells, reference %u DN, %u boosted, "
               "%u byte gain JPEG matched\n",table==0x899000 ? 'A' : 'B',
               job_index,pair.cells,pair.white,map->meta.hdr_pixel_count,map->length);
#ifdef HDR_PAIR_HANDOFF
        handoff=1;
        transaction(map,NORMAL,0,2,0,0);
        handoff=0;
#endif
    }
#ifdef HDR_CALL
    if (producer_stack)
        printf("ARM %c upstream gain producer, RAW and scratch pages inaccessible at dispatch %u, "
               "stack bytes touched producer %u writer %u\n",table==0x899000 ? 'A' : 'B',
               stock_index,producer_stack,writer_stack);
#endif
    printf("ARM JPEG writer slot %c %u jobs, %ux%u %s SDR %u bytes, %s gain map, both drivers matched %u bytes, descriptors restored\n",
           table==0x899000 ? 'A' : 'B',transactions,map->frame.width,map->frame.height,
           large ? "supplied" : "synthetic",files[1].bytes.length,
           pair.active ? "registered Bayer" : "synthetic",files[0].bytes.length);
    prepared=NULL;
    adapter=0;
}

static unsigned be16(const u8 *s) { return 256u*s[0]+s[1]; }

static void arm_exports(char **slots_in, const char *path, char **pair_args) {
    u8 *sdr;
    unsigned width=32, height=24, size;
    large=path!=NULL;
    if (large) {
        FILE *f=fopen(path,"rb");
        REQUIRE(f && !fseek(f,0,SEEK_END));
        long length=ftell(f);
        REQUIRE(length>4 && length<0x4000000);
        size=(unsigned)length;
        rewind(f);
        sdr=malloc(size);
        REQUIRE(sdr && fread(sdr,1,size,f)==size);
        fclose(f);
        unsigned off=2;
        while (off+11<size && sdr[off]==255 && sdr[off+1]!=0xc0) {
            REQUIRE(sdr[off+1]!=0xda);
            off+=be16(sdr+off+2)+2;
        }
        REQUIRE(off+11<size && sdr[off]==255 && sdr[off+1]==0xc0);
        height=be16(sdr+off+5); width=be16(sdr+off+7);
        REQUIRE(width && width<=11648 && height && height<=8736);
        cpu_image=0x6000000;
        spacing=0x4000000;
        check(uc_mem_map(cpu,cpu_image,2*spacing,UC_PROT_ALL));
    } else {
        /* A stock-shaped rating packet exercises the XMP merge without
         * requiring an original photo in the test suite. */
        static const char packet[]="http://ns.adobe.com/xap/1.0/\0"
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
            "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\">"
            "<xmp:Rating>3</xmp:Rating></rdf:Description></rdf:RDF></x:xmpmeta>";
        u8 raster[32*24];
        for (unsigned i=0; i<sizeof raster; ++i) raster[i]=(i%32)*8;
        sdr=malloc(CAPACITY);
        REQUIRE(sdr);
        size=gfx_ultrahdr_encode_gray_jpeg(raster,width,height,sdr,CAPACITY);
        unsigned len=sizeof packet+1;
        REQUIRE(size && size+len+2<CAPACITY);
        memmove(sdr+4+len,sdr+2,size-2);
        sdr[2]=255; sdr[3]=225; sdr[4]=len>>8; sdr[5]=len;
        memcpy(sdr+6,packet,len-2);
        size+=len+2;
    }
    unsigned gw=(width+7)/8, gh=(height+7)/8, count=gw*gh;
    u16 *linear=malloc(2*count);
    u8 *gray=malloc(count), *gain=malloc(2*count+2048), *out=malloc(spacing);
    REQUIRE(linear && gray && gain && out);
    ProUhdrSource src={{5,11,width,height},linear,2*count,2*gw,4096,8};
    if (pair_args) {
        src.frame=load_pair(pair_args,width,height,linear,gray);
        src.diffuse_white=pair.white;
    } else {
        for (unsigned i=0; i<count; ++i) linear[i]=4096u << ((4*(i%gw))/gw);
        if (!large) {
            check(uc_mem_map(cpu,BAYER,PLANE-BAYER+4096,UC_PROT_ALL));
            pair.linear=linear;
            pair.gray=gray;
        }
    }
    ProUhdrMap map;
    REQUIRE(gfx_pro_uhdr_prepare(&src,gray,count,gain,2*count+2048,&map));
    ProStillInput in={.frame=src.frame,.sdr={sdr,size},.map=&map};
    ProStillFile files[2];
    REQUIRE(pro_still_export(&in,PRO_RAWCONV_EXPORT_ULTRAHDR,1,out,spacing,files)==2);
    replay(slots_in,&map,files);
    replay(slots_in+4,&map,files);
    if (!large) check(uc_mem_unmap(cpu,BAYER,PLANE-BAYER+4096));
    if (pair_args) {
        /* Both ARM outputs were byte-compared above. Pass only codes and
         * gain data to the independent decoder in the private test directory. */
        FILE *dump=fopen(pair_args[1],"wbx");
        REQUIRE(dump && fwrite(gray,1,count,dump)==count);
        REQUIRE(fwrite(map.jpeg,1,map.length,dump)==map.length && !fclose(dump));
    }
    free(out); free(gain); free(gray); free(linear); free(sdr);
}

/* In the same stock RAM image, exercise just the filename formatter and
 * object classification block. Stop before any transport services. */
static void stock_suffixes(void) {
    static const struct { const char *suffix; u32 format; } cases[]={
        {"JPG",0x3801},{"HIF",0x3812},{"HEIC",0}
    };
    enum { NAME=0x3b6c7a8, FORMAT=NAME+28 };
    for (unsigned i=0; i<sizeof cases/sizeof cases[0]; ++i) {
        char name[28]={0}, decoded[17]={0};
        snprintf(name,sizeof name,"DSCF0001.%s",cases[i].suffix);
        check(uc_mem_write(cpu,NAME,name,sizeof name));
        put(FORMAT,0xffffffff);
        set(UC_ARM_REG_SP,STACK);
        set(UC_ARM_REG_R4,NAME);
        unsigned stop=cases[i].format ? 0x43b4ffc : 0x43b506c;
        check(uc_emu_start(cpu,0x43b4f98,stop,0,10000));
        REQUIRE(reg(UC_ARM_REG_PC)==stop && get(FORMAT)==cases[i].format);
        set(UC_ARM_REG_R0,NAME);
        set(UC_ARM_REG_R1,MEDIA);
        set(UC_ARM_REG_LR,END);
        check(uc_emu_start(cpu,0x43a7900,END,0,10000));
        unsigned count=get(MEDIA)&255;
        REQUIRE(reg(UC_ARM_REG_PC)==END && reg(UC_ARM_REG_SP)==STACK);
        REQUIRE(count && count<=16 && reg(UC_ARM_REG_R0)==1+2*count);
        for (unsigned j=0; j<count; ++j) decoded[j]=get(MEDIA+1+2*j)&255;
        printf("Stock 2.13 suffix %s format 0x%04x name %s\n",name,get(FORMAT),decoded);
        REQUIRE(!strcmp(decoded,name));
    }
}

enum { PROFILE_CALL=0x229cf8c, PROFILE_STOP=0x42f0590, PROFILE_JOB=0x2a1d5d8,
       PROFILE_W=11648, PROFILE_H=7768, PROFILE_PRIMARY=0x3adff0c, PROFILE_SECONDARY=0x3adf3ec };

static unsigned profile_key(unsigned w, unsigned h, unsigned cls) {
    set(UC_ARM_REG_SP,STACK);
    set(UC_ARM_REG_LR,END);
    set(UC_ARM_REG_R0,w);
    set(UC_ARM_REG_R1,h);
    set(UC_ARM_REG_R2,cls);
    check(uc_emu_start(cpu,0x42f49f4,END,0,2000));
    REQUIRE(reg(UC_ARM_REG_PC)==END && reg(UC_ARM_REG_SP)==STACK);
    return reg(UC_ARM_REG_R0);
}

/* Replay the real class selection, profile lookup and descriptor consumer.
 * Model the state immediately after initialization, avoiding the EEPROM path. */
static void profile_start(unsigned q) {
    enum { YC=MEDIA+0x400, FP=STACK+0x100 };
    /* Both the call and its continuation are separate Unicorn stop sites. */
    check(uc_ctl_remove_cache(cpu,PROFILE_CALL,PROFILE_CALL+8));
    const unsigned seeds[]={31,80,200};
    /* The two additional quality rows use modelled nonzero byte budgets. */
    put(PROFILE_PRIMARY+20*q,seeds[q]);
    put(PROFILE_PRIMARY+20*q+4,0x3a3eeb3+q);
    put(PROFILE_PRIMARY+20*q+8,0xa00);
    put(PROFILE_PRIMARY+20*q+12,0);
    put(PROFILE_PRIMARY+20*q+16,0x33c6266+q);
    put(CPU_IMAGE+0x138,0);
    put(MEDIA,0);
    put(YC+0x1c,23616);
    put(YC+0x20,2*PROFILE_W);
    put(YC+0x24,PROFILE_H);
    set(UC_ARM_REG_SP,STACK);
    set(UC_ARM_REG_R11,FP);
    set(UC_ARM_REG_R4,YC);
    set(UC_ARM_REG_R6,JOB);
    set(UC_ARM_REG_R7,CPU_IMAGE);
    set(UC_ARM_REG_R10,PROFILE_W);
    put(FP-0x38,MEDIA);
    put(FP-0x44,q);
    put(FP-0x48,PROFILE_H);
    put(FP-0x54,1);
    put(FP-0x58,0);
    byte(0x3adf13d,1);
    check(uc_emu_start(cpu,0x229ce90,PROFILE_CALL,0,500));
    REQUIRE(reg(UC_ARM_REG_PC)==PROFILE_CALL && reg(UC_ARM_REG_SP)==STACK);
    REQUIRE(reg(UC_ARM_REG_R0)==1 && reg(UC_ARM_REG_R1)==PROFILE_W &&
            reg(UC_ARM_REG_R2)==PROFILE_H && reg(UC_ARM_REG_R3)==1 && get(STACK)==q);
}

static void profile_lookup(void) {
    check(uc_emu_start(cpu,PROFILE_CALL,PROFILE_CALL+4,0,10000));
    if (reg(UC_ARM_REG_PC)!=PROFILE_CALL+4 || reg(UC_ARM_REG_R0))
        fprintf(stderr, "lookup returned pc=%x r0=%x q=%u\n",reg(UC_ARM_REG_PC),reg(UC_ARM_REG_R0),get(STACK));
    REQUIRE(reg(UC_ARM_REG_PC)==PROFILE_CALL+4 && !reg(UC_ARM_REG_R0));
    REQUIRE(reg(UC_ARM_REG_SP)==STACK && get(get(STACK+16))==0x42f648c);
}

static void profile_finish(unsigned primary, unsigned secondary) {
    check(uc_emu_start(cpu,PROFILE_CALL+4,PROFILE_STOP,0,10000));
    REQUIRE(reg(UC_ARM_REG_PC)==PROFILE_STOP);
    REQUIRE(get(PROFILE_JOB+0x50)==primary && get(PROFILE_JOB+0x54)==secondary);
    REQUIRE(get(CPU_IMAGE+0x60)==primary && get(CPU_IMAGE+0x64)==secondary);
    REQUIRE(get(CPU_IMAGE+0xfc)==PROFILE_W && get(CPU_IMAGE+0x100)==PROFILE_H);
    /* Resume at the separate stock RC callback. Stop after the first
     * iteration copies the selected seed, before quantization hardware. */
    put(CONTROL+0x14,CONTROL+0x40);
    put(CONTROL+0x60,CPU_IMAGE+0x50);
    set(UC_ARM_REG_SP,STACK);
    set(UC_ARM_REG_R0,CONTROL);
    check(uc_emu_start(cpu,0x42f37f8,0x42f37c4,0,10000));
    REQUIRE(reg(UC_ARM_REG_PC)==0x42f37c4 && get(CPU_IMAGE+0x78)==get(primary));
    unsigned cap=get(primary+16);
    cap=(cap+(cap>>2)+7)&~7u;
    REQUIRE(get(CPU_IMAGE+0x138)==cap && get(primary+4)==cap*9u/10u);
    REQUIRE(get(CPU_IMAGE+0x13c)==get(primary+4));
    REQUIRE(get(secondary)==get(primary+4)*95ull/100u);
}

static void stock_profiles(void) {
    unsigned thumbnails=0;
    for (unsigned i=0; i<42; ++i) {
        unsigned row=0x42f6490+6*i;
        if ((get(row+4)&255) || !(get(row)&65535)) continue;
        REQUIRE((get(row)&65535)==160 && get(row)>>16==120);
        thumbnails++;
    }
    REQUIRE(thumbnails==1 && profile_key(160,120,0)==1);
    REQUIRE(!profile_key(PROFILE_W,PROFILE_H,0) && profile_key(PROFILE_W,PROFILE_H,1)==5);
    REQUIRE(profile_key(PROFILE_W,8736,1)==2);
    put(MEDIA+0x20,320);
    put(MEDIA+0x24,120);
    set(UC_ARM_REG_SP,STACK);
    set(UC_ARM_REG_R0,JOB);
    set(UC_ARM_REG_R1,2);
    set(UC_ARM_REG_R2,MEDIA);
    set(UC_ARM_REG_R3,CONTROL);
    check(uc_emu_start(cpu,0x233c470,0x233c4e0,0,100));
    REQUIRE(reg(UC_ARM_REG_PC)==0x233c4e0 && reg(UC_ARM_REG_R0)==0 && reg(UC_ARM_REG_R3)==0);
    REQUIRE(reg(UC_ARM_REG_R1)==160 && reg(UC_ARM_REG_R2)==120);
    for (unsigned q=0; q<3; ++q) {
        profile_start(q);
        profile_lookup();
        profile_finish(PROFILE_PRIMARY+20*q,PROFILE_SECONDARY+12*q);
    }
    puts("Stock 2.13 JPEG class 0 thumbnail only, class 1 11648x7768 key 5, three profiles consumed");
}

#ifdef PROFILE_BRANCH
/* Use the packed branch through the permanent A/B stubs. Re-enter stock RC
 * with each returned pointer, including consecutive shots across ring wrap. */
static void linked_profiles(char **slots) {
    enum { CAP=0x233c7dc, MENU=ADDR_g_pro_menu_state+offsetof(ProNativeMenuState,values)+PRO_MENU_PRO_JPEG_HDR,
           CALLS=ADDR_g_fmt_telem+offsetof(ProFmtTelemetry,jpeg_param_calls) };
    REQUIRE(get(PROFILE_CALL)==0xeb02146d && get(CAP)==0xe1a03083);
    put(PROFILE_CALL,PROFILE_BRANCH);
    put(CAP,CAP_BRANCH);
    put(ADDR_g_pro_menu_state,PRO_MENU_STATE_MAGIC);
    byte(ADDR_g_fmt_manual_cfg,0);
    for (unsigned slot=0; slot<2; ++slot) {
        load_slot(slots+4*slot);
        const unsigned modes[]={0,1,2,1,2,3,4,5,0};
        unsigned calls0=get(CALLS), applied0=get(CALLS+4);
        unsigned q98=get(CALLS+8), q99=get(CALLS+12), last=0;
        for (unsigned i=0; i<sizeof modes/sizeof modes[0]; ++i) {
            unsigned mode=modes[i];
            byte(MENU,mode);
            for (unsigned q=0; q<3; ++q) {
                profile_start(q);
                unsigned original=PROFILE_PRIMARY+20*q, secondary=PROFILE_SECONDARY+12*q;
                unsigned before[5];
                check(uc_mem_read(cpu,original,before,sizeof before));
                profile_lookup();
                unsigned selected=get(get(STACK+8));
                REQUIRE(get(get(STACK+12))==secondary);
                if (before[0]>(mode==1 ? 41u : mode==2 ? 20u : ~0u)) {
                    REQUIRE(selected>=ADDR_g_fmt_jpeg_cow && selected<ADDR_g_fmt_jpeg_cow+8*20);
                    REQUIRE(!((selected-ADDR_g_fmt_jpeg_cow)%20) && selected!=last);
                    REQUIRE(get(selected)==(mode==1 ? 41u : 20u));
                    last=selected;
                } else REQUIRE(selected==original);
                for (unsigned j=1; j<5; ++j) REQUIRE(get(selected+4*j)==before[j]);
                profile_finish(selected,secondary);
                if (selected!=original)
                    for (unsigned j=0; j<5; ++j) REQUIRE(get(original+4*j)==before[j]);
            }
        }
        const unsigned other[][5]={
            {0,160,120,0,1}, {1,640,480,1,23}, {1,320,240,2,30},
            {1,4000,3000,3,32}, {1,4000,3000,1,4}, {3,11648,7768,1,5}
        };
        byte(MENU,2);
        for (unsigned i=0; i<sizeof other/sizeof other[0]; ++i) {
            const unsigned *x=other[i];
            unsigned p=(x[0]==3 ? 0x3ae0ac0 : 0x3adfd7c)+80*x[4];
            profile_start(0);
            put(p,31); put(p+16,123456);
            set(UC_ARM_REG_R0,x[0]); set(UC_ARM_REG_R1,x[1]);
            set(UC_ARM_REG_R2,x[2]); set(UC_ARM_REG_R3,x[3]);
            profile_lookup();
            REQUIRE(get(get(STACK+8))==p && get(get(STACK+12))==0x3adf2fc+48*x[4]);
        }
        REQUIRE(get(CALLS)-calls0==33 && get(CALLS+4)-applied0==10);
        /* Two passes each. Q98 leaves SUPER FINE alone, Q99 changes all three. */
        REQUIRE(get(CALLS+8)-q98==4 && get(CALLS+12)-q99==6);
        /* The separate thumbnail instruction must still double r3 exactly. */
        set(UC_ARM_REG_SP,STACK);
        set(UC_ARM_REG_R2,last);
        set(UC_ARM_REG_R3,0x33c6266);
        check(uc_emu_start(cpu,CAP,CAP+4,0,2000));
        REQUIRE(reg(UC_ARM_REG_PC)==CAP+4 && reg(UC_ARM_REG_SP)==STACK);
        REQUIRE(reg(UC_ARM_REG_R3)==2*0x33c6266 && reg(UC_ARM_REG_R2)==last);
        printf("ARM JPEG profile slot %c 33 lookups, 10 private seeds, stock budgets and restores verified\n",'A'+slot);
    }
    byte(MENU,0);
}
#endif

static void load_fixed(const char *path, u32 address, size_t size) {
    u8 page[4096];
    FILE *f=fopen(path,"rb");
    REQUIRE(f && size<=sizeof page && fread(page,1,size,f)==size && fgetc(f)==EOF);
    fclose(f);
    check(uc_mem_write(cpu,address,page,size));
}

int main(int argc, char **argv) {
    REQUIRE(argc == 2 || argc == 14 || argc == 15 || argc == 17 || argc == 18);
    setbuf(stdout, NULL);
    FILE *f = fopen(argv[1], "rb");
    void *ram = malloc(RAM_SIZE);
    REQUIRE(ram && f && fread(ram, 1, RAM_SIZE, f) == RAM_SIZE && fgetc(f) == EOF);
    fclose(f);
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    set(UC_ARM_REG_C1_C0_2,0xf00000);
    set(UC_ARM_REG_FPEXC,0x40000000);
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
    check(uc_mem_write(cpu, 0, ram, RAM_SIZE));
    free(ram);
    stock_suffixes();
    stock_profiles();
    if (argc>=14) {
        load_fixed(argv[2],0x898000,4096);
        load_fixed(argv[3],0x899000,3072);
#ifdef PROFILE_BRANCH
        linked_profiles(argv+6);
#endif
    }
    for (unsigned i = 0; i < 2; i++) {
        put(0x19d6f9c + 4*i, i);
        unsigned table = DRIVER + 0x100*i;
        put(0x19d7270 + 4*i, table);
        put(table+0xd0, FIRST+4*i);
        put(table+0xd4, APPEND+4*i);
    }
    uc_hook hook;
    check(uc_hook_add(cpu, &hook, UC_HOOK_CODE, trace, NULL, 0x1000000, END+0x20000));
    for (unsigned k = 0; k < 3; k++)
        for (unsigned r = 0; r < 4; r++) run(k, r, 2, 0, 0, 0);
    run(0, 2, 1, 0, 0, 0);
    run(0, 2, 16, 0, 0, 0);
    for (unsigned e = 1; e < 4; e++) run(0, 2, 2, e, 0, 0);
    run(0, 2, 1, 0, 1, 0);
    run(1, 0, 1, 0, 1, 0);
    run(2, 0, 1, 0, 1, 0);
    run(0, 2, 1, 0, 0, 1);
    mirror_exports();
    if (argc>=14) {
        stock_index=(unsigned)strtoul(argv[4],0,0);
        job_index=(unsigned)strtoul(argv[5],0,0);
        REQUIRE(stock_index<240 && job_index<240 && stock_index!=job_index);
        arm_exports(argv+6,NULL,NULL);
        if (argc==18) desktop_hdr=argv[17];
        if (argc>=15) arm_exports(argv+6,argv[14],argc>=17 ? argv+15 : NULL);
        if (desktop_hdr) {
#ifdef HDR_PAIR_HANDOFF
            REQUIRE(compared_submissions==8);
            puts("Desktop HDR matched eight simulated submissions, direct and four-argument handoff on both ARM slots and drives.");
#else
            REQUIRE(compared_submissions==4);
            puts("Desktop HDR matched all four simulated driver submissions on ARM slots A and B.");
#endif
        }
    }
    check(uc_close(cpu));
    return 0;
}

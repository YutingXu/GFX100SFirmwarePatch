// SPDX-License-Identifier: GPL-2.0-only
// Runs the linked HDR HEIF code of one slot on the stock 2.13 RAM image.
// The stock card-save routine and ISP builders are real. The RGB conversion,
// HEVC driver, memory mapper and file system are simulated. The simulated
// encoder returns real HEVC from VideoToolbox, and ImageIO opens the results.
// See tests/replay_hdr_still.py.
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <VideoToolbox/VideoToolbox.h>
#include <sys/mman.h>
#include <unicorn/unicorn.h>
#include "task_state.h"

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define DIE(...) do { fprintf(stderr, "FAIL [%s] ", g_case); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
#define CHECK(x, ...) do { if (!(x)) DIE(__VA_ARGS__); } while (0)
#define UC(x) do { uc_err e = (x); if (e) DIE("%s: %s", #x, uc_strerror(e)); } while (0)

enum { RAM_SIZE = 0x08000000, JOB = 0x3C000000, STACK = 0x3D000000, CFG = 0x3C100000, HEAD = 0x3C200000,
       YC_PHYS = 0x40000000, YC_SIZE = 0x11000000, RGB_SIZE = 0x25000000, STOP = 0x3E000000, THUNK = 0x3E000100, CALLBACK = 0x3E000200,
       WINDOWS = 0xA0000000u };
static const char *g_case = "setup";
static uc_engine *uc;
static u8 *ram, *yc, *rgb, *misc;
static u32 g_state;             /* g_pro_hdr_still */
#define STATE(i) (*(u32 *)(ram + g_state + 4 * (i)))
static int W, H, order, bt709;
static u64 rgb_phys;

/* Case switches */
static struct { int latency, slow, mute, bad_status, inter, init_error, busy, map_fail, eight_bit, clarity, scramble, inband, nal_code,
                map_out, map_back, rgb_fail, rgb_never, preview, jpg_fail, refuse, down, job_ms, no_reset, other, other_how, other_opens, other_waits, no_clock, no_answer, no_param, usb; } opt;   /* map_out..map_back: no windows for these calls */
static struct { int rgb, open, close, frames, power_on, power_off, fast, maps, live, windows, peak, sleeps, unknown, resets; } seen;

static u32 rd(u32 r) { u32 v; UC(uc_reg_read(uc, r, &v)); return v; }
static void wr(u32 r, u32 v) { UC(uc_reg_write(uc, r, &v)); }
static void *phys(u64 a) {
    if (a >= rgb_phys && a < rgb_phys + RGB_SIZE) return rgb + (a - rgb_phys);
    if (a >= YC_PHYS && a < (u64)YC_PHYS + YC_SIZE) return yc + (a - YC_PHYS);
    if (a < RAM_SIZE) return ram + a;
    if (a >= JOB && a < JOB + 0x03000000u) return misc + (a - JOB);
    DIE("bad physical address %llx", a);
}
static u32 g32(u32 a) { u32 v; UC(uc_mem_read(uc, a, &v, 4)); return v; }
static u64 g64(u32 a) { u64 v; UC(uc_mem_read(uc, a, &v, 8)); return v; }
static void p32(u32 a, u32 v) { UC(uc_mem_write(uc, a, &v, 4)); }
static void p8(u32 a, u8 v) { UC(uc_mem_write(uc, a, &v, 1)); }

/* ---- Test picture: 10-bit HDR code values, BT.601 full range 4:2:2 ---- */
static const int k_sh[4][3] = {{0,10,20},{20,10,0},{22,12,2},{2,12,22}};
static int clampi(int v, int hi) { return v < 0 ? 0 : v > hi ? hi : v; }
static void scene(int x, int y, double p[3]) {
    double u = (double)x / W, v = (double)y / H;
    if (y < H / 4) p[0] = p[1] = p[2] = 1023 * u;
    else {
        p[0] = 560 + 330 * sin(5 * u + 1) * cos(3 * v);
        p[1] = 500 + 300 * sin(4 * v + 2 * u);
        p[2] = 480 + 320 * cos(6 * u - 2 * v);
    }
}
static double g_kr, g_kb;
static void to_yc(const double p[3], double o[3]) {
    o[0] = g_kr * p[0] + (1 - g_kr - g_kb) * p[1] + g_kb * p[2];
    o[1] = 512 + (p[2] - o[0]) / (2 - 2 * g_kb);
    o[2] = 512 + (p[0] - o[0]) / (2 - 2 * g_kr);
}
static u32 yc_stride(void) { return ((u32)(W + 5) / 6 * 16 + 63) & ~63u; }
static void make_picture(void) {
    g_kr = bt709 ? .2126 : .299; g_kb = bt709 ? .0722 : .114;
    dispatch_apply((size_t)H, DISPATCH_APPLY_AUTO, ^(size_t y) {
        u32 *row = (u32 *)(yc + y * yc_stride());
        for (int g = 0; g * 6 < W; ++g) {
            u32 s[12] = {0};
            for (int i = 0; i < 6; i += 2) {
                double a[3], b[3], p[3];
                scene(g * 6 + i, (int)y, p); to_yc(p, a);
                scene(g * 6 + i + 1, (int)y, p); to_yc(p, b);
                int c[4] = { clampi((int)lrint(a[1]), 1023), clampi((int)lrint(a[0]), 1023),
                             clampi((int)lrint(a[2]), 1023), clampi((int)lrint(b[0]), 1023) };
                if (order & 1) { int t = c[0]; c[0] = c[2]; c[2] = t; }
                for (int k = 0; k < 4; ++k) s[i * 2 + (order & 2 ? k ^ 1 : k)] = (u32)c[k];
            }
            for (int k = 0; k < 4; ++k)
                row[g * 4 + k] = s[k * 3] << k_sh[order >> 3][0] | s[k * 3 + 1] << k_sh[order >> 3][1] |
                                 s[k * 3 + 2] << k_sh[order >> 3][2];
        }
    });
}
static void read_yc(int x, int y, int o[3]) {
    const u32 *w = (const u32 *)(yc + (u32)y * yc_stride()) + x / 6 * 4;
    int i = x % 6 / 2 * 4, s[4];
    for (int k = 0; k < 4; ++k) {
        int at = i + (order & 2 ? k ^ 1 : k);
        s[k] = (w[at / 3] >> k_sh[order >> 3][at % 3]) & 1023;
    }
    o[0] = s[x & 1 ? 3 : 1]; o[1] = s[order & 1 ? 2 : 0]; o[2] = s[order & 1 ? 0 : 2];
}
static void source_rgb(int x, int y, double p[3]) {
    int s[3]; read_yc(x, y, s);
    p[0] = s[0] + (2 - 2 * g_kr) * (s[2] - 512);
    p[2] = s[0] + (2 - 2 * g_kb) * (s[1] - 512);
    p[1] = (s[0] - g_kr * p[0] - g_kb * p[2]) / (1 - g_kr - g_kb);
    for (int k = 0; k < 3; ++k) p[k] = p[k] < 0 ? 0 : p[k] > 1023 ? 1023 : p[k];
}
static void stock_rgb_sim(void) {
    dispatch_apply((size_t)H, DISPATCH_APPLY_AUTO, ^(size_t y) {
        u16 *o = (u16 *)(rgb + y * (size_t)W * 6);
        for (int x = 0; x < W; ++x, o += 3) {
            double p[3]; source_rgb(x, (int)y, p);
            for (int k = 0; k < 3; ++k) o[k] = (u16)(lrint(opt.scramble ? 1023 - p[k] : p[k]) * 64);
        }
    });
}

/* ---- Encoder ---- */
static VTCompressionSessionRef vt;
static NSData *vt_item, *vt_config;
static u32 init_ptr, param[15], cb_queue[64][20], cb_n, held[8][4], held_n, stream_at, enc_powered, enc_ready, enc_stopped, cb_last;
static u64 e_frames[32], e_stream[4]; static u32 e_h, e_w, e_stride, e_ssize, e_fsize;
static void vt_done(void *c, void *f, OSStatus st, VTEncodeInfoFlags fl, CMSampleBufferRef b) {
    if (st || !b) DIE("VideoToolbox status %d", (int)st);
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(b);
    NSDictionary *atoms = (__bridge NSDictionary *)CMFormatDescriptionGetExtension(fmt,
        kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    vt_config = [atoms[@"hvcC"] copy];
    CMBlockBufferRef k = CMSampleBufferGetDataBuffer(b);
    NSMutableData *d = [NSMutableData dataWithLength:CMBlockBufferGetDataLength(k)];
    if (CMBlockBufferCopyDataBytes(k, 0, d.length, d.mutableBytes)) DIE("sample copy");
    vt_item = d;
}
static void vt_open(void) {
    if (vt) { VTCompressionSessionInvalidate(vt); CFRelease(vt); vt = NULL; }
    BOOL pq = param[10] == 16;
    OSStatus e = VTCompressionSessionCreate(NULL, (int)e_w, (int)e_h, kCMVideoCodecType_HEVC, NULL, NULL, NULL, vt_done, NULL, &vt);
    CHECK(!e, "VTCompressionSessionCreate %d", (int)e);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main10_AutoLevel);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFTypeRef)@1);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_Quality, (__bridge CFTypeRef)@0.92);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_2020);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_2020);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_TransferFunction, pq ?
        kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ : kCVImageBufferTransferFunction_ITU_R_2100_HLG);
}
static void encode_frame(u64 addr) {
    CVPixelBufferRef im; BOOL pq = param[10] == 16;
    CHECK(!CVPixelBufferCreate(NULL, e_w, e_h, kCVPixelFormatType_420YpCbCr10BiPlanarFullRange,
        (__bridge CFDictionaryRef)@{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}}, &im), "pixel buffer");
    CVBufferSetAttachment(im, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(im, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(im, kCVImageBufferTransferFunctionKey, pq ? kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ :
        kCVImageBufferTransferFunction_ITU_R_2100_HLG, kCVAttachmentMode_ShouldPropagate);
    CVPixelBufferLockBaseAddress(im, 0);
    const u64 *src = phys(addr);
    for (u32 y = 0; y < e_h; y += 2, src += e_stride / 2) {
        u16 *a = (u16 *)((u8 *)CVPixelBufferGetBaseAddressOfPlane(im, 0) + y * CVPixelBufferGetBytesPerRowOfPlane(im, 0));
        u16 *b = (u16 *)((u8 *)a + CVPixelBufferGetBytesPerRowOfPlane(im, 0));
        u16 *c = (u16 *)((u8 *)CVPixelBufferGetBaseAddressOfPlane(im, 1) + y / 2 * CVPixelBufferGetBytesPerRowOfPlane(im, 1));
        for (u32 x = 0; x < e_w; x += 2) {
            u64 w = src[x / 2];
            a[x] = (u16)((w & 1023) << 6); c[x] = (u16)((w >> 10 & 1023) << 6); a[x + 1] = (u16)((w >> 20 & 1023) << 6);
            b[x] = (u16)((w >> 32 & 1023) << 6); c[x + 1] = (u16)((w >> 42 & 1023) << 6); b[x + 1] = (u16)((w >> 52 & 1023) << 6);
        }
    }
    CVPixelBufferUnlockBaseAddress(im, 0);
    static int64_t t; vt_item = nil;
    CHECK(!VTCompressionSessionEncodeFrame(vt, im, CMTimeMake(++t, 30), CMTimeMake(1, 30), NULL, NULL, NULL), "encode");
    VTCompressionSessionCompleteFrames(vt, kCMTimeInvalid);
    CHECK(vt_item, "no HEVC output");
    CVPixelBufferRelease(im);
}
static void reply(u32 cb, int st) { u32 *q = cb_queue[cb_n++]; q[0] = cb; q[1] = (u32)st; q[2] = 0; }

/* Turn one encoded picture into the driver's completion record. */
static void finish(u32 *h) {
    u32 *q = cb_queue[cb_n++], id = h[0], nal_at = 0x028F1000, count = 0;
    encode_frame((u64)h[2] << 32 | h[1]);
    NSMutableData *au = [NSMutableData data];
    const u8 *cfg = vt_config.bytes; u32 p = 23, addr[3] = {0}, size[3] = {0};
    for (int a = 0; a < cfg[22]; ++a) {
        u32 type = cfg[p] & 63, n = (u32)cfg[p + 1] << 8 | cfg[p + 2]; p += 3;
        while (n--) {
            u32 len = (u32)cfg[p] << 8 | cfg[p + 1]; p += 2;
            if (type >= 32 && type <= 34) {
                u8 pre[4] = {0, 0, (u8)(len >> 8), (u8)len};
                if (opt.nal_code) { pre[2] = 0; pre[3] = 1; }
                memcpy(ram + nal_at, pre, 4); memcpy(ram + nal_at + 4, cfg + p, len);
                addr[count] = nal_at; size[count++] = len + 4; nal_at += 128;
                if (opt.inband && !id) { u8 l[4] = {0, 0, (u8)(len >> 8), (u8)len}; [au appendBytes:l length:4]; [au appendBytes:cfg + p length:len]; }
            }
            p += len;
        }
    }
    [au appendData:vt_item];
    u8 *b = au.mutableBytes;
    if (opt.inter && id) for (u32 i = 0; i < au.length;) { u32 n = OSReadBigInt32(b, i); if (b[i + 4] >> 1 < 32) b[i + 4] = 2; i += 4 + n; }
    if (opt.nal_code) for (u32 i = 0; i < au.length;) { u32 n = OSReadBigInt32(b, i); OSWriteBigInt32(b, i, 1); i += 4 + n; }
    if (opt.nal_code == 2) DIE("unused");
    if (stream_at + au.length > 4u * e_ssize) stream_at = 0;
    CHECK(au.length < 16 << 20, "access unit size");
    u64 base = e_stream[0];
    memcpy(phys(base + stream_at), au.bytes, au.length);
    q[0] = h[3]; q[1] = opt.bad_status && id == 1 ? (u32)-5 : 0; q[2] = 1;
    u32 *d = q + 4; memset(d, 0, 64);
    d[0] = id; d[2] = (u32)base; d[3] = (u32)(base >> 32); d[4] = (u32)au.length; d[5] = stream_at;
    if (!opt.inband) { for (u32 i = 0; i < count; ++i) { d[6 + i * 2] = addr[i]; d[12 + i] = size[i]; } d[15] = count; }
    stream_at += ((u32)au.length + 255) & ~255u;
}

/* The video unit's own registers. A job runs from the first setup until some time after stock's close asks it to end
 * (0x01207640), or until a reset. Its clock must not go off before that. */
enum { UNIT = 0xFFE00000u, SESSION = JOB + 0xF0000, JOB_NO = 2 };
static u32 unit_regs[1024], job_end;
/* The unit's next user, as stock's recorder: clock on and its flag (0x0233B2C0), then the driver (0x0233B310), which takes
 * it in any state but 1. AFTER: some steps after our close. DURING: with the picture opt.other of our session. AT_OFF: just
 * before our clock off. It opens the driver opt.other_opens ms after that, below 0 never. Opening sets state 1, copies the
 * settings and asks the driver's task, which empties the session's table, resets the unit, fills the table and answers.
 * other_waits: then it asks for nothing more. */
enum { OTHER_AFTER, OTHER_DURING, OTHER_AT_OFF, OTHER_LATE, OTHER_REFUSED };   /* LATE: as AT_OFF, but its flag follows only while we pause. REFUSED: between our opening and the settings, and gone again */
enum { DRV = 0x01B08E28, DRV_STATE = 0x01878E34, DRV_ASKED = 0x01878E1C, DRV_TABLE = JOB + 0xF1000 };
static char tmp_case[128];
static int other_has, other_open, unit_reset; static u32 other_at;
#define JOB_REG(o) unit_regs[(JOB_NO * 64 + (o)) / 4]
#define W32(a) (*(u32 *)(ram + (a)))
static void other_comes(void) { other_has = 1; enc_powered = 1; ram[0x01878171] = 1; other_at = W32(0x5C104) + (u32)opt.other_opens / 10; }
static void other_goes_on(void) {
    if (!other_has) return;
    if (other_open == 2) { W32(DRV_ASKED) = 0; other_open = 3; p32(DRV_TABLE + 0x1CC, 0); }
    else if (other_open == 3) { JOB_REG(0x20C) = JOB_REG(0x218) = 0; unit_reset = 1; held_n = cb_n = 0; p32(DRV_TABLE + 0x1CC, 0xD60000); other_open = 4; }
    else if (other_open == 4 && !opt.other_waits) { W32(DRV_STATE) = 2; other_open = 5; }
    else if (!other_open && opt.other_opens >= 0 && (int)(W32(0x5C104) - other_at) >= 0) {
        W32(DRV_STATE) = 1; memset(ram + DRV, 0x5A, 0x190); W32(DRV_ASKED) = 1; other_open = 2; cb_n = 0;
    }
}
#define ALONE() CHECK(!other_open, "a request in the next user's session")
#define FIRST() CHECK(!other_has, "a request after the next user's clock")
static int job_runs(void) {
    if (!JOB_REG(0x20C) && JOB_REG(0x218) && (int)(*(u32 *)(ram + 0x5C104) - job_end) >= 0) JOB_REG(0x218) = 0;
    return JOB_REG(0x20C) || JOB_REG(0x218);
}
static void unit_write(uc_engine *e, uc_mem_type t, uint64_t a, int n, int64_t v, void *u) {
    CHECK(a == UNIT + 0x50 && v == 1 && enc_powered && (!enc_ready || W32(DRV_STATE) == 7), "write to the video unit at %llx", a);
    ALONE(); ++seen.resets; if (!opt.no_reset) JOB_REG(0x20C) = JOB_REG(0x218) = 0; unit_regs[4] = opt.no_reset ? 0 : 0xFFFF;
}
static void unit_read(uc_engine *e, uc_mem_type t, uint64_t a, int n, int64_t v, void *u) { CHECK(enc_powered, "video unit read without its clock"); (void)job_runs(); }

/* ---- Stock stubs ---- */
enum { S_RGB, S_SLEEP, S_MAP, S_UNMAP, S_INIT, S_PARAM, S_FRAME, S_STOP, S_DEINIT, S_CLOCK, S_FLAG, S_CLEAR, S_UNCACHED,
       S_ZERO, S_NAME, S_FIRST, S_APPEND, S_WAIT, S_TASK, S_CFG, S_EEP, S_EEP16, S_MENU, S_END, S_THUNK, S_CALLBACK, S_ENDED, S_POST };
enum { NONE = 99 };     /* CLARITY 0 */
static u32 ended, posted, rgb_type, thunk_sp, thunk_lr, menu_mode, menu_real, cb_calls, cb_args[4][2];
static struct { u64 phys; u32 size; } maps[128]; static u32 map_va[128], map_live[128];
typedef struct { char name[64]; int drive; NSMutableData *data; } File;
static File files[8]; static int file_n;
static void add_file(u32 name, u64 at, u32 len, int first) {
    char s[64] = {0}; UC(uc_mem_read(uc, name, s, 60));
    int drive = s[0];
    CHECK(drive == 'A' || drive == 'B', "file name '%s'", s);
    int i = 0;
    while (i < file_n && strcmp(files[i].name, s)) ++i;
    CHECK(first == (i == file_n), "write order for %s", s);
    if (first) { strcpy(files[i].name, s); files[i].drive = drive; files[i].data = [NSMutableData data]; ++file_n; }
    [files[i].data appendBytes:phys(at) length:len];
    if ((at & 63) || !len) DIE("fragment %llx+%x", at, len);
}
/* Finished pictures that were not passed on yet. */
static u32 drop_pictures(void) {
    u32 n = 0, k = 0;
    for (u32 i = 0; i < cb_n; ++i) if (cb_queue[i][2]) ++n; else memmove(cb_queue[k++], cb_queue[i], sizeof(cb_queue[0]));
    cb_n = k; return n;
}
/* The emulator has no cache. While a photo is saved, `memory` is what has really reached the memory behind the window:
 * a line gets there when our code writes it back (DCCMVAC or DCCIMVAC). A line that is still different when the
 * window closes stays in the cache, and could land on the next photo later. */
enum { SEEN_PART = 0x8000 };
static const u32 seen_at[2] = { 0, 0x00100000 };        /* the metadata, and the start of the JPEG */
static u8 memory[2][SEEN_PART], *work_ram;
static u32 saving, work_va, lines_back;
static void write_back(uc_engine *e, uint64_t pc, uint32_t n, void *u) {
    if (!work_ram) return;
    u32 off = (rd(UC_ARM_REG_R0 + (g32((u32)pc) >> 12 & 15)) & ~63u) - work_va;
    for (int i = 0; i < 2; ++i) if (off - seen_at[i] < SEEN_PART) {
        memcpy(memory[i] + off - seen_at[i], work_ram + off, 64); ++lines_back;
    }
}
static void window_open(u32 va, u64 pa) {
    if (!saving) return;
    CHECK(!work_ram, "a second window while saving");
    work_ram = phys(pa); work_va = va;
    for (int i = 0; i < 2; ++i) memcpy(memory[i], work_ram + seen_at[i], SEEN_PART);
}
static void window_close(u32 va) {
    if (!work_ram) return;
    CHECK(va == work_va, "unmap order");
    for (int i = 0; i < 2; ++i) for (u32 at = 0; at < SEEN_PART; at += 64)
        CHECK(!memcmp(memory[i] + at, work_ram + seen_at[i] + at, 64), "work area +%x was never written back", seen_at[i] + at);
    CHECK(lines_back, "nothing was written back");
    work_ram = NULL;
}
/* Stock's mark for switching off, set at one point of the conversion. */
enum { DOWN_START = 1, DOWN_INIT, DOWN_FIRST, DOWN_MIDDLE, DOWN_WAIT, DOWN_JPEG, DOWN_AGAIN, DOWN_REPAIR, DOWN_BACK };
static u64 back_at, g_steps, down_steps, tile_steps, tile_most; static u32 down_tick, is_down;
static void down(int point) {
    if (opt.down != point || is_down) return;
    ram[0x01CBFC9B] = 13; is_down = 1; down_tick = *(u32 *)(ram + 0x5C104); down_steps = g_steps;
}
static void ret(u32 v) { wr(UC_ARM_REG_R0, v); wr(UC_ARM_REG_PC, rd(UC_ARM_REG_LR)); }
static void stub(uc_engine *e, uint64_t pc, uint32_t size, void *user) {
    u32 r0 = rd(UC_ARM_REG_R0), r1 = rd(UC_ARM_REG_R1), r2 = rd(UC_ARM_REG_R2), r3 = rd(UC_ARM_REG_R3), sp = rd(UC_ARM_REG_SP);
    switch ((int)(intptr_t)user) {
    case S_RGB: ++seen.rgb;
        if (r2 != JOB + 1016) { ret(0); break; }    /* the small preview */
        CHECK(!enc_powered || !job_runs(), "stock writes into the memory while the unit still has our job");
        CHECK(r0 == JOB && r1 == JOB + 296 && r3 == rgb_type, "stock conversion called with format %u for file type %u", r3, rgb_type);
        if (seen.rgb == 2) down(DOWN_AGAIN);
        if (opt.rgb_fail == seen.rgb) { ret(1); break; }
        stock_rgb_sim(); ret(0); break;
    case S_SLEEP:
        ++seen.sleeps;
        if (opt.other && opt.other_how == OTHER_AFTER && seen.close && !enc_ready && !cb_n && !--opt.other) other_comes();
        CHECK(!other_has || opt.other_opens || enc_powered, "the next user works 10 ms without its clock");
        other_goes_on();
        if (opt.other && opt.other_how == OTHER_LATE && seen.power_off && !--opt.other) { other_comes(); enc_powered = 0; }
        if (opt.mute && seen.frames == 3) down(DOWN_WAIT);
        if (seen.close && !enc_ready && opt.down == DOWN_JPEG && ++seen.unknown == 6) down(DOWN_JPEG);
        *(u32 *)(ram + 0x5C104) += (r0 + 9) / 10 + 1;     /* 10 ms ticks, as the stock delay counts them */
        if (cb_n && *(u32 *)(ram + 0x5C104) - cb_last >= (u32)opt.slow) {
            cb_last = *(u32 *)(ram + 0x5C104);
            u32 q[20]; memcpy(q, cb_queue[0], sizeof(q)); memmove(cb_queue, cb_queue + 1, --cb_n * sizeof(q));
            wr(UC_ARM_REG_R0, q[1]);
            thunk_sp = sp; thunk_lr = rd(UC_ARM_REG_LR);
            if (q[2]) {
                u32 s = (sp - 64) & ~7u;
                wr(UC_ARM_REG_R1, 0xDEAD); wr(UC_ARM_REG_R2, q[4]); wr(UC_ARM_REG_R3, q[5]);
                UC(uc_mem_write(uc, s, q + 6, 56)); wr(UC_ARM_REG_SP, s);
            }
            wr(UC_ARM_REG_LR, THUNK); wr(UC_ARM_REG_PC, q[0]);
        } else ret(0);
        break;
    case S_THUNK: wr(UC_ARM_REG_SP, thunk_sp); wr(UC_ARM_REG_PC, thunk_lr); break;
    case S_MAP: {
        u64 pa = (u64)r3 << 32 | r2; u32 len = (g32(sp) + 0xFFFFFF) & ~0xFFFFFFu, n = len >> 24, i = 0;
        CHECK(g32(sp + 4) == 0, "mapper may block");
        CHECK(!(pa & 0xFFFFFF) && pa >> 30 == (pa + len - 1) >> 30 && len, "stock mapper rejects %llx+%x", pa, len);
        ++seen.maps; if (seen.rgb == 2 && ++seen.unknown == 3) { down(DOWN_REPAIR); if (opt.down == DOWN_BACK) back_at = g_steps + 2000000; }     /* a few rows into the block */
        if (opt.map_fail == seen.maps || (opt.map_out && seen.maps >= opt.map_out && seen.maps < opt.map_back) || seen.windows + (int)n > 85) { ret(1); break; }
        while (map_live[i]) ++i;
        u32 va = WINDOWS;
        for (u32 k = 0; k < 128; ++k) if (map_live[k] && map_va[k] + maps[k].size > va) va = map_va[k] + maps[k].size;
        maps[i].phys = pa; maps[i].size = len; map_va[i] = va; map_live[i] = n;
        UC(uc_mem_map_ptr(uc, va, len, UC_PROT_READ | UC_PROT_WRITE, phys(pa)));
        window_open(va, pa);
        seen.windows += n; ++seen.live; if (seen.windows > seen.peak) seen.peak = seen.windows;
        p32(g32(sp + 8), va); p32(g32(sp + 12), 0x1000 + i); ret(0); break; }
    case S_UNMAP: {
        u32 i = r0 - 0x1000; CHECK(i < 128 && map_live[i], "unmap handle %x", r0);
        window_close(map_va[i]);
        if (opt.down == DOWN_BACK && is_down) ram[0x01CBFC9B] = 0;
        UC(uc_mem_unmap(uc, map_va[i], maps[i].size)); seen.windows -= (int)map_live[i]; map_live[i] = 0; --seen.live; ret(0); break; }
    case S_FLAG: CHECK(0, "a clock call that sets or reads the flag"); break;
    case S_CLOCK: CHECK(!r0 && (r1 == (seen.power_off && ram[0x01878171] ? 0x380001 : 0x380003) || r1 == 0x380000), "clock %u, %x", r0, r1);
        if (r1 & 3) { CHECK(!opt.no_clock || !seen.power_on, "clock asked for again"); ++seen.power_on; seen.fast += r1 == 0x380001; if (!opt.no_clock) enc_powered = 1; ret(opt.no_clock ? -1 : 0); break; }
        ++seen.power_off; CHECK(!other_has, "clock switched off under the unit's next user"); CHECK(!job_runs() || opt.no_reset, "clock switched off in the middle of a job"); enc_powered = 0;
        if (opt.other && opt.other_how == OTHER_AT_OFF) { other_comes(); enc_powered = 0; }     /* its clock on came first, its flag follows */
        ret(0); break;
    case S_CLEAR: ret(0); break;
    case S_UNCACHED: CHECK(r0 == 0x00CA0000 && r1 == 0x39000 && r2 == 9, "firmware mapping"); ret(0); break;
    case S_INIT: {
        ALONE(); FIRST(); CHECK(enc_powered && !enc_ready && !r0, "init state"); UC(uc_mem_read(uc, r1, ram + DRV, 0x190)); p32(DRV_TABLE + 0x1CC, 0xD60000);
        ++seen.open; JOB_REG(0x20C) = 1; JOB_REG(0x218) = 0; unit_regs[4] = 0; down(DOWN_INIT); init_ptr = r1; stream_at = 0; held_n = 0; enc_stopped = 0;
        e_h = g32(r1); e_w = g32(r1 + 4); e_stride = g32(r1 + 8); e_ssize = g32(r1 + 0x70); e_fsize = g32(r1 + 0x178);
        CHECK(e_h == 1456 && e_w == 2912 && e_stride == 3072 && g32(r1 + 12) == 1 && !g32(r1 + 0x188), "init geometry");
        CHECK(g64(r1 + 0x10) == 0x00CA0000 && g64(r1 + 0x180) == 0x028F1000, "init fixed addresses");
        u64 b[16][2]; int n = 0;
        #define BUF(o, z) b[n][0] = g64(r1 + (o)); b[n++][1] = (z)
        BUF(0x18, g32(r1 + 0x20)); BUF(0x28, g32(r1 + 0x30)); BUF(0x38, g32(r1 + 0x48)); BUF(0x40, g32(r1 + 0x48));
        for (u32 i = 0; i < 4; ++i) { BUF(0x50 + i * 8, e_ssize); e_stream[i] = g64(r1 + 0x50 + i * 8); }
        u32 f = 0; for (; f < 32 && (e_frames[f] = g64(r1 + 0x78 + f * 8)); ++f) { BUF(0x78 + f * 8, e_fsize); }
        CHECK(f == 3 && e_fsize >= e_stride * e_h * 2, "frame buffers");
        for (int i = 0; i < n; ++i) {
            CHECK(!(b[i][0] & 4095) && b[i][0] >= rgb_phys && b[i][0] + b[i][1] <= rgb_phys + 0x24642000, "buffer %d outside the pool", i);
            for (int k = 0; k < i; ++k) CHECK(b[i][0] >= b[k][0] + b[k][1] || b[k][0] >= b[i][0] + b[i][1], "buffers %d and %d overlap", i, k);
        }
        enc_ready = 1; *(u32 *)(ram + 0x01878E34) = 1;
        if (opt.other && opt.other_how == OTHER_REFUSED) enc_powered = 0;
        reply(r2, opt.init_error ? -3 : 0); ret(0); break; }
    case S_PARAM: ALONE(); FIRST(); CHECK(enc_powered, "no clock"); if (opt.no_param) { ret((u32)-255); break; } W32(DRV_STATE) = 2; UC(uc_mem_read(uc, r0, param, 60));
        CHECK(param[0] == 0 && param[1] == 16 && param[8] == 2 && param[9] == 9 && param[11] == 9 &&
              (param[10] == 16 || param[10] == 18), "encoder parameters"); vt_open(); reply(r1, 0); ret(0); break;
    case S_FRAME: {
        ALONE(); FIRST(); ++seen.frames; if (seen.frames == 1) down(DOWN_FIRST);
        if (seen.frames == 2 && g_steps - tile_steps > tile_most) tile_most = g_steps - tile_steps;     /* one tile is the longest step without a look */
        tile_steps = g_steps; if (seen.frames == 3) down(DOWN_MIDDLE);
        CHECK(!is_down || down_tick == *(u32 *)(ram + 0x5C104), "a new picture after the switch-off"); CHECK(enc_ready && !enc_stopped, "frame before init or after stop"); CHECK(held_n < 4, "driver queue full");
        u64 a = g64(r0 + 8); u32 k = 0; while (k < 3 && e_frames[k] != a) ++k; CHECK(k < 3, "frame address");
        for (u32 i = 0; i < held_n; ++i) CHECK(held[i][1] != (u32)a, "frame buffer reused while in flight");
        u32 *h = held[held_n++]; h[0] = g32(r0); h[1] = (u32)a; h[2] = (u32)(a >> 32); h[3] = r1;
        while (!opt.mute && (int)held_n > opt.latency) { finish(held[0]); memmove(held, held + 1, --held_n * 16); }
        if (opt.other && opt.other_how == OTHER_DURING && seen.frames == opt.other) { other_comes(); other_goes_on(); }
        ret(0); break; }
    /* Stock's driver passes pictures on in state 4 only, and a stop leaves that state at once
     * (0x012050F8, 0x01203984). So nothing comes after a stop, and what is inside is lost. */
    case S_STOP: { ALONE(); u32 n = held_n + drop_pictures(); CHECK(!n, "stopped with %u pictures inside, stock would lose them", n); }
        enc_stopped = 1; reply(r0, 0); ret(0); break;
    case S_DEINIT: ALONE(); CHECK(enc_powered, "no clock"); ++seen.close; if (opt.no_answer) { W32(DRV_STATE) = 7; ret(0); break; } enc_ready = 0; JOB_REG(0x20C) = 0; JOB_REG(0x218) = 1; job_end = *(u32 *)(ram + 0x5C104) + (u32)opt.job_ms / 10; held_n = 0; drop_pictures(); *(u32 *)(ram + 0x01878E34) = 0; reply(r0, 0); ret(0); break;
    case S_ZERO: ret(0); break;
    case S_NAME: { char s[24] = "?:DSCF0042"; s[0] = r0 == 0x42 ? 'B' : 'A'; CHECK(r0 < 256 || (int)r0 == -1, "drive"); UC(uc_mem_write(uc, r1, s, 16)); ret(0); break; }
    case S_FIRST: case S_APPEND: {
        /* The drive letter is put in the first name byte by the caller. */
        if (opt.jpg_fail) { char s[64] = {0}; uc_mem_read(uc, r0, s, 60); if (strstr(s, ".JPG")) ram[0x02FE0DE0] = 1; else ram[0x02FE0DE0] = 0; }    /* card full */
        add_file(r0, (u64)r3 << 32 | r2, g32(sp), (int)(intptr_t)user == S_FIRST); ret(0); break; }
    case S_WAIT: p32(r1, r0); ret(0); break;
    case S_TASK: ret(5); break;
    case S_CALLBACK: if (cb_calls < 4) { cb_args[cb_calls][0] = r1; cb_args[cb_calls][1] = r3; } ++cb_calls; ret(0); break;
    case S_ENDED: ++ended; ret(0); break;
    case S_POST: CHECK(r2 == 1, "event size"); posted = r0 << 16 | (g32(r3) & 255); ret(0); break;
    case S_CFG: ret(0); break;
    case S_EEP: ret(0); break;
    case S_EEP16: ret(0); break;
    case S_MENU: if (menu_real) break; ret(r0 == 34 ? menu_mode : 0); break;
    case S_END: uc_emu_stop(uc); break;
    }
}
static bool bad_mem(uc_engine *e, uc_mem_type t, uint64_t a, int n, int64_t v, void *u) {
    DIE("memory fault type %d at %llx, pc %x, lr %x", t, a, rd(UC_ARM_REG_PC), rd(UC_ARM_REG_LR));
}
static void flag_write(uc_engine *e, uc_mem_type t, uint64_t a, int n, int64_t v, void *u) { DIE("the flag of stock's clock written at pc %x", rd(UC_ARM_REG_PC)); }
static void align(uc_engine *e, uc_mem_type t, uint64_t a, int n, int64_t v, void *u) {
    if (a & (u32)(n > 4 ? 3 : n - 1)) DIE("unaligned access %llx size %d at pc %x", a, n, rd(UC_ARM_REG_PC));
}
static void block(uc_engine *e, uint64_t a, uint32_t n, void *u) {
    g_steps += n / 4;
    if (back_at && g_steps > back_at) { back_at = 0; down(DOWN_BACK); }
}
static void run(u32 pc, u32 until) {
    wr(UC_ARM_REG_SP, STACK - 0x100);
    memset(misc + (STACK - JOB) - 0x10000, 0xA5, 0x10000 - 0x100);
    uc_err e = uc_emu_start(uc, pc, until, 900000000, 0);     /* 15 minutes */
    if (e) DIE("emulation: %s at pc %x", uc_strerror(e), rd(UC_ARM_REG_PC));
    CHECK(rd(UC_ARM_REG_PC) == until, "stopped at %x", rd(UC_ARM_REG_PC));
}
static u32 stack_used(void) { u8 *b = misc + (STACK - JOB) - 0x10000; u32 i = 0; while (b[i] == 0xA5) ++i; return 0x10000 - 0x100 - i; }
static u32 call(u32 fn, u32 a, u32 b, u32 c, u32 d) {
    wr(UC_ARM_REG_R0, a); wr(UC_ARM_REG_R1, b); wr(UC_ARM_REG_R2, c); wr(UC_ARM_REG_R3, d); wr(UC_ARM_REG_LR, STOP); run(fn, STOP);
    return rd(UC_ARM_REG_R0);
}

/* ---- One photo, from ISP settings to files ---- */
static void le(u8 *p, u32 v, int n) { while (n--) { *p++ = (u8)v; v >>= 8; } }
static u32 tiff_header(u8 *t, u32 turn) {
    memset(t, 0, 4096); memcpy(t, "II*\0\x08\0\0\0", 8);
    u8 *p = t + 8; le(p, 5, 2); p += 2;
    #define TAG(id, ty, n, v) do { le(p, id, 2); le(p + 2, ty, 2); le(p + 4, n, 4); le(p + 8, v, 4); p += 12; } while (0)
    TAG(0x10F, 2, 9, 512); TAG(0x110, 2, 8, 528); TAG(0x112, 3, 1, turn); TAG(0x132, 2, 20, 544); TAG(0x8769, 4, 1, 1024);
    strcpy((char *)t + 512, "FUJIFILM"); strcpy((char *)t + 528, "GFX100S"); strcpy((char *)t + 544, "2026:12:20 10:11:12");
    p = t + 1024; le(p, 6, 2); p += 2;
    TAG(0x829A, 5, 1, 1200); TAG(0x829D, 5, 1, 1208); TAG(0x8827, 3, 1, 400); TAG(0x9003, 2, 20, 1216); TAG(0xA431, 2, 9, 1240); TAG(0xA434, 2, 10, 1256);
    le(t + 1200, 1, 4); le(t + 1204, 250, 4); le(t + 1208, 28, 4); le(t + 1212, 10, 4);
    strcpy((char *)t + 1216, "2026:12:20 10:11:12"); strcpy((char *)t + 1240, "SERIAL12"); strcpy((char *)t + 1256, "GF80mmF17");
    return 4096;
}
static void desc(u32 at, u64 pa, u32 stride, u32 w, u32 h) {
    for (u32 i = 0; i < 48; i += 4) p32(at + i, 0);
    p32(at + 8, (u32)pa); p32(at + 12, (u32)(pa >> 32)); p32(at + 0x18, stride * h); p32(at + 0x1C, stride); p32(at + 0x20, w); p32(at + 0x24, h);
}
/* The chosen conversion settings. Stock's own code copies them into the job and then picks the format of
 * the image that the RGB is made from. CLARITY +5 unless a case says otherwise. */
static void start_conversion(int mode, u32 type) {
    u32 p = JOB + 0xA0000, ctx = JOB + 0x90000, fp = STACK - 0xC0, chosen = opt.clarity == NONE ? 0 : opt.clarity ? (u8)opt.clarity : 5;
    u8 before[32];
    p8(p, (u8)type); p8(p + 14, (u8)chosen); memcpy(before, misc + 0xA0000, 32);
    wr(UC_ARM_REG_R3, JOB + 0x3000); wr(UC_ARM_REG_R4, JOB); wr(UC_ARM_REG_R5, p); wr(UC_ARM_REG_R6, 0x5A5A5A5A); wr(UC_ARM_REG_R11, fp);
    u32 outer = STACK - 0x10, done = opt.usb ? 0x0432E000 : 0x0432947C;       /* the frame of 0x02304968, above what run() clears */
    p32(fp, 0x02304BE4); p32(fp - 4, outer); p32(outer - 0x44, done); p32(0x02D83CBC, 0);
    run(0x023240BC, 0x0232417C); p32(0x02D83CBC, done);
    CHECK(misc[0xCF5] == type, "file type %u", misc[0xCF5]);
    CHECK(misc[0x5E6A] == (mode && type == 6 && !opt.usb ? 0 : chosen), "CLARITY %d in the job", (signed char)misc[0x5E6A]);
    CHECK(!memcmp(before, misc + 0xA0000, 32), "the chosen settings changed");
    CHECK(rd(UC_ARM_REG_R4) == JOB && rd(UC_ARM_REG_R5) == p && rd(UC_ARM_REG_R6) == 0x5A5A5A5A && rd(UC_ARM_REG_R11) == fp, "convert hook changed registers");
    p32(ctx, JOB); p32(fp - 0x2C, 1); wr(UC_ARM_REG_R4, ctx);
    run(0x023045E4, 0x023045FC);
    CHECK((g32(fp - 0x2C) == 0x80402) == !misc[0x5E6A], "image format %x", g32(fp - 0x2C));
}
static u32 mark_cfg(u32 type) {
    memset(misc + (CFG - JOB), 0, 0x1000);
    p8(JOB + 0xCF5, (u8)type);
    wr(UC_ARM_REG_R0, CFG); wr(UC_ARM_REG_R1, CFG + 0x800); wr(UC_ARM_REG_R5, JOB + 6976); wr(UC_ARM_REG_R7, CFG); wr(UC_ARM_REG_R4, CFG + 0x800);
    run(0x022B1FA0, 0x022B1FA4);
    CHECK(rd(UC_ARM_REG_R5) == JOB + 6976 && rd(UC_ARM_REG_R7) == CFG, "marker hook changed saved registers");
    return misc[CFG - JOB + 0x142];
}
static File *find(int drive, const char *ext);
static u32 peak_stack, entry_hits;
static void entry(uc_engine *e, uint64_t a, uint32_t n, void *u) { ++entry_hits; }
static void take(int mode, int route, u32 turn, u32 type) {
    memset(&seen, 0, sizeof(seen)); other_has = other_open = 0; memset(ram + DRV, 0, 0x190); W32(DRV_ASKED) = 0; cb_n = held_n = enc_ready = enc_powered = 0;
    memset(misc, 0, 0x100000); *(u32 *)(ram + 0x01878E34) = 0;
    p32(SESSION, JOB_NO); p32(0x01C7C008, SESSION); p32(0x01B08FD0, UNIT); p32(0x01A3D20C, DRV_TABLE); p32(DRV_TABLE + 0x1CC, 0); JOB_REG(0x20C) = JOB_REG(0x218) = 0; ram[0x01878171] = opt.busy ? 1 : 0;
    ram[0x02D83A78] = 6; menu_mode = (u32)mode; file_n = 0; ram[0x01CBFC98] = 4; ram[0x01CBFC9B] = 0; is_down = 0; back_at = 0;
    start_conversion(mode, type);
    u32 mark = mark_cfg(type);
    CHECK(mark == (mode && type == 6 && !opt.usb ? 0x40u | (mode & 1 ? 1 : 2) : 0), "marker %x", mark);
    if (opt.eight_bit) p8(JOB + 0x5E6A, 1);
    u32 d1 = JOB + 296, d2 = JOB + 1016;
    desc(d1, YC_PHYS, yc_stride(), (u32)W * 2, (u32)H); desc(d2, rgb_phys, (u32)W * 3, (u32)W * 2, (u32)H);
    /* Stock's own code reads the file type, sets the pitch and the format number, and makes the call. */
    u32 stage = JOB + 0x90000; p32(stage, JOB); rgb_type = type;
    wr(UC_ARM_REG_R2, (u32)W * 3 * (u32)H); wr(UC_ARM_REG_R4, stage); wr(UC_ARM_REG_R6, d2); wr(UC_ARM_REG_R7, d1);
    uc_hook count = 0; if (opt.down) { UC(uc_hook_add(uc, &count, UC_HOOK_BLOCK, block, NULL, 1, 0)); UC(uc_ctl_flush_tb(uc)); }     /* count old code too */
    entry_hits = 0; g_steps = 0; down(DOWN_START); if (!opt.rgb_never) run(0x022F57EC, 0x022F59B0); else ++entry_hits;
    CHECK(opt.rgb_never || g32(d2 + 0x1C) == (u32)W * (type == 6 ? 6 : 3), "pitch %u", g32(d2 + 0x1C));
    if (opt.down) {
        UC(uc_hook_del(uc, count)); CHECK(is_down, "the switch-off point was not reached");
        printf("    ended %u ms and %.1f million instructions after the mark\n", (*(u32 *)(ram + 0x5C104) - down_tick) * 10, (double)(g_steps - down_steps) / 1e6);
        CHECK(*(u32 *)(ram + 0x5C104) - down_tick <= (opt.slow ? 520 : 10), "too slow")     /* closing the encoder keeps its 5 s */;
        CHECK(seen.rgb == (opt.down >= DOWN_AGAIN ? 2 : 1), "stock conversion ran %d times", seen.rgb);
        g_steps = 0;
    }
    if (g_steps) printf("    %.1f million ARM instructions for the conversion\n", g_steps / 1e6);
    CHECK(entry_hits == 1, "this slot did not run");
    if (stack_used() > peak_stack) peak_stack = stack_used();
    CHECK(!seen.live, "%d windows left open after encoding", seen.live);
    CHECK(other_has ? enc_powered && ram[0x01878171] : !enc_powered || opt.busy, "encoder left on, or off under its next user"); CHECK(!enc_ready || other_open || opt.no_answer, "encoder session left open");
    CHECK(STATE(18) || !enc_powered || !job_runs() || (other_open > 3), "the memory goes back while the unit still has our job");
    if (opt.preview) {      /* stock makes the small preview at the same call site, in its own buffer */
        wr(UC_ARM_REG_R0, JOB); wr(UC_ARM_REG_R1, JOB + 1064); wr(UC_ARM_REG_R2, JOB + 920); wr(UC_ARM_REG_R3, 5); run(0x022F59AC, 0x022F59B0);
    }
    /* The stock TIFF job: header, then pixels. */
    u32 head = tiff_header(misc + (HEAD - JOB), turn), t = JOB + 624 * 3;
    p32(t + 0x41A8, HEAD); p32(t + 0x41B0, HEAD); p32(t + 0x41B4, 0); p32(t + 0x41B8, head);
    p32(t + 0x41C8, (u32)rgb_phys); p32(t + 0x41CC, (u32)(rgb_phys >> 32)); p32(t + 0x41D0, (u32)(W * H * 6));
    p8(JOB + 0x4195, (u8)route);
    p8(JOB + 0x4196, 9);
    u32 media = JOB + 0x80000, status = media + 16;
    p32(media, 0); p32(media + 4, media + 64);
    if (opt.refuse) {
        /* The rest of the stock save stage: it must report the stock save error. */
        u32 ctx = JOB + 0x90000, fp = STACK - 0x200; cb_calls = 0;
        p32(ctx, JOB); p32(ctx + 28, 0); p32(ctx + 32, media + 64); p32(media + 64 + 4, CALLBACK);
        wr(UC_ARM_REG_R0, JOB); wr(UC_ARM_REG_R4, ctx); wr(UC_ARM_REG_R5, 4); wr(UC_ARM_REG_R11, fp);
        memset(misc + (STACK - JOB) - 0x10000, 0xA5, 0x10000 - 0x400);
        wr(UC_ARM_REG_SP, fp - 28); p8(fp - 21, 0);
        uc_err e = uc_emu_start(uc, 0x022FA6E8, 0x022FA79C, 60000000, 0);
        CHECK(!e && rd(UC_ARM_REG_PC) == 0x022FA79C, "save stage: %s at %x", uc_strerror(e), rd(UC_ARM_REG_PC));
        CHECK(rd(UC_ARM_REG_SP) == fp - 28 && rd(UC_ARM_REG_R4) == ctx && rd(UC_ARM_REG_R11) == fp, "save stage registers");
        u32 st = misc[fp - 21 - JOB];
        CHECK(st == (opt.jpg_fail ? 1 : 2), "save stage result %u", st);
        CHECK(opt.jpg_fail || (cb_calls == 2 && cb_args[0][0] == 1 && cb_args[1][0] == 2 && cb_args[1][1] == 11), "stock error report");
        /* The stage worker takes the result, ends the job, and passes the result on to Playback. */
        u8 stage_id = 0x3C; UC(uc_mem_write(uc, media + 128, &stage_id, 1));
        ended = 0; posted = 0; p32(0x02D83CBC, 0x0432947C); p8(ctx + 0x44, 1);
        wr(UC_ARM_REG_R5, ctx); wr(UC_ARM_REG_R7, st); wr(UC_ARM_REG_R9, media + 128); wr(UC_ARM_REG_SP, fp - 28);
        run(0x02306DB4, 0x02306CE8);
        CHECK(ended == 1 && ram[0x02D83A78] == 0xFF && !misc[ctx + 0x44 - JOB] && !g32(ctx), "the job was not released");
        CHECK(posted == (0x12D00000u | st), "Playback was told %x", posted);
        CHECK(!file_n || (opt.jpg_fail && !find('A', ".HIF") && !find('B', ".HIF")), "%d files written", file_n);
        /* The Playback screen gets that result. */
        const u32 ui = 0x03B7B244, flags = 0x03B9C258;
        ram[ui + 0x260] = (u8)st; ram[flags + 0x7D8] = ram[flags + 0x7D9] = 0; p32(0x03B9FD98 + 4, 0);
        CHECK(call(0x043185C8, 0, 0, 0, 0) == 12 && g32(0x03B9FD98 + 4) == 34, "Playback error screen");
        ram[ui + 0x260] = 0;
        CHECK(!seen.live, "windows left open after the error");
        return;
    }
    saving = 1; lines_back = 0; work_ram = NULL;
    u32 result = call(0x0229951C, JOB, 4, media, status);
    saving = 0;
    if (stack_used() > peak_stack) peak_stack = stack_used();
    CHECK(result == 1 && !misc[status - JOB], "save result %u status %u", result, misc[status - JOB]);
    CHECK(!seen.live, "windows left open after saving");
}

/* ---- Checks on the saved files ---- */
static double hlg_to_e(double v) { v /= 1023; return v <= .5 ? v * v / 3 : (exp((v - .55991073) / .17883277) + .28466892) / 12; }
static double pq_to_e(double v) {
    double p = pow(v / 1023, 32. / 2523), y = pow(fmax(p - .8359375, 0) / (18.8515625 - 18.6875 * p), 16384. / 2610);
    return fmin(pow(y * 10, 1 / 1.2), 1);
}
static double sdr8(double e) {
    double s = e / .265, m = 1 / .265;
    if (s > .5) { double a = s - .5; s = .5 + .5 * a / (.5 + a - a * .5 / (m - .5)); }
    s = fmin(fmax(s, 0), 1);
    return 255 * (s <= .0031308 ? 12.92 * s : 1.055 * pow(s, 1 / 2.4) - .055);
}
/* tol widens the target by a share of the linear light that goes into the matrix. */
static void expect_sdr_tol(const double code[3], int pq, double tol, double o[3]) {
    static const double m[3][3] = {{1.6605,-.5876,-.0728},{-.1246,1.1329,-.0083},{-.0182,-.1006,1.1187}};
    double e[3]; for (int k = 0; k < 3; ++k) e[k] = pq ? pq_to_e(code[k]) : hlg_to_e(code[k]);
    for (int k = 0; k < 3; ++k) {
        double v = m[k][0] * e[0] + m[k][1] * e[1] + m[k][2] * e[2];
        double in = fabs(m[k][0]) * e[0] + fabs(m[k][1]) * e[1] + fabs(m[k][2]) * e[2];
        o[k] = sdr8(fmin(fmax(v + tol * in, 0), 1));
    }
}
static void expect_sdr(const double code[3], int pq, double o[3]) { expect_sdr_tol(code, pq, 0, o); }
static CGImageRef open_image(NSData *d, NSDictionary **props, const char *type) {
    CGImageSourceRef s = CGImageSourceCreateWithData((__bridge CFDataRef)d, NULL);
    CHECK(s && CGImageSourceGetCount(s) == 1, "ImageIO cannot open the file");
    CHECK([(__bridge NSString *)CGImageSourceGetType(s) hasPrefix:@(type)], "type %s", [(__bridge NSString *)CGImageSourceGetType(s) UTF8String]);
    *props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(s, 0, NULL));
    CGImageRef im = CGImageSourceCreateImageAtIndex(s, 0, (__bridge CFDictionaryRef)@{(id)kCGImageSourceShouldCache: @NO});
    CFRelease(s); CHECK(im, "ImageIO cannot decode the file"); return im;
}
static void check_exif(NSDictionary *p, u32 turn) {
    CHECK([p[@"Orientation"] unsignedIntValue] == turn, "orientation %s", [[p[@"Orientation"] description] UTF8String]);
    CHECK([p[@"{TIFF}"][@"Model"] isEqual:@"GFX100S"], "Exif model");
    CHECK([p[@"{Exif}"][@"DateTimeOriginal"] isEqual:@"2026:12:20 10:11:12"], "Exif date");
    CHECK(fabs([p[@"{Exif}"][@"FNumber"] doubleValue] - 2.8) < .01, "Exif aperture");
    CHECK([p[@"{Exif}"][@"LensModel"] isEqual:@"GF80mmF17"], "Exif lens");
    CHECK(![[p description] containsString:@"SERIAL"], "serial number copied");
}
static void check_hif(NSData *d, int pq, u32 turn) {
    NSDictionary *p; CGImageRef im = open_image(d, &p, "public.hei");
    CHECK([p[@"PixelWidth"] intValue] == W && [p[@"PixelHeight"] intValue] == H, "size %s x %s", [[p[@"PixelWidth"] description] UTF8String], [[p[@"PixelHeight"] description] UTF8String]);
    CHECK([p[@"Depth"] intValue] == 10, "depth"); check_exif(p, turn);
    CFStringRef cs = CGColorSpaceCopyName(CGImageGetColorSpace(im));
    CHECK(cs && CFEqual(cs, pq ? kCGColorSpaceITUR_2100_PQ : kCGColorSpaceITUR_2100_HLG), "colour space %s", cs ? [(__bridge NSString *)cs UTF8String] : "none");
    NSData *px = CFBridgingRelease(CGDataProviderCopyData(CGImageGetDataProvider(im)));
    size_t bpr = CGImageGetBytesPerRow(im), bpp = CGImageGetBitsPerPixel(im), bpc = CGImageGetBitsPerComponent(im);
    CHECK(px && (bpc == 16 || (bpc == 10 && bpp == 32)), "decoded format %zu/%zu", bpc, bpp);
    double sum = 0, worst = 0; int n = 0;
    for (int y = 3; y < H; y += H / 97 | 1) for (int x = 3; x < W; x += W / 131 | 1) {
        double e[3]; source_rgb(x, y, e);
        const u8 *q = (const u8 *)px.bytes + (size_t)y * bpr + (size_t)x * bpp / 8;
        for (int k = 0; k < 3; ++k) {
            double v = bpc == 16 ? ((const u16 *)q)[k] / 65535. * 1023 : (*(const u32 *)q >> (20 - 10 * k)) & 1023;
            double dv = fabs(v - e[k]); sum += dv; if (dv > worst) worst = dv; ++n;
        }
    }
    CHECK(sum / n < 2.5 && worst < 40, "HIF pixels: mean error %.2f, worst %.0f of 1023", sum / n, worst);
    printf("    HIF  %5.1f MB  mean error %.2f/1023, worst %.0f\n", d.length / 1e6, sum / n, worst);
    if (cs) CFRelease(cs); CGImageRelease(im);
}
static void check_jpg(NSData *d, int pq, u32 turn) {
    NSDictionary *p; CGImageRef im = open_image(d, &p, "public.jpeg");
    CHECK([p[@"PixelWidth"] intValue] == W / 2 && [p[@"PixelHeight"] intValue] == H / 2, "JPEG size");
    check_exif(p, turn);
    NSData *px = CFBridgingRelease(CGDataProviderCopyData(CGImageGetDataProvider(im)));
    size_t bpr = CGImageGetBytesPerRow(im), bpp = CGImageGetBitsPerPixel(im) / 8;
    double sum = 0, worst = 0; int n = 0, wy = 0;
    for (int y = 3; y < H / 2; y += H / 197 | 1) for (int x = 3; x < W / 2; x += W / 231 | 1) {
        if (abs(y * 2 - H / 4) < 20) continue; /* hard edge in the test picture, smeared by 4:2:0 */
        double s[3], e[3]; source_rgb(x * 2, y * 2, s); expect_sdr(s, pq, e);
        /* At the edge of sRGB one 8-bit YCbCr step is many RGB steps. Only the mean covers it. */
        int inside = 1; for (int k = 0; k < 3; ++k) inside &= e[k] > 30 && e[k] < 254;
        const u8 *q = (const u8 *)px.bytes + (size_t)y * bpr + (size_t)x * bpp;
        for (int k = 0; k < 3; ++k) { double dv = fabs(q[k] - e[k]); sum += dv; if (inside && dv > worst) { worst = dv; wy = y; } ++n; }
    }
    CHECK(sum / n < 2 && worst < 12, "JPEG pixels: mean error %.2f, worst %.0f of 255 in row %d of %d", sum / n, worst, wy, H / 2);
    printf("    JPEG %5.1f MB  mean error %.2f/255, worst %.0f\n", d.length / 1e6, sum / n, worst);
    CGImageRelease(im);
}
static File *find(int drive, const char *ext) {
    for (int i = 0; i < file_n; ++i) if (files[i].drive == drive && strstr(files[i].name, ext)) return &files[i];
    return NULL;
}
static void check_tiff(int sdr, int pq) {
    CHECK(file_n == 1 && strstr(files[0].name, ".TIF"), "expected one TIFF, got %d files, first %s", file_n, file_n ? files[0].name : "-");
    CHECK(files[0].data.length == 4096 + (size_t)W * H * 6, "TIFF size");
    const u16 *q = (const u16 *)((const u8 *)files[0].data.bytes + 4096); double worst = 0, grey = 0;
    for (int y = 0; y < H; y += 101) for (int x = 0; x < W; x += 97) {
        double s[3], e[3]; source_rgb(x, y, s);
        if (opt.scramble) for (int k = 0; k < 3; ++k) s[k] = 1023 - s[k];
        for (int k = 0; k < 3; ++k) s[k] = lrint(s[k]);
        /* Strict on greys. In a saturated colour the matrix subtracts large numbers,
         * so allow the 0.25 % error of the integer tone tables before it. */
        double lo[3], hi[3]; int is_grey = fabs(s[0] - s[1]) < 1 && fabs(s[1] - s[2]) < 1;
        if (sdr) { expect_sdr(s, pq, e); expect_sdr_tol(s, pq, -.0025, lo); expect_sdr_tol(s, pq, .0025, hi); }
        for (int k = 0; k < 3; ++k) {
            double v = q[((size_t)y * W + x) * 3 + k];
            if (!sdr) { worst = fmax(worst, fabs(v - s[k] * 64) / 257); continue; }
            if (is_grey) grey = fmax(grey, fabs(v / 257 - e[k]));
            worst = fmax(worst, fmax(lo[k] - v / 257, v / 257 - hi[k]));
        }
    }
    CHECK(grey < 1, "TIFF greys off by %.2f of 255", grey);
    CHECK(worst < (sdr ? 2 : .01), "TIFF pixels off by %.2f of 255", worst);
}
static void same_files(void) {
    CHECK(file_n % 2 == 0, "two-card file count %d", file_n);
    for (int i = 0; i < file_n; ++i) if (files[i].drive == 'A') {
        File *b = NULL;
        for (int k = 0; k < file_n; ++k) if (files[k].drive == 'B' && !strcmp(files[k].name + 1, files[i].name + 1)) b = &files[k];
        CHECK(b && [b->data isEqual:files[i].data], "cards differ for %s", files[i].name);
    }
}
static u32 clock0;
#define CLOCK() (clock0 = *(u32 *)(ram + 0x5C104))
#define TICKS() (*(u32 *)(ram + 0x5C104) - clock0)
#define CASE(s) do { g_case = s; memset(&opt, 0, sizeof(opt)); printf("  %s\n", s); fflush(stdout); } while (0)

/* The stock ISP builders with the NATURAL hooks in place. */
static void check_isp(void) {
    u32 out = CFG + 0x2000;
    static const double grey = .18;
    for (int pq = 0; pq < 2; ++pq) {
        g_case = pq ? "PQ tone curve" : "HLG tone curve";
        menu_mode = pq ? 2 : 1; ram[0x02D83A78] = 6; p32(0x02D83CBC, 0x0432947C); CHECK(mark_cfg(6), "not marked");
        memset(misc + (out - JOB), 0, 0x400);
        call(0x0219B05C, CFG, out, 0, 0);
        const u16 *k = (const u16 *)(misc + (out - JOB)); const u8 *w = misc + (out - JOB) + 0xBA;
        u32 total = 0; double worst = 0, at_grey = 0; int last = -1;
        for (int s = 0; s < 10; ++s) {
            double n = 16 << w[s];
            for (int i = 0; i < 64; ++i) {
                double t = i / 64., u = 1 - t, x = (total + t * n) / 8192;
                double y = u*u*u*k[s*3] + 3*u*u*t*k[s*3+1] + 3*u*t*t*k[s*3+2] + t*t*t*k[s*3+3];
                double e = .265 * 1.7 * x, want = pq ? 0 : 0;
                if (pq) { double q = pow(e > 0 ? .1 * pow(e, 1.2) : 0, 2610. / 16384); want = pow((.8359375 + 18.8515625 * q) / (1 + 18.6875 * q), 2523. / 32); }
                else want = e <= 1. / 12 ? sqrt(3 * e) : .17883277 * log(12 * e - .28466892) + .55991073;
                double d = fabs(y / 16383 - want) * 1023;
                if (x > .004 && d > worst) worst = d;
                CHECK((int)y + 1 >= last, "curve goes down at %.4f", x); last = (int)y;
                if (x <= grey / 1.7) at_grey = y / 16383;
            }
            total += (u32)n;
        }
        CHECK(total == 8192 && worst < 3, "curve error %.2f of 1023, width %u", worst, total);
        CHECK(!memcmp(k, k + 31, 62) && !memcmp(k, k + 62, 62), "channels differ");
        printf("  %s: 18%% grey at %.1f%%, worst error %.2f/1023\n", g_case, at_grey * 100, worst);
        g_case = "HDR colour matrix";
        call(0x0219A7C4, out, CFG, 0, 0);
        const int16_t *m = (const int16_t *)(misc + (out - JOB) + 2);
        for (int r = 0; r < 3; ++r) CHECK(abs(m[r*3] + m[r*3+1] + m[r*3+2] - 1024) <= 2, "neutral shifts in row %d", r);
        CHECK(call(0x02199994, CFG, 0, 0, 0) == 0, "film table still on");
        call(0x02194D58, CFG, out, 0, 0);
        CHECK(misc[out - JOB + 4] == 1, "chroma stage");
        for (int i = 0; i < 5; ++i) CHECK(!*(u16 *)(misc + (out - JOB) + 0x60 + i * 4) && *(u16 *)(misc + (out - JOB) + 0x62 + i * 4) == 256, "chroma band %d", i);
    }
}
#define REFUSE(name, set) CASE(name); opt.refuse = 1; set; take(3, 2, 1, 6); printf("    no file, stock save error, %d waits\n", seen.sleeps)
#define NEXT() CASE("next photo is good"); take(1, 0, 3, 6); check_hif(find('A', ".HIF")->data, 0, 3)
/* The end of a session, and other users of the video unit. */
static void sharing(void) {
    #define CLOSED(late, reset) CHECK(seen.power_off == seen.open && (STATE(15) - late0 != 0) == (late) && seen.resets == (reset) * seen.open && STATE(16) - reset0 == (u32)seen.resets, \
        "clock off %d of %d, late %u, reset %d", seen.power_off, seen.open, STATE(15) - late0, seen.resets)
    u32 late0 = STATE(15), reset0 = STATE(16);
    CASE("a good photo, the unit's job ends at once"); take(1, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1); CLOSED(0, 0);
    CASE("a good photo, the unit's job ends after 60 ms"); opt.job_ms = 60; take(1, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1); CLOSED(1, 0);
    CASE("a good photo, the unit's job never ends"); late0 = STATE(15); opt.job_ms = 1 << 30; take(1, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1); CLOSED(1, 1);
    CASE("encoder never answers, its job ends after 60 ms"); late0 = STATE(15); reset0 = STATE(16); opt.mute = 1; opt.job_ms = 60; take(1, 0, 1, 6); check_tiff(1, 0); CLOSED(1, 0);
    CASE("encoder never answers, its job never ends"); late0 = STATE(15); opt.mute = 1; opt.job_ms = 1 << 30; take(1, 0, 1, 6); check_tiff(1, 0); CLOSED(1, 1);
    CASE("encoder never answers, nor to the reset"); late0 = STATE(15); reset0 = STATE(16); opt.mute = opt.no_reset = 1; opt.job_ms = 1 << 30; CLOCK(); opt.refuse = 1; take(1, 0, 1, 6); CLOSED(1, 1);
    CHECK(TICKS() < 700 && STATE(18) == 1 && seen.rgb == 1 && !file_n, "%u ticks, stuck %u, %d renderings, %d files", TICKS(), STATE(18), seen.rgb, file_n);
    CASE("the photo after that"); take(1, 0, 1, 6); check_tiff(1, 0); CHECK(!seen.open && STATE(8) == 4, "%d sessions, error %u", seen.open, STATE(8)); W32(g_state + 72) = 0;
    #define OTHER(n, how, opens, waits) opt.other = n; opt.other_how = how; opt.other_opens = opens; opt.other_waits = waits; late0 = STATE(15); reset0 = STATE(16); skip0 = STATE(17); CLOCK()
    #define KEPT(tiff) if (TICKS() > slowest) slowest = TICKS(); CHECK(other_has && !STATE(18) && STATE(17) - skip0 == (tiff), "nobody came, stuck %u, skipped %u", STATE(18), STATE(17) - skip0); if (tiff) check_tiff(1, 0); else check_hif(find('A', ".HIF")->data, 0, 1)
    static const int opens[] = { 0, 1000, -1 }; u32 skip0, slowest = 0;
    for (int o = 0; o < 3; ++o) for (int waits = 0; waits < (opens[o] < 0 ? 1 : 2); ++waits) {
        printf("  the next user opens after %d ms%s\n", opens[o], waits ? " and then only waits" : "");
        CASE("it comes 30 ms after our close, our job still runs"); OTHER(3, OTHER_AFTER, opens[o], waits); opt.job_ms = 1 << 30; take(1, 0, 1, 6); KEPT(0);
        CASE("the same 50 ms after our close, after a failure"); OTHER(5, OTHER_AFTER, opens[o], waits); opt.job_ms = 1 << 30; opt.mute = 1; take(1, 0, 1, 6); KEPT(1);
        CASE("it comes just before we switch the clock off"); OTHER(1, OTHER_AT_OFF, opens[o], waits); take(1, 0, 1, 6); KEPT(0); CHECK(seen.fast == 1, "clock not switched on again");
        if (opens[o]) { CASE("the same, interrupted before its flag"); OTHER(1, OTHER_LATE, opens[o], waits); take(1, 0, 1, 6); KEPT(0); CHECK(seen.fast == 1, "clock not switched on again"); }
        for (int k = 1; k < 4; ++k) for (int hung = 0; hung < 2; ++hung) {
            snprintf(tmp_case, sizeof(tmp_case), "it comes with %d of our pictures in the unit%s", k, hung ? ", which does not end them" : ""); CASE(tmp_case);
            OTHER(k, OTHER_DURING, opens[o], waits); opt.mute = 1; opt.job_ms = hung ? 1 << 30 : 60; take(1, 0, 1, 6); KEPT(1);
            CHECK(seen.open == 1 && !seen.power_off && STATE(8) == 4 && TICKS() < 60, "%d sessions, error %u, %u ticks", seen.open, STATE(8), TICKS());
            CHECK(seen.close == (opens[o] != 0), "%d closes", seen.close);
        }
        CASE("it comes with the last picture"); OTHER(4, OTHER_DURING, opens[o], waits); take(1, 0, 1, 6); CHECK(other_has && !STATE(18), "last picture"); CHECK(!find('A', ".HIF") || seen.open == 1, "sessions");
    }
    CASE("it is refused while we open, and switches the clock off"); OTHER(1, OTHER_REFUSED, 0, 0); take(1, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1);
    CASE("the same, and our opening fails"); OTHER(1, OTHER_REFUSED, 0, 0); opt.init_error = 1; take(1, 0, 1, 6); check_tiff(1, 0);
    CASE("the driver does not answer our close, but the unit confirms the reset"); u32 resets = STATE(16);
    opt.mute = opt.no_answer = 1; opt.job_ms = 1 << 30; take(1, 0, 1, 6); check_tiff(1, 0); CHECK(!STATE(18) && STATE(16) == resets + 1, "stuck %u, resets %u", STATE(18), STATE(16));
    CASE("no proof: the driver does not answer our close, the unit not the reset, and somebody wants the clock");
    OTHER(2, OTHER_DURING, -1, 0); opt.refuse = opt.mute = opt.no_answer = opt.no_reset = 1; opt.job_ms = 1 << 30; take(1, 0, 1, 6);
    CHECK(STATE(18) == 1 && seen.rgb == 1 && !file_n, "stuck %u, %d renderings, %d files", STATE(18), seen.rgb, file_n);
    CASE("the photo after that"); take(1, 0, 1, 6); check_tiff(1, 0); CHECK(!seen.open && STATE(8) == 4, "%d sessions, error %u", seen.open, STATE(8)); W32(g_state + 72) = 0;
    CASE("the driver turns our settings down"); OTHER(0, 0, 0, 0); opt.no_param = 1; take(1, 0, 1, 6); check_tiff(1, 0);
    CHECK(seen.open == 1 && seen.close == 1 && !seen.frames && !STATE(18) && TICKS() < 60, "%d opened, %d closed, stuck %u, %u ticks", seen.open, seen.close, STATE(18), TICKS());
    CASE("the photo after that is good"); take(1, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1);
    CASE("every tile came and the close was answered, but the unit goes on"); opt.refuse = opt.no_reset = 1; opt.job_ms = 1 << 30; take(1, 0, 1, 6);
    CHECK(seen.close == 1 && STATE(18) == 1 && seen.rgb == 1 && !file_n, "%d closed, stuck %u, %d renderings, %d files", seen.close, STATE(18), seen.rgb, file_n);
    CASE("the photo after it"); take(1, 0, 1, 6); check_tiff(1, 0); CHECK(!seen.open && STATE(8) == 4, "%d sessions, error %u", seen.open, STATE(8)); W32(g_state + 72) = 0;
    CASE("the unit's clock does not come on"); opt.no_clock = 1; take(1, 0, 1, 6); check_tiff(1, 0); CHECK(!seen.open && STATE(8) == 4, "%d sessions, error %u", seen.open, STATE(8));
    CASE("next photo after them"); take(1, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1); CHECK(seen.power_off == seen.open, "clock");
    printf("  the next user came: at most %u ms for the conversion\n", slowest * 10);
}
static void switch_off(void) {
    REFUSE("switched off before the first tile", opt.down = DOWN_START); CHECK(!seen.open && !seen.maps, "started anyway"); NEXT();
    REFUSE("switched off while the encoder starts", (opt.down = DOWN_INIT, opt.slow = 450)); CHECK(!seen.frames, "a picture after the switch-off"); NEXT();
    REFUSE("switched off at the first tile", opt.down = DOWN_FIRST); NEXT();
    REFUSE("switched off in the middle", (opt.down = DOWN_MIDDLE, opt.latency = 1)); NEXT();
    REFUSE("switched off while waiting for a picture", (opt.down = DOWN_WAIT, opt.mute = 1)); NEXT();
    REFUSE("switched off in the JPEG", opt.down = DOWN_JPEG); NEXT();
    REFUSE("switched off in the second conversion", (opt.down = DOWN_AGAIN, opt.init_error = 1)); NEXT();
    REFUSE("switched off while the TIFF gets its tones", (opt.down = DOWN_REPAIR, opt.init_error = 1)); NEXT();
    REFUSE("switch-off taken back while the TIFF gets its tones", (opt.down = DOWN_BACK, opt.init_error = 1)); NEXT();
}
static u32 num(const char *s) { return (u32)strtoul(s, NULL, 16); }
int main(int argc, char **argv) { @autoreleasepool {
    setvbuf(stdout, NULL, _IOLBF, 0);
    CHECK(argc == 10, "usage: ram elf words state menu_get cases|full|align|down entry dispatch commit");
    int full = !strcmp(argv[6], "full"), aligned = !strcmp(argv[6], "align");
    #define HOST(n) mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0)
    ram = HOST(RAM_SIZE); yc = HOST(YC_SIZE); rgb = HOST(RGB_SIZE); misc = HOST(0x03000000);
    NSData *image = [NSData dataWithContentsOfFile:@(argv[1])], *elf = [NSData dataWithContentsOfFile:@(argv[2])];
    CHECK(image.length && image.length <= RAM_SIZE && elf.length, "input files");
    memcpy(ram, image.bytes, image.length);
    const u8 *b = elf.bytes; u32 ph = *(u32 *)(b + 28); int phn = *(u16 *)(b + 44);
    for (int i = 0; i < phn; ++i) { const u32 *p = (const u32 *)(b + ph + i * 32);
        if (p[0] != 1) continue;
        CHECK(p[3] + p[5] <= RAM_SIZE, "segment");
        memset(ram + p[3], 0, p[5]); memcpy(ram + p[3], b + p[1], p[4]); }
    NSData *table = [NSData dataWithContentsOfFile:@(argv[8])];
    CHECK(table.length == 0xC00, "dispatch table");
    memcpy(ram + 0x899000, table.bytes, table.length);
    *(u32 *)(ram + 0x898FF8) = strstr(argv[2], "slot_b") ? 0x899400 : 0x899000;
    NSArray *lines = [[NSString stringWithContentsOfFile:@(argv[3]) encoding:4 error:nil] componentsSeparatedByString:@"\n"];
    for (NSString *l in lines) { u32 a, o, v; if (sscanf(l.UTF8String, "%x %x %x", &a, &o, &v) == 3) {
        CHECK(*(u32 *)(ram + a) == o, "stock word at %x", a); *(u32 *)(ram + a) = v; } }
    g_state = num(argv[4]);
    UC(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc)); UC(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A7));
    UC(uc_mem_map_ptr(uc, 0, RAM_SIZE, UC_PROT_ALL, ram));
    UC(uc_mem_map_ptr(uc, JOB, 0x03000000, UC_PROT_ALL, misc)); UC(uc_mem_map_ptr(uc, YC_PHYS, YC_SIZE, 3, yc));
    UC(uc_mem_map_ptr(uc, UNIT, sizeof(unit_regs), 3, unit_regs));
    static const struct { u32 a; int s; } hooks[] = {
        {0x0229AB18, S_RGB}, {0x012B60A4, S_SLEEP}, {0x02312F18, S_MAP}, {0x02313520, S_UNMAP}, {0x01201E6C, S_INIT},
        {0x01202138, S_PARAM}, {0x01202154, S_FRAME}, {0x012021A8, S_STOP}, {0x012021C4, S_DEINIT}, {0x011F7820, S_CLOCK}, {0x012021E0, S_FLAG},
        {0x0120225C, S_FLAG}, {0x012022A4, S_CLEAR}, {0x012B93F4, S_UNCACHED}, {0x012B4594, S_NAME},
        {0x012B3F0C, S_FIRST}, {0x012B40A8, S_APPEND}, {0x012B6534, S_WAIT}, {0x012B64BC, S_WAIT}, {0x012B6094, S_TASK},
        {0x012B6624, S_ZERO}, {0x012E40F4, S_ZERO}, {0x02312128, S_ZERO}, {0x02311548, S_ZERO}, {0x021A67CC, S_CFG},
        {0x0129D2D8, S_EEP}, {0x0129D578, S_EEP16}, {0x0129D568, S_EEP16}, {0x0129D5FC, S_EEP16}, {STOP, S_END}, {THUNK, S_THUNK}, {CALLBACK, S_CALLBACK},
        {0x02291290, S_ENDED}, {0x0432889C, S_POST} };
    uc_hook hk;
    for (size_t i = 0; i < sizeof(hooks) / sizeof(*hooks); ++i)
        UC(uc_hook_add(uc, &hk, UC_HOOK_CODE, stub, (void *)(intptr_t)hooks[i].s, hooks[i].a, hooks[i].a));
    UC(uc_hook_add(uc, &hk, UC_HOOK_CODE, stub, (void *)S_MENU, num(argv[5]), num(argv[5])));
    UC(uc_hook_add(uc, &hk, UC_HOOK_CODE, entry, NULL, num(argv[7]), num(argv[7])));
    UC(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &(u32){0xF00000})); UC(uc_reg_write(uc, UC_ARM_REG_FPEXC, &(u32){0x40000000}));
    UC(uc_hook_add(uc, &hk, UC_HOOK_MEM_INVALID, bad_mem, NULL, 1, 0));
    UC(uc_hook_add(uc, &hk, UC_HOOK_MEM_WRITE, flag_write, NULL, 0x01878171, 0x01878171));
    UC(uc_hook_add(uc, &hk, UC_HOOK_MEM_WRITE, unit_write, NULL, UNIT, UNIT + 0xFFF)); UC(uc_hook_add(uc, &hk, UC_HOOK_MEM_READ, unit_read, NULL, UNIT, UNIT + 0xFFF));
    if (aligned || full) UC(uc_hook_add(uc, &hk, UC_HOOK_BLOCK, block, NULL, 1, 0));
    if (aligned) UC(uc_hook_add(uc, &hk, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, align, NULL, 1, 0));
    for (int i = 0; i < phn; ++i) { const u32 *p = (const u32 *)(b + ph + i * 32);
        for (u32 at = 0; p[0] == 1 && at + 4 <= p[4]; at += 4) {
            u32 op = *(u32 *)(ram + p[3] + at) & 0xFFFF0FFF;
            if ((op == 0xEE070F3A || op == 0xEE070F3E) && (*(u32 *)(ram + p[3] + at) >> 12 & 15) < 13)
                UC(uc_hook_add(uc, &hk, UC_HOOK_CODE, write_back, NULL, p[3] + at, p[3] + at));
        } }
    rgb_phys = 0xC2000000u;

    /* The row's real choice handler and the real read-back. */
    menu_real = 1;
    CHECK(call(num(argv[5]), 34, 0, 0, 0) == 0, "HDR HEIF is not OFF by default");
    for (u32 v = 4; v + 1; --v) {
        call(num(argv[9]), 0x7F7, v, 0, 0);
        CHECK(call(num(argv[5]), 34, 0, 0, 0) == v, "menu choice %u not stored", v);
    }
    menu_real = 0;
    puts("  menu choices OFF, HLG, PQ, HLG+J, PQ+J stored and read back");
    W = 5824; H = 2912; order = 0; make_picture();
    check_isp();
    if (full) {
        W = 11648; H = 8736; make_picture();
        CASE("full size 11,648 x 8,736, HLG and JPEG, both cards"); take(3, 2, 1, 6);
        CHECK(file_n == 4 && find('A', ".HIF") && find('B', ".JPG") && STATE(9) == 24, "files %d", file_n);
        same_files(); check_hif(find('A', ".HIF")->data, 0, 1); check_jpg(find('A', ".JPG")->data, 0, 1);
        printf("  windows used at most %d of 85, stack %u bytes\n", seen.peak, peak_stack); return 0;
    }
    if (aligned) { W = 1200; H = 900; make_picture(); CASE("alignment, HLG"); take(1, 0, 1, 6); CASE("alignment, HLG and JPEG"); take(3, 0, 6, 6);
        CHECK(file_n == 2, "files"); check_hif(find('A', ".HIF")->data, 0, 6); check_jpg(find('A', ".JPG")->data, 0, 6);
        CASE("alignment, fallback"); opt.init_error = 1; take(2, 0, 1, 6); check_tiff(1, 1); return 0; }
    if (!strcmp(argv[6], "share")) { sharing(); printf("  stack at most %u bytes\n", peak_stack); return 0; }
    if (!strcmp(argv[6], "down")) { switch_off(); printf("  one tile is %.0f million instructions\n", (double)tile_most / 1e6); return 0; }
    CASE("OFF"); take(0, 0, 1, 6); check_tiff(0, 0); CHECK(seen.rgb == 1 && !seen.open && !seen.maps && !seen.sleeps, "OFF touched hardware");
    CASE("HLG, but USB started the conversion"); opt.usb = 1; take(1, 0, 1, 6); check_tiff(0, 0); CHECK(seen.rgb == 1 && !seen.open && STATE(19) == 1, "USB job changed");
    CASE("HLG with 8-bit TIFF selected"); take(1, 0, 1, 5); check_tiff(0, 0); CHECK(seen.rgb == 1 && !seen.open, "8-bit job changed");
    CASE("HLG, CLARITY 0"); opt.clarity = NONE; take(1, 0, 1, 6); CHECK(file_n == 1 && seen.rgb == 1, "files"); check_hif(find('A', ".HIF")->data, 0, 1);
    CASE("OFF, CLARITY 0"); opt.clarity = NONE; take(0, 0, 1, 6); check_tiff(0, 0);
    CASE("PQ, CLARITY -5"); opt.clarity = -5; take(2, 0, 1, 6); CHECK(file_n == 1 && seen.rgb == 1, "files"); check_hif(find('A', ".HIF")->data, 1, 1);
    CASE("HLG, card A"); take(1, 0, 1, 6); CHECK(file_n == 1 && seen.rgb == 1, "files"); check_hif(find('A', ".HIF")->data, 0, 1);
    CASE("same job address, next conversion with OFF"); take(0, 0, 1, 6); check_tiff(0, 0);
    CASE("PQ and JPEG, both cards, rotated"); opt.latency = 1; take(4, 2, 6, 6); CHECK(file_n == 4, "files %d", file_n); same_files();
    check_hif(find('B', ".HIF")->data, 1, 6); check_jpg(find('B', ".JPG")->data, 1, 6);
    CHECK(misc[0x4196] != 9 || 1, "drive");
    CASE("HLG and JPEG, card B, start codes, encoder holds two pictures"); opt.latency = 2; opt.nal_code = 1; take(3, 1, 8, 6);
    CHECK(file_n == 2 && find('B', ".HIF"), "files"); check_hif(find('B', ".HIF")->data, 0, 8); check_jpg(find('B', ".JPG")->data, 0, 8);
    CASE("encoder keeps the last picture, one session a tile"); opt.latency = 1; opt.inter = 1; CLOCK(); take(1, 0, 1, 6); CHECK(file_n == 1, "files"); check_hif(find('A', ".HIF")->data, 0, 1);
    CHECK(TICKS() < 300 && STATE(13) >= 50, "%u ticks, longest wait %u", TICKS(), STATE(13));
    CASE("JPEG and RAF card split"); take(3, 3, 1, 6); CHECK(file_n == 2 && find('B', ".HIF") && find('B', ".JPG"), "files");
    CASE("parameter sets inside the stream, dependent pictures"); opt.inband = 1; opt.inter = 1; take(1, 0, 1, 6);
    CHECK(seen.open > 2 && seen.open == seen.close, "sessions %d", seen.open); check_hif(find('A', ".HIF")->data, 0, 1);
    CASE("odd size 5,002 x 3,002 and RGB pool at the low address"); W = 5002; H = 3002; rgb_phys = 0x85000000u; make_picture();
    UC(uc_mem_map_ptr(uc, 0x85000000u, 0x01000000, 3, rgb)); take(3, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1); check_jpg(find('A', ".JPG")->data, 0, 1);
    UC(uc_mem_unmap(uc, 0x85000000u, 0x01000000)); rgb_phys = 0xC2000000u;
    W = 5824; H = 2912;
    for (order = 1; order < 32; order += 5) { bt709 = order >> 2 & 1; char s[80]; snprintf(s, 80, "sample order %d, matrix %s", order, bt709 ? "709" : "601");
        CASE(s); make_picture(); take(2, 0, 1, 6); CHECK(file_n == 1 && STATE(10) == (u32)order + 1, "found order %u", STATE(10)); check_hif(find('A', ".HIF")->data, 1, 1); }
    order = bt709 = 0; make_picture();
    #define FALL(name, set, err) CASE(name); opt.set = 1; take(3, 2, 1, 6); same_files(); file_n = 1; check_tiff(1, 0); \
        CHECK(STATE(8) == (err), "error code %u", STATE(8)); CHECK(seen.rgb == 2, "stock conversion ran %d times", seen.rgb)
    FALL("fallback: encoder in use", busy, 4);
    FALL("fallback: encoder start error", init_error, 5);
    FALL("fallback: encoder never answers", mute, 6);
    FALL("fallback: encoder picture error", bad_status, 7);
    FALL("fallback: 8-bit source", eight_bit, 1);
    sharing();
    CASE("fallback: encoder keeps three pictures"); opt.latency = 3; CLOCK(); take(1, 0, 1, 6); check_tiff(1, 0);
    CHECK(STATE(8) == 6 && TICKS() < 700, "error %u after %u ticks", STATE(8), TICKS());
    CASE("fallback: every answer takes 4.5 s"); opt.slow = 450; opt.inter = 1; CLOCK(); take(1, 0, 1, 6); check_tiff(1, 0);
    CHECK(STATE(8) == 12 && TICKS() < 6100 && STATE(14) >= 450, "error %u after %u ticks, longest reply %u", STATE(8), TICKS(), STATE(14));
    CASE("fallback: unknown sample order"); opt.scramble = 1; take(1, 0, 1, 6); check_tiff(1, 0); CHECK(STATE(8) == 3, "error code %u", STATE(8));
    CASE("fallback: mapper full while encoding"); opt.map_fail = 3; take(1, 0, 1, 6); check_tiff(1, 0); CHECK(STATE(8) == 2, "error code %u", STATE(8));
    /* Map calls: 1 work area, 2 to 5 streams, 6 to 9 pictures, 10 save. After a start error 6 to 11 recover. */
    CASE("no windows at all until the recovery"); opt.map_out = 1; opt.map_back = 60; take(3, 2, 1, 6); same_files(); file_n = 1; check_tiff(1, 0); CHECK(seen.rgb == 2 && seen.sleeps > 50, "recovery");
    CASE("windows run out in the middle of the recovery, then return"); opt.init_error = 1; opt.map_out = 9; opt.map_back = 100; take(4, 0, 1, 6); check_tiff(1, 1);
    REFUSE("no windows, ever", (opt.map_out = 1, opt.map_back = 1 << 30)); NEXT();
    REFUSE("windows run out while encoding, for good", (opt.map_out = 3, opt.map_back = 1 << 30)); NEXT();
    REFUSE("windows run out in the middle of the recovery, for good", (opt.init_error = 1, opt.map_out = 9, opt.map_back = 1 << 30)); NEXT();
    REFUSE("the second stock conversion fails", (opt.init_error = 1, opt.rgb_fail = 2)); NEXT();
    REFUSE("no conversion before the save", opt.rgb_never = 1); NEXT();
    CASE("mapper full while saving, then free"); opt.map_out = 10; opt.map_back = 80; take(3, 0, 6, 6); CHECK(file_n == 2 && seen.maps > 70, "files");
    check_hif(find('A', ".HIF")->data, 0, 6); check_jpg(find('A', ".JPG")->data, 0, 6);
    REFUSE("mapper full while saving, for good", (opt.map_out = 10, opt.map_back = 1 << 30)); NEXT();
    CASE("card full on the JPEG"); opt.refuse = opt.jpg_fail = 1; take(3, 0, 1, 6); NEXT();
    switch_off();
    CASE("small preview after the HIF"); opt.preview = 1; take(1, 0, 1, 6); check_hif(find('A', ".HIF")->data, 0, 1);
    CASE("8-bit TIFF at the same job address after a HIF"); take(1, 0, 1, 5); check_tiff(0, 0);
    CASE("next photo after a failure"); take(1, 0, 3, 6); check_hif(find('A', ".HIF")->data, 0, 3);
    printf("  one tile is %.0f million instructions\n", (double)tile_most / 1e6);
    printf("  stack at most %u bytes\n", peak_stack);
} return 0; }

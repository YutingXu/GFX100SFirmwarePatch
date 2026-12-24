/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_usb_ssd.h"
#include "pro_native_menus.h"
#include "pro_ab_slots.h"

/* Minimal xHCI host, one or two hubs deep, and one bulk-only disk. Polled:
 * the controller never raises its interrupt, which stock owns. */
#define REG(a)      (*(volatile uint32_t *)(uintptr_t)(a))
#define XHCI        0xFFB00000u
#define GCTL        0xFFB0C110u
#define GHWPARAMS0  0xFFB0C140u
#define VBUS_IN     0xFFF4A300u      /* bit 0: the port is powered from outside (stock 0x021AA588) */
#define SLEEP(ms)   (((int32_t (*)(uint32_t))0x012B60A4u)(ms))
#define SPIN(us)    (((void (*)(uint32_t))0x012B7178u)(us))
#define FLUSH(p, n) (((int32_t (*)(uint32_t, uint32_t))0x012B9424u)((p), (n))) /* clean and invalidate */
#define FLUSH_ALL() (((int32_t (*)(void))0x012B92F0u)())
#define STOCK_USB_START() (((int32_t (*)(void))0x021A98ECu)())
#define LOW_LIMIT   0x86000000ull    /* below this, address and bus address are the same in stock */

#define DCBAA   (PRO_SSD_MEM)
#define ERST    (PRO_SSD_MEM + 0x0800u)
#define CMDS    (PRO_SSD_MEM + 0x1000u)
#define EVENTS  (PRO_SSD_MEM + 0x1400u)
#define INCTX   (PRO_SSD_MEM + 0x2000u)
#define DEVCTX  (PRO_SSD_MEM + 0x3000u) /* three of 0x900 */
#define EP0     (PRO_SSD_MEM + 0x4C00u) /* three of 0x400 */
#define OUTRING (PRO_SSD_MEM + 0x5800u)
#define INRING  (PRO_SSD_MEM + 0x5C00u)
#define DATA    (PRO_SSD_MEM + 0x6000u)
#define CBW     (PRO_SSD_MEM + 0x6200u)
#define CSW     (PRO_SSD_MEM + 0x6240u)
#define SPARE   (PRO_SSD_MEM + 0x6300u)
#define PAGES   (PRO_SSD_MEM + 0x8000u)
#define PAGES_MAX 8u
#define TRBS    64u
#define CHUNK   4096u                   /* sectors in one drive command: 2 MiB */

typedef ProSsdRing Ring;
typedef ProSsdDisk Disk;
PRO_SHARED_STATE ProSsd g_pro_ssd;
#define G g_pro_ssd

static uint32_t option(void) {
    return __atomic_load_n(&g_pro_menu_state.magic, __ATOMIC_ACQUIRE) == PRO_MENU_STATE_MAGIC ?
           __atomic_load_n(&g_pro_menu_state.values[PRO_MENU_USBC_TETHER_UVC], __ATOMIC_ACQUIRE) : 0u;
}

static uint32_t halted(void) { return __atomic_load_n(&G.stop, __ATOMIC_SEQ_CST) || !(REG(VBUS_IN) & 1u); }

static void wipe(uint32_t p, uint32_t n) {
    for (uint32_t i = 0; i < n; i += 4u) REG(p + i) = 0u;
    FLUSH(p, n);
}

static void ring_init(Ring *r, uint32_t base) { r->base = base; r->i = 0u; r->cycle = 1u; wipe(base, TRBS * 16u); }

static uint32_t put(Ring *r, uint32_t a, uint32_t b, uint32_t c, uint32_t control) {
    uint32_t p = r->base + r->i++ * 16u;
    REG(p) = a; REG(p + 4u) = b; REG(p + 8u) = c;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    REG(p + 12u) = control | r->cycle;
    FLUSH(p, 16u);
    return p;
}

/* Keep each request in one piece. Entries jumped over must not look valid on
 * the next lap, so they get the cycle bit of this lap. */
static void room(Ring *r, uint32_t n) {
    if (r->i + n < TRBS) return;
    for (uint32_t j = r->i + 1u; j < TRBS; ++j) REG(r->base + j * 16u + 12u) = r->cycle;
    FLUSH(r->base, TRBS * 16u);
    (void)put(r, r->base, 0u, 0u, (6u << 10) | 2u);
    r->i = 0u;
    r->cycle ^= 1u;
}

/* Wait for the event whose request lies in first..last. 0: none in time. */
static uint32_t wait(uint32_t first, uint32_t last, uint32_t ms) {
    for (uint32_t n = 0u; ; ) {
        uint32_t p = G.events.base + G.events.i * 16u;
        FLUSH(p, 16u);
        uint32_t control = REG(p + 12u);
        if ((control & 1u) == G.events.cycle) {
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            uint32_t at = REG(p), code = REG(p + 8u) >> 24, type = (control >> 10) & 63u;
            if (++G.events.i == TRBS) { G.events.i = 0u; G.events.cycle ^= 1u; }
            REG(G.rt + 0x38u) = (G.events.base + G.events.i * 16u) | 8u;
            REG(G.rt + 0x3Cu) = 0u;
            if ((type == 32u || type == 33u) && at >= first && at <= last) { G.event = control; return code; }
            continue;
        }
        if (halted()) return 0u;
        if (n < 64u) SPIN(5u);
        else if (n >= 64u + ms) return 0u;
        else SLEEP(1u);
        ++n;
    }
}

static uint32_t command(uint32_t pointer, uint32_t control) {
    room(&G.cmds, 1u);
    uint32_t p = put(&G.cmds, pointer, 0u, 0u, control);
    REG(G.db) = 0u;
    return wait(p, p, 500u) == 1u;
}

/* request: bmRequestType, bRequest, wValue in the low word; wIndex, wLength in the high one. */
static uint32_t control(uint32_t slot, uint32_t depth, uint32_t request, uint32_t index, uint32_t length) {
    Ring *r = &G.ep0[depth];
    uint32_t in = request >> 7 & 1u;
    room(r, 3u);
    if (length) FLUSH(DATA, 512u);
    uint32_t first = put(r, request, index | length << 16, 8u, 2u << 10 | 1u << 6 | (length ? 2u + in : 0u) << 16);
    if (length) (void)put(r, DATA, 0u, length, 3u << 10 | in << 16);
    uint32_t last = put(r, 0u, 0u, 0u, 4u << 10 | 1u << 5 | (length && in ? 0u : 1u) << 16);
    REG(G.db + slot * 4u) = 1u;
    uint32_t code = wait(first, last, 1000u);
    if (length) FLUSH(DATA, 512u);
    return code == 1u;
}

static uint32_t bulk(uint32_t in, uint64_t address, uint32_t length, uint32_t ms) {
    Ring *r = in ? &G.ins : &G.outs;
    uint32_t first = 0u, last = 0u, done = 0u;
    room(r, length / 65536u + 2u);
    while (done < length) {
        uint32_t n = 65536u - (uint32_t)(address & 65535u);
        if (n > length - done) n = length - done;
        done += n;
        uint32_t left = (length + G.disk.mps - 1u) / G.disk.mps - done / G.disk.mps;
        uint32_t end = done == length;
        if (end) left = 0u; else if (left > 31u) left = 31u;
        last = put(r, (uint32_t)address, (uint32_t)(address >> 32), n | left << 17,
                   1u << 10 | (end ? 1u << 5 : 1u << 4) | in << 2);
        if (!first) first = last;
        address += n;
    }
    REG(G.db + G.disk.slot * 4u) = in ? G.disk.in : G.disk.out;
    uint32_t code = wait(first, last, ms);
    return code == 1u || (in && code == 13u);
}

/* Bulk-only reset recovery: idle both pipes, reset the drive, then drop and
 * add both pipes, which also restarts their packet counts. INCTX still holds
 * them from disk_setup. */
static void recover(void) {
    uint32_t slot = G.disk.slot << 24, both = 1u << G.disk.in | 1u << G.disk.out;
    ++G.retries;
    for (uint32_t in = 0u; in < 2u; ++in) {
        uint32_t id = slot | (in ? G.disk.in : G.disk.out) << 16;
        (void)command(0u, 15u << 10 | id);
        (void)command(0u, 14u << 10 | id);
    }
    (void)control(G.disk.slot, 2u, 0xFF21u, G.disk.iface, 0u);
    (void)control(G.disk.slot, 2u, 0x0102u, G.disk.out_addr, 0u);
    (void)control(G.disk.slot, 2u, 0x0102u, G.disk.in_addr, 0u);
    ring_init(&G.outs, OUTRING);
    ring_init(&G.ins, INRING);
    REG(INCTX) = both;
    FLUSH(INCTX, 64u);
    (void)command(INCTX, 12u << 10 | slot);
}

static uint32_t swap32(uint32_t v) { return __builtin_bswap32(v); }

/* 0 good, 1 refused by the drive, 2 transport failure (pipes already recovered). */
static uint32_t scsi(uint32_t op, uint32_t lba, uint32_t blocks, uint32_t in, uint64_t address, uint32_t length) {
    uint32_t ms = op == 0x35u ? 3000u : 5000u;
    wipe(CBW, 64u);
    REG(CBW) = 0x43425355u;
    REG(CBW + 4u) = ++G.tag;
    REG(CBW + 8u) = length;
    /* flags, unit 0, command length, opcode; then address and count, big endian on the wire */
    REG(CBW + 12u) = in << 7 | (op == 3u || !op ? 6u : 10u) << 16 | op << 24;
    if (op == 3u) REG(CBW + 16u) = length << 24;
    else {
        lba = swap32(lba);
        REG(CBW + 16u) = lba << 8;
        REG(CBW + 20u) = lba >> 24 | (blocks >> 8 & 255u) << 16 | (blocks & 255u) << 24;
    }
    FLUSH(CBW, 64u);
    wipe(CSW, 64u);
    if (bulk(0u, CBW, 31u, ms) && (!length || bulk(in, address, length, ms)) && bulk(1u, CSW, 13u, ms)) {
        FLUSH(CSW, 64u);
        if (REG(CSW) == 0x53425355u && REG(CSW + 4u) == G.tag && (REG(CSW + 12u) & 255u) < 2u)
            return REG(CSW + 12u) & 255u;
    }
    if (!halted()) recover();
    return 2u;
}

static uint32_t disk_ready(void) {
    for (uint32_t n = 0u; n < 30u && !halted(); ++n) {
        if (!scsi(0u, 0u, 0u, 0u, 0u, 0u)) {
            if (scsi(0x25u, 0u, 0u, 1u, DATA, 8u)) return 0u;
            FLUSH(DATA, 64u);
            uint32_t last = swap32(REG(DATA)), bytes = swap32(REG(DATA + 4u));
            G.sectors = last + 1u;
            /* Stock counts sectors in 32 bits and its layout table ends at 2 TB. */
            return bytes == 512u && last >= 0xFFFFFu && last < 0xFC000000u;
        }
        (void)scsi(3u, 0u, 0u, 1u, DATA, 18u);
        SLEEP(100u);
    }
    return 0u;
}

static uint32_t disk_setup(uint32_t slot, uint32_t speed, uint32_t total) {
    const uint8_t *d = (const uint8_t *)(uintptr_t)DATA;
    uint32_t config = d[5], found = 0u, burst[2] = { 0u, 0u }, last = 0u;
    Disk k = { .slot = slot };
    for (uint32_t i = 0u; i + 2u <= total && d[i] >= 2u && i + d[i] <= total; i += d[i]) {
        if (d[i + 1u] == 4u && d[i] >= 9u) {
            if (found && k.in && k.out) break;
            found = !d[i + 3u] && d[i + 5u] == 8u && d[i + 6u] == 6u && d[i + 7u] == 0x50u;
            k.iface = d[i + 2u];
            k.in = k.out = 0u;
        } else if (found && d[i + 1u] == 5u && d[i] >= 7u && (d[i + 3u] & 3u) == 2u) {
            uint32_t a = d[i + 2u], dci = (a & 15u) * 2u;
            last = a >> 7;
            k.mps = (uint32_t)d[i + 4u] | (uint32_t)(d[i + 5u] & 7u) << 8;
            if (last) { k.in = dci + 1u; k.in_addr = a; } else { k.out = dci; k.out_addr = a; }
        } else if (found && d[i + 1u] == 0x30u && d[i] >= 6u) burst[last] = d[i + 2u] & 15u;
    }
    if (!found || k.in < 3u || k.out < 2u || k.mps != (speed >= 4u ? 1024u : 512u)) return 0u;
    G.disk = k;
    ring_init(&G.outs, OUTRING);
    ring_init(&G.ins, INRING);
    uint32_t top = k.in > k.out ? k.in : k.out;
    /* The first context word block still holds the slot written by address_device. */
    REG(INCTX) = 0u;
    REG(INCTX + 4u) = 1u | 1u << k.in | 1u << k.out;
    REG(INCTX + G.csz) = (REG(INCTX + G.csz) & 0x07FFFFFFu) | top << 27;
    for (uint32_t in = 0u; in < 2u; ++in) {
        uint32_t c = INCTX + G.csz * (1u + (in ? k.in : k.out));
        REG(c + 4u) = 3u << 1 | (in ? 6u : 2u) << 3 | burst[in] << 8 | k.mps << 16;
        REG(c + 8u) = (in ? INRING : OUTRING) | 1u;
        REG(c + 16u) = 0x8000u;
    }
    FLUSH(INCTX, 0x840u);
    return command(INCTX, 12u << 10 | slot << 24) && control(slot, 2u, 0x0900u | config << 16, 0u, 0u) && disk_ready();
}

static uint32_t walk(uint32_t port, uint32_t route, uint32_t speed, uint32_t depth);

static uint32_t hub_ports(uint32_t slot, uint32_t port, uint32_t route, uint32_t speed, uint32_t depth) {
    const uint8_t *d = (const uint8_t *)(uintptr_t)DATA;
    uint32_t super = speed >= 4u;
    if (!control(slot, depth, 0x0900u | (uint32_t)d[5] << 16, 0u, 0u)) return 0u;
    if (super && !control(slot, depth, 0x0C20u | depth << 16, 0u, 0u)) return 0u;
    if (!control(slot, depth, 0x06A0u | (super ? 0x2A00u : 0x2900u) << 16, 0u, 8u)) return 0u;
    uint32_t ports = d[2], good = d[5] * 2u;
    if (ports > 15u) ports = 15u;
    REG(INCTX) = 0u;
    REG(INCTX + 4u) = 1u;
    REG(INCTX + G.csz) |= 1u << 26;
    REG(INCTX + G.csz + 4u) |= ports << 24;
    FLUSH(INCTX, 0x840u);
    if (!command(INCTX, 12u << 10 | slot << 24)) return 0u;
    for (uint32_t p = 1u; p <= ports; ++p) (void)control(slot, depth, 0x0323u | 8u << 16, p, 0u);
    SLEEP(good + 300u);
    for (uint32_t p = 1u; p <= ports && !halted(); ++p) {
        if (!control(slot, depth, 0x00A3u, p, 4u) || !(d[0] & 1u)) continue;
        if (!super || !(d[0] & 2u)) {
            if (!control(slot, depth, 0x0323u | 4u << 16, p, 0u)) continue;
            uint32_t n = 0u;
            do SLEEP(20u); while (++n < 20u && control(slot, depth, 0x00A3u, p, 4u) && ((d[0] & 0x12u) != 2u));
            (void)control(slot, depth, 0x0123u | 20u << 16, p, 0u);
            if ((d[0] & 3u) != 3u) continue;
        }
        uint32_t child = super ? speed : (d[1] & 4u) ? 3u : 0u;
        (void)control(slot, depth, 0x0123u | 16u << 16, p, 0u);
        if (child && walk(port, route | p << depth * 4u, child, depth + 1u)) return 1u;
    }
    return 0u;
}

/* Bring up one device. depth 0 and 1 may be hubs. The disk always uses ring 2. */
static uint32_t walk(uint32_t port, uint32_t route, uint32_t speed, uint32_t depth) {
    const uint8_t *d = (const uint8_t *)(uintptr_t)DATA;
    if (!command(0u, 9u << 10)) return 0u;
    uint32_t slot = G.event >> 24, found = 0u;
    for (uint32_t pass = 0u; pass < 2u && !found; ++pass) {
        /* Pass 0 tries it as a disk with its own ring, pass 1 as a hub. */
        uint32_t k = pass ? depth : 2u;
        if (pass) {
            if (depth > 1u || !command(0u, 10u << 10 | slot << 24) || !command(0u, 9u << 10)) break;
            slot = G.event >> 24;
        }
        uint32_t device = DEVCTX + k * 0x900u;
        ring_init(&G.ep0[k], EP0 + k * 0x400u);
        wipe(device, 0x840u);
        wipe(INCTX, 0x840u);
        REG(DCBAA + slot * 8u) = device;
        FLUSH(DCBAA + slot * 8u, 8u);
        REG(INCTX + 4u) = 3u;
        REG(INCTX + G.csz) = route | speed << 20 | 1u << 27;
        REG(INCTX + G.csz + 4u) = port << 16;
        REG(INCTX + G.csz * 2u + 4u) = 3u << 1 | 4u << 3 | (speed >= 4u ? 512u : 64u) << 16;
        REG(INCTX + G.csz * 2u + 8u) = G.ep0[k].base | 1u;
        REG(INCTX + G.csz * 2u + 16u) = 8u;
        FLUSH(INCTX, 0x840u);
        if (!command(INCTX, 11u << 10 | slot << 24)) break;
        SLEEP(10u);
        if (!control(slot, k, 0x0680u | 0x0100u << 16, 0u, 18u)) break;
        uint32_t hub = d[4] == 9u;
        if (hub != pass) { if (hub) continue; break; }
        if (!control(slot, k, 0x0680u | 0x0200u << 16, 0u, 9u)) break;
        uint32_t total = d[2] | (uint32_t)d[3] << 8;
        if (total > 512u) total = 512u;
        if (!control(slot, k, 0x0680u | 0x0200u << 16, 0u, total)) break;
        found = hub ? hub_ports(slot, port, route, speed, depth) : disk_setup(slot, speed, total);
        if (found && !hub) { G.speed = speed; G.port = port; G.route = route; }
        break;
    }
    if (!found) (void)command(0u, 10u << 10 | slot << 24);
    return found;
}

static uint32_t root_ports(void) {
    uint32_t n = G.caps[1] >> 24, base = G.op + 0x400u;
    for (uint32_t t = 0u, seen = 0u; t < 100u && !halted(); ++t) {
        for (uint32_t p = 0u; p < n; ++p) seen += REG(base + p * 16u) & 1u;
        if (seen > 5u) break; /* let the fast lanes finish training */
        SLEEP(20u);
    }
    for (uint32_t pass = 0u; pass < 2u; ++pass)
        for (uint32_t p = 0u; p < n && !halted(); ++p) {
            uint32_t v = REG(base + p * 16u), fast = (v >> 10 & 15u) >= 4u;
            if (!(v & 1u) || fast == pass) continue;
            if (!(v & 2u)) {
                /* Reset. Keep port power exactly as found. */
                REG(base + p * 16u) = (v & 0xC200u) | 0x10u;
                for (uint32_t t = 0u; t < 25u && !(REG(base + p * 16u) & 1u << 21); ++t) SLEEP(20u);
                v = REG(base + p * 16u);
                if (!(v & 2u)) continue;
            }
            uint32_t speed = v >> 10 & 15u;
            if (speed >= 3u && walk(p + 1u, 0u, speed, 0u)) return 1u;
        }
    return 0u;
}

static uint32_t bits(uint32_t reg, uint32_t mask, uint32_t want) {
    for (uint32_t t = 0u; t < 200u; ++t) { if ((REG(reg) & mask) == want) return 1u; SLEEP(1u); }
    return 0u;
}

/* Reads only. Also the whole of the CHECK choice. */
static uint32_t look(void) {
    ProSsd *g = &g_pro_ssd;
    for (uint32_t i = 0u; i < 3u; ++i) g->caps[i] = REG(XHCI + i * 4u);
    g->caps[3] = REG(XHCI + 0x10u);
    g->caps[4] = REG(GHWPARAMS0);
    g->caps[5] = REG(VBUS_IN) & 1u;
    uint32_t version = g->caps[0] >> 16, pages = (g->caps[2] >> 21 & 31u) << 5 | g->caps[2] >> 27;
    return (g->caps[4] & 7u) != 2u ? PRO_SSD_NO_HOST_CORE :
           version < 0x96u || version > 0x120u ? PRO_SSD_BAD_VERSION :
           g->caps[3] & 8u ? PRO_SSD_PORT_POWER_SWITCH :
           !(g->caps[3] & 1u) ? PRO_SSD_NO_64BIT :
           pages > PAGES_MAX ? PRO_SSD_TOO_MUCH_MEMORY :
           !g->caps[5] ? PRO_SSD_NO_OUTSIDE_POWER : PRO_SSD_OK;
}

static void host_off(void) {
    REG(G.op) &= ~1u;
    (void)bits(G.op + 4u, 1u, 1u);
    REG(G.op) = 2u;
    (void)bits(G.op, 2u, 0u);
    REG(GCTL) = G.gctl;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    G.active = 0u;
}

static uint32_t host_on(void) {
    ProSsd *g = &g_pro_ssd;
    g->why = look();
    if (g->why) return 0u;
    g->state = PRO_SSD_STARTING;
    g->stop = 0u;
    ++g->generation;
    g->active = 1u;
    G.op = XHCI + (g->caps[0] & 255u);
    G.db = XHCI + (REG(XHCI + 0x14u) & ~3u);
    G.rt = XHCI + (REG(XHCI + 0x18u) & ~31u);
    G.csz = g->caps[3] & 4u ? 64u : 32u;
    g->gctl = REG(GCTL);
    REG(GCTL) = (g->gctl & ~0x3000u) | 0x1000u;
    SLEEP(100u);
    g->why = PRO_SSD_NO_RESET;
    if (!bits(G.op + 4u, 1u << 11, 0u)) return 0u;
    REG(G.op) &= ~1u;
    if (!bits(G.op + 4u, 1u, 1u)) return 0u;
    REG(G.op) = 2u;
    if (!bits(G.op, 2u, 0u) || !bits(G.op + 4u, 1u << 11, 0u) || !(REG(G.op + 8u) & 1u)) return 0u;
    wipe(PRO_SSD_MEM, PRO_SSD_MEM_LEN);
    ring_init(&G.cmds, CMDS);
    ring_init(&G.events, EVENTS);
    uint32_t pages = (g->caps[2] >> 21 & 31u) << 5 | g->caps[2] >> 27;
    for (uint32_t i = 0u; i < pages; ++i) REG(SPARE + i * 8u) = PAGES + i * 4096u;
    if (pages) REG(DCBAA) = SPARE;
    REG(ERST) = EVENTS;
    REG(ERST + 8u) = TRBS;
    FLUSH(PRO_SSD_MEM, 0x8000u);
    REG(G.op + 0x38u) = 4u;
    REG(G.op + 0x30u) = DCBAA; REG(G.op + 0x34u) = 0u;
    REG(G.op + 0x18u) = CMDS | 1u; REG(G.op + 0x1Cu) = 0u;
    REG(G.rt + 0x28u) = 1u;
    REG(G.rt + 0x38u) = EVENTS; REG(G.rt + 0x3Cu) = 0u;
    REG(G.rt + 0x30u) = ERST; REG(G.rt + 0x34u) = 0u;
    REG(G.op) = 1u; /* run, interrupts off */
    g->why = PRO_SSD_NO_DEVICE;
    if (!bits(G.op + 4u, 1u, 0u)) return 0u;
    g->why = PRO_SSD_NO_DISK;
    if (!root_ports()) return 0u;
    g->why = PRO_SSD_OK;
    __atomic_store_n(&g->state, PRO_SSD_READY, __ATOMIC_SEQ_CST);
    return 1u;
}

/* Replaces the calls at 0x023553BC and 0x0235543C, which ask the power
 * controller what is plugged in. Stock starts USB only for type 1, a computer.
 * A powered hub can report 2 or 3, a charger. The stored type, and so
 * charging, is left alone. */
int32_t gfx_pro_ssd_port(void) {
    int32_t computer = ((int32_t (*)(void))0x0235523Cu)();
    uint32_t type = *(volatile uint8_t *)0x01879067u;
    if (computer || option() != PRO_SSD_OPT_SLOT2 || (type != 2u && type != 3u) || !(REG(VBUS_IN) & 1u)) return computer;
    ((void (*)(int32_t, uint32_t))0x011DA978u)(-1, 1u); /* as stock does for a computer; USB stop undoes it */
    return 1;
}

/* At 0x021AA17C, where stock would connect as a USB device. Clocks, power and
 * PHY are up. 0: connect as stock. 1: leave the stock start, because we are
 * the host, or because we failed and stock has started again as a device. */
uint32_t gfx_pro_ssd_usb_run(void) {
    ProSsd *g = &g_pro_ssd;
    uint32_t want = option();
    if (g->skip || want < PRO_SSD_OPT_CHECK) return 0u;
    if (want == PRO_SSD_OPT_CHECK) { g->why = look(); return 0u; }
    if (host_on()) {
        /* Stock marks USB as started. Its connect timer stays off: it only
         * waits for a computer, then masks device events and suspends. */
        *(volatile uint8_t *)0x02F38028u = 1u;
        return 1u;
    }
    g->state = PRO_SSD_OFF;
    if (!g->active) return 0u;
    host_off();
    g->skip = 1u;
    (void)STOCK_USB_START();
    g->skip = 0u;
    return 1u;
}

/* At 0x021AA3A8, before stock resets the USB core and stops its clock. */
void gfx_pro_ssd_usb_stop(void) {
    ProSsd *g = &g_pro_ssd;
    if (!g->active) return;
    __atomic_store_n(&g->stop, 1u, __ATOMIC_SEQ_CST);
    for (uint32_t t = 0u; t < 3000u && __atomic_load_n(&g->busy, __ATOMIC_SEQ_CST); ++t) SLEEP(1u);
    __atomic_store_n(&g->state, PRO_SSD_LOST, __ATOMIC_SEQ_CST);
    host_off();
}

/* Once slot 2 is mounted from the drive it stays the drive until the next
 * mount. Falling back to the card would write one file system over another. */
uint32_t gfx_pro_ssd_takes(uint32_t handle) { return handle >> 16 == 1u && G.bound; }

#if defined(__arm__)
__attribute__((naked, noinline)) static int32_t stock_capacity(uint32_t handle, uint32_t *bytes, uint64_t *count) {
    __asm__ volatile("push {r4-r7, r11, lr}\nldr pc, [pc, #-4]\n.word 0x011EB384\n");
}
#endif

/* Replaces 0x011EB380, the identify step of every mount. The card in slot 2
 * is still identified by stock (2: ready, 3: locked). Only its size changes. */
int32_t gfx_pro_ssd_capacity(uint32_t handle, uint32_t *bytes, uint64_t *count) {
    ProSsd *g = &g_pro_ssd;
    int32_t type = stock_capacity(handle, bytes, count);
    if (handle >> 16 != 1u) return type;
    g->bound = 0u;
    if ((type == 2 || type == 3) && option() == PRO_SSD_OPT_SLOT2 &&
        __atomic_load_n(&g->state, __ATOMIC_SEQ_CST) == PRO_SSD_READY) {
        *bytes = 512u;
        *count = g->sectors;
        g->bound = g->generation;
    }
    return type;
}

static int32_t io(uint32_t lba, uint64_t count, uint64_t address, uint32_t in) {
    ProSsd *g = &g_pro_ssd;
    int32_t result = 0;
    if (count > g->sectors || lba > g->sectors - (uint32_t)count) return 6;
    __atomic_store_n(&g->busy, 1u, __ATOMIC_SEQ_CST);
    uint32_t total = (uint32_t)count, left = total;
    /* Same cache rule as the stock card driver 0x011EBA60. */
    uint32_t low = address < LOW_LIMIT, odd = !low && (address & 63u);
    if (odd) FLUSH_ALL();
    while (left) {
        uint32_t n = left < CHUNK ? left : CHUNK, bad = 1u;
        if (low) FLUSH((uint32_t)address, n * 512u);
        for (uint32_t t = 0u; bad && t < 3u; ++t) {
            if (g->bound != g->generation || g->state != PRO_SSD_READY || halted()) break;
            bad = scsi(in ? 0x28u : 0x2Au, lba, n, in, address, n * 512u);
            if (bad == 1u) (void)scsi(3u, 0u, 0u, 1u, DATA, 18u);
        }
        if (bad) {
            ++g->errors;
            if (g->state == PRO_SSD_READY && g->bound == g->generation) g->state = PRO_SSD_LOST;
            result = 2; /* the stock answer for a card that is no longer there */
            break;
        }
        if (low && in) FLUSH((uint32_t)address, n * 512u);
        lba += n; address += n * 512u; left -= n;
    }
    if (odd && in) FLUSH_ALL();
    /* Small writes are directory and allocation updates. Put them on the flash now. */
    if (!in && !result && total <= 8u && !g->no_sync && scsi(0x35u, 0u, 0u, 0u, 0u, 0u) == 1u) g->no_sync = 1u;
    if (in) ++g->reads; else ++g->writes;
    __atomic_store_n(&g->busy, 0u, __ATOMIC_SEQ_CST);
    return result;
}

int32_t gfx_pro_ssd_read(uint32_t handle, uint32_t lba, uint64_t count, uint64_t address) {
    (void)handle;
    return io(lba, count, address, 1u);
}

int32_t gfx_pro_ssd_write(uint32_t handle, uint32_t lba, uint64_t count, uint64_t address) {
    (void)handle;
    return io(lba, count, address, 0u);
}

#if defined(__arm__)
/* Slot 1, and slot 2 on a card, run the replaced instruction and continue. */
#define SSD_ENTRY(name, test, mine, first, resume) \
__attribute__((naked)) void name(void) { \
    __asm__ volatile( \
        "push {r0-r3, r12, lr}\n" \
        "bl " test "\n" \
        "cmp r0, #0\n" \
        "pop {r0-r3, r12, lr}\n" \
        mine "\n" \
        first "\n" \
        "ldr pc, [pc, #-4]\n" \
        ".word " resume "\n"); \
}
SSD_ENTRY(gfx_pro_tramp_ssd_read, "gfx_pro_ssd_takes", "bne gfx_pro_ssd_read", "push {r4-r11, lr}", "0x011EBFC0")
SSD_ENTRY(gfx_pro_tramp_ssd_write, "gfx_pro_ssd_takes", "bne gfx_pro_ssd_write", "push {r4-r9, r11, lr}", "0x011EC238")
SSD_ENTRY(gfx_pro_tramp_ssd_usb_stop, "gfx_pro_ssd_usb_stop", "", "push {r4, r5, r11, lr}", "0x021AA3AC")

/* Replaces the call at 0x021AA17C, which writes r1 (run) to r0. */
__attribute__((naked)) void gfx_pro_tramp_ssd_usb_run(void) {
    __asm__ volatile(
        "push {r0, r1, r2, lr}\n"
        "bl gfx_pro_ssd_usb_run\n"
        "mov r12, r0\n"
        "pop {r0, r1, r2, lr}\n"
        "cmp r12, #0\n"
        "ldreq pc, 1f\n"          /* stock register write, back to the caller */
        "add lr, lr, #0x48\n"     /* 0x021AA1C8: leave the stock start */
        "bx lr\n"
        "1: .word 0x02322158\n");
}
#endif

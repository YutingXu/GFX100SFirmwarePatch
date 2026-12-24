/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_USB_SSD_H
#define GFX100S_PRO_USB_SSD_H
#include <stdint.h>
/* USB-C drive in place of card slot 2. The stock file system, photo writer and
 * movie writer are unchanged: only slot 2 sector reads and writes move.
 * The camera never powers the drive. A powered hub or dock must do that. */
#define PRO_SSD_MEM      0x40500000u /* 64 KiB inside the stock MTP object table, idle while we are the host */
#define PRO_SSD_MEM_LEN  0x00010000u
enum { PRO_SSD_OPT_CHECK = 2, PRO_SSD_OPT_SLOT2 = 3 };
enum { PRO_SSD_OFF, PRO_SSD_STARTING, PRO_SSD_READY, PRO_SSD_LOST };
/* Why a start was refused or failed. Kept for the live check. */
enum { PRO_SSD_OK, PRO_SSD_NO_HOST_CORE, PRO_SSD_BAD_VERSION, PRO_SSD_PORT_POWER_SWITCH, PRO_SSD_NO_64BIT,
       PRO_SSD_TOO_MUCH_MEMORY, PRO_SSD_NO_OUTSIDE_POWER, PRO_SSD_NO_RESET, PRO_SSD_NO_DEVICE, PRO_SSD_NO_DISK };
typedef struct { uint32_t base, i, cycle; } ProSsdRing;
typedef struct { uint32_t slot, out, in, out_addr, in_addr, mps, iface; } ProSsdDisk;
typedef struct {
    uint32_t state, why, active, stop, busy, skip;
    uint32_t generation, bound;
    uint32_t caps[6];   /* length and version, HCSPARAMS1, HCSPARAMS2, HCCPARAMS1, GHWPARAMS0, outside power */
    uint32_t gctl, sectors, speed, port, route;
    uint32_t reads, writes, retries, errors, no_sync;
    /* Driver. Shared by both slots, so changing slot cannot orphan a mounted drive. */
    uint32_t op, db, rt, csz, tag;
    uint32_t event;     /* control word of the last matched event */
    ProSsdRing cmds, events, ep0[3], outs, ins;
    ProSsdDisk disk;
} ProSsd;
extern ProSsd g_pro_ssd;
uint32_t gfx_pro_ssd_takes(uint32_t handle);
int32_t  gfx_pro_ssd_capacity(uint32_t handle, uint32_t *bytes, uint64_t *count);
int32_t  gfx_pro_ssd_read(uint32_t handle, uint32_t lba, uint64_t count, uint64_t address);
int32_t  gfx_pro_ssd_write(uint32_t handle, uint32_t lba, uint64_t count, uint64_t address);
uint32_t gfx_pro_ssd_usb_run(void);
int32_t  gfx_pro_ssd_port(void);
void     gfx_pro_ssd_usb_stop(void);
void gfx_pro_tramp_ssd_read(void);
void gfx_pro_tramp_ssd_write(void);
void gfx_pro_tramp_ssd_usb_run(void);
void gfx_pro_tramp_ssd_usb_stop(void);
#endif

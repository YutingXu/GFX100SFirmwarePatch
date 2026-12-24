# USB-C movie recording on the GFX100S

**Release 0.2 has no SSD recording.** The driver is in the source but in no build: its working memory at 0x40500000 is also used by the camera while shooting, so the build refuses it until that is fixed. No drive has been connected to a camera yet. Stock 2.13 has no USB host, drive, UAS or port-power code, so [pro_usb_ssd.c](../payload/src/pro_usb_ssd.c) supplies the host and drive driver. The stock file system, photo writer and movie writer stay in place. Only the sector reads and writes of card slot 2 move to the drive.

## Using a drive (not in 0.2)

You need a powered USB-C hub or dock that feeds the camera, a drive with 512-byte sectors between 512 MB and 2 TB, and any card in slot 2. The card only keeps the slot open. Nothing is written to it while the drive is in use.

1. Choose **CONNECTION SETTING → USB-C MODE → CHECK**, then plug in the cable. CHECK only reads what the USB controller supports.
2. Choose **SSD**, then plug the powered hub in again.
3. Open and close the card door so slot 2 is read again. It now shows the size of the drive. Format it as slot 2 if needed. That erases the drive.
4. To stop, choose **OFF** and unplug. The port goes back to normal computer use. Then open and close the card door.

The camera never puts power on the port. It refuses to start unless outside power is present. If the drive is lost, slot 2 reports a missing card. It never falls back to the card in the slot, because that would mix two file systems.

## Bandwidth

The [GFX100S specifications](https://www.fujifilm-x.com/global/products/cameras/gfx100s/) list USB 3.2 Gen 1×1 and UHS-II. At 5 Gb/s, [USB 3.2 §4.4.11](https://e2e.ti.com/cfs-file/__key/communityserver-discussions-components-files/138/USB-3.2-Revision-1.1.pdf#page=80) gives 500 MB/s after line coding and at most about 450 MB/s after protocol overhead. [UHS-II](https://www.sdcard.org/developers/sd-standard-overview/bus-speed-default-speed-high-speed-uhs-sd-express/) peaks at 312 MB/s per bus in half duplex. Neither figure measures sustained writes on this body.

Stock 400 Mb/s video needs 50 MB/s. The experimental 720 Mb/s target needs 90 MB/s before audio, container overhead and bitrate variation. That already consumes the [V90 minimum](https://www.sdcard.org/developers/sd-standard-overview/speed-class/). A 100 ms write stall at that rate queues 9 MB of video alone.

## Can the camera act as a USB host?

Seven paired reads across multiple boots of a GFX100S running 2.13 gave identical results. The [DWC3 register definitions](https://github.com/torvalds/linux/blob/master/drivers/usb/dwc3/core.h) give the two fields different meanings.

| Field | Readback | Interpretation |
|---|---|---|
| GHWPARAMS0[1:0] at 0xFFB0C140 | 0x4020404A | 2 means the controller implements both host and device logic |
| GCTL[13:12] at 0xFFB0C110 | 0x30D82000 | 2 means the camera was configured as a device on the diagnostic cable |

[Fujifilm's OTG instructions](https://fujifilm-dsc.com/en/manual/gfx100s/connections/computer/) require the **phone** to support OTG. They establish no camera-host capability. The [USB power supply setting](https://fujifilm-dsc.com/en-int/manual/gfx100s/menu_setup/connection_setting/) controls incoming power.

### Bench tests before trusting it with a clip

1. Disconnect the diagnostic host. With a USB-C protocol analyzer and a known low-power peripheral, check the CC pins for source advertisement and VBUS for 5 V. Look for the camera initiating a USB reset, reading descriptors and assigning an address. Power alone does not demonstrate enumeration.
2. Separately try a powered dock that supports a [USB PD data-role swap](https://www.ti.com/lit/wp/slyy109b/slyy109b.pdf#page=3). Check for a negotiated swap followed by enumeration. This could allow the camera to draw power while hosting data. A powered hub alone cannot guarantee a swap. Failure to enumerate under stock firmware leaves board capability unresolved.
3. Only after enumeration, verify mass storage reads, then filesystem writes to a scratch drive. Check sustained rates, write stalls, clean movie finalization, and removal during recording before enabling a recorder. The one-second stock SD control measured 423.21 Mb/s of video (52.9 MB/s). It does not measure USB write performance.

### Keeping diagnostics during a cable swap

The optional **CONNECTION SETTING → USB-C DIAGNOSTICS** menu works without a computer. It defaults to **OFF**. The Live View panel and log have passed ARM emulation. A cable swap on the camera is still pending.

```sh
python3 patch.py --input /path/to/FWUP0026.DAT --profile full --usb-diagnostics --output build/usb-diagnostics
python3 verify.py build/usb-diagnostics
```

1. **Control run with the Mac.** Leave USB-C MODE off, stop transfers and use an idle camera. Choose **ARM TEST** and exit the menus to Live View. Confirm ARMED. Disconnect and reconnect the same Mac cable without restarting the camera. If the menu is unavailable while tethered, arm before connecting the Mac. Check for disconnect, bus reset or connect done and a retained count. Choose **HOLD LOG** and photograph the panel. Check that HELD and the count survive a second reconnect. Record missing events or a lost session.
2. **Peripheral run.** From HOLD LOG or OFF choose **ARM TEST** again to start fresh. Disconnect the Mac, attach a known USB device such as a microcontroller and record its independent VBUS and USB observations. Look for a reset and descriptor requests from the camera on the peripheral side. Disconnect the peripheral and choose **HOLD LOG before reconnecting the Mac**. This keeps the Mac's events out of the test. No drive or filesystem is needed.
3. **Review.** Exit the menus for the held summary. OFF stops logging and hides the panel. A new run replaces the previous log. Power loss or reboot discards it. A USB bus reset is itself a recorded event.

The diagnostic build samples GHWPARAMS0 and GCTL during stock controller initialization and device connect-done, and DSTS only at connect-done. The display reads RAM. LAST CONFIG can predate the cable swap. LAST SPEED is available when the latest sample is connect-done. The baseline comes from before arming and does not count as a new event. The log keeps the first 12 events, the latest sample, overflow and missed-event counts. LCD counts can pause and do not measure elapsed time.

**No events is inconclusive.** These hooks observe the camera's USB device driver only. They cannot see host enumeration, CC negotiation, VBUS voltage or disk access. The menu leaves port roles and power unchanged. An external observer is needed even when the panel reports DUAL ROLE.

For optional readback on a build with an existing FujiMod diagnostic transport, use the running build's `manifest.json` → `usb_trace` address and size for one `hw_read_mem` request while HELD. Save the reply on the Mac and run the following command. The menu flag alone does not enable diagnostic USB access.

```sh
python3 tools/usb_recording_probe.py --trace-manifest build/usb-diagnostics/manifest.json held-reply.json
```

## Replaying the readings

The earlier v2.13 snapshot shows device mode at SuperSpeed (`DSTS = 0x0002897c`). Its global register capture ends at `0xFFB0C12F`, short of GHWPARAMS0.

With an idle GFX100S 2.13 already connected to a diagnostic host, use the optional FujiMod reader. The decoder takes JSON on stdin and has no camera access.

```sh
gfx100s_live_loop read-mem 0xFFB0C140 4 | python3 tools/usb_recording_probe.py
```

Alternatively, pass a saved read reply or a hardware snapshot containing the extended global register array as a file argument. To compare the capability and selected role, supply both saved reads from the same session. The decoder accepts raw and wrapped `hw_read_mem` replies.

```sh
python3 tools/usb_recording_probe.py params.json --gctl control.json
```

An incomplete or inconsistent capture returns a nonzero exit status.

- **Device-only (0)** rules out hosting an SSD through this controller. A computer or external host could instead receive a stream from the camera. That needs a live encoder feed, audio timestamps, bounded buffering and a receiver.
- **Dual-role (2)** warrants checking Type-C data-role negotiation and VBUS power on the board. Before routing any movie writes, verify host enumeration, mass storage and filesystem support, sustained throughput, file finalization and disconnect handling. Keep the stock SD path unchanged during these tests.

For external recording today, the [stock HDMI output](https://fujifilm-dsc.com/en/manual/gfx100s/menu_shooting/movie_setting/) supports a recorder with or without an SD copy.

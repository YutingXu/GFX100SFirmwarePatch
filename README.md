# GFX100SFirmwarePatch

Standalone, patcher-only toolkit for building **RAM-only Hybrid NOR (`HYB2`) SD-boot** firmware images for the **Fujifilm GFX100S (Firmware v2.13)**.

> **Bring Your Own Firmware.** This repository contains no proprietary firmware images, ROM dumps, extracted bitmaps, or pre-patched binaries. You supply your own unmodified official `FWUP0026.DAT`, and `ffinit.bin` + `ffboot.bin` are built locally on your machine.

> **Experimental.** Build and verification gates enforce zero internal NOR flash writes and zero stock BKUP NVRAM writes. Power-cycling without the SD card restores stock firmware completely. Offline verification does not guarantee real-hardware behavior; do not rely on experimental builds for irreplaceable shoots. See [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).

---

## Overview & Safety Model

- **Target firmware:** Official unmodified GFX100S v2.13 (`FWUP0026.DAT`, `50,197,040` bytes, SHA-256 `ea997915ac5accc79699392b47909bb29506f66ec8d571e5804dd1fb0408fd12`). Other versions and modified files are rejected before unpacking.
- **Boot method (`HYB2`):** Compact `~970 KB` `ffboot.bin` + `~42 KB` `ffinit.bin` loaded from SD Slot 1 via CMD18+SDMA fast read with stock ROM fallback (**`< 5 s` cold boot**). Stock firmware is loaded from internal NOR into RAM, immutable identity blocks are verified, and only RAM overlays/hooks are applied. In principle, this RAM-only hybrid internal-NOR pattern can be ported to other Fujifilm bodies sharing the `ffinit.bin` / `ffboot.bin` SD boot chain (primarily X-Processor 4 cameras) once each model's NOR load offsets, memory map, and symbol addresses are mapped, subject to any boot-signature checks on newer bodies.
- **Zero persistent writes:** Internal NOR flash (`0xF0000000..0xF7FFFFFF`) and stock BKUP NVRAM (`0x01C7339C..0x01C7BFEC`, undo `0x0186A0A0..0x0186E6C8`) are blocked at both build time and independent verification time. Removing the SD card returns the body to stock on the next cold boot.
- **Real-silicon constraints:** Topaz X-Processor 4 (Cortex-A7) is **VFPv4-D16 only** (`0` NEON `0xF2/F3/F4` opcodes, `0` `D16..D31`/`Q8..Q15` registers, `0` `*UND*`, `0` 64-bit EABI division helpers).
- **Dual-Slot A/B architecture:** Payload slots A (`0x00E80000`) and B (`0x00F80000`, `512 KiB` cap each) share an ABI-stable `.pro_shared_state` region (`0x0089A000`) and fixed indirect trampoline tables (`0x00898000`, `0x00899000`).

---

## Feature List

Status labels reflect actual build/test state:

- **Verified on Hardware** — confirmed on real GFX100S v2.13 silicon (and emulator).
- **Wired / Field Test** — compiled, linked, zero-NEON audited, and host ASan+UBSan or emulator tested; requires additional real-hardware verification or explicit arming.

### Stills & RAW

| Feature | Status | Technical Notes |
|---|---|---|
| **Compact LSRAW & Pro JPEG (`Q98`/`Q99`)** | Verified on Hardware | CoW JPEG rate-control cap (`Q98`/`Q99`) and LSRAW config hook (`0x02297B64`). |
| **Native 12-bit Still Readout (`S2`)** | Wired / Field Test | Remaps still `req_id` `1..40 -> 41..60` (`S2`, `11776x8858`, `115 ms / 8.70 fps`, factory-populated in stock 2.13). Retains stock `bit_mode=1` (14-bit container) to stay consistent with the 7 downstream `cmp #41` sites. |
| **Live ND (`ND2..ND64`)** | Wired / Field Test | Multi-frame accumulation hook on `recbfCompressRaw` (`0x022F7A10`, disarmed at boot). Pre-baked `ND 32` / `ND 64` RLE icons corrected. |
| **Live GND (`GND2/4/8` Soft & Hard)** | Wired / Field Test | Row-wise Q15 cubic Hermite smoothstep applied in-place on `recbfCompressRaw` (`0x022F7A10`) above IMX461 optical black; OSD dashed (Soft) / solid (Hard) horizon guide. Fits `DRIVE` cleanly (`n=10, ipp=10`). |
| **SW DGO** | Wired / Field Test | Dual-gain readout hook (`0x024F6964`, disarmed at boot) using non-LPAE 16 MiB Supersection windows. |
| **Async Clarity** | Wired / Field Test | 7 verified Tier-1 cache-flush eliminations (`21 -> 0` redundant full cleans; `dmb sy` retained) + Tier-1B resize elision (`0x022F3DB8`). Tier-2 early-unlock / `mem_judge` / capture-mode hooks remain fail-closed until upper-SDRAM proof. |
| **Ultra HDR Gain-Map JPEG (ISO 21496-1)** | Wired / Field Test | Baseline grayscale Q75 encoder (`368 B` stack), `1/8`-res gain map, ISO 21496-1 APP2 + XMP + MPF packager, and `recbfSaveToMedia` entry hook (`0x0229951C`). Currently fail-closed SDR passthrough until live `(sdr_jpg, sdr_len)` and luma plane bindings are finalized. No `.HIF` output (v2.13 has no still 10-bit HEVC-Intra encoder). |
| **Hardware 3D LUT Engine** | Verified on Hardware | 64 KiB ping-pong 16³ 12-bit LUT routing (`0x00880000`) for `OPEN REAL`, `CHROMA PRO`, `WARM NEG+`, and user `.cube` slots. |
| **Playback EXIF Hook** | Wired / Field Test | TIFF/EXIF parser hook (`0x011A8C74`) for unzoomed single-image playback telemetry. |

### Video & Audio

| Feature | Status | Technical Notes |
|---|---|---|
| **Extended Bitrates (`50 / 75 Mbps` & `500 / 600 / 720 Mbps`)** | Wired / Field Test | Hooks `vid_bitrate_bps` (`0x0233D678`) and RC caps; stock `50..400 Mbps` EEPROM mirror (`0x08E86..0x08E9D`) is never modified. High-speed modes retain stock floors. |
| **Open Gate 4:3 & HFR (`75P` / `120P`)** | Wired / Field Test | Movie row/width/height/FPS hooks (`0x0233D6E8`, `0x0233D78C`, `0x0233B438`, `0x012DAED4`, `0x012DB044`). Stock `FILE FORMAT` (`0x40D`) is left unmodified (`n=3`); continuous MJPEG/RAW movie capture needs live-silicon frame-producer R&D. |
| **1:1 Center-Cropped 4K (`3840x2160`, `<= 30p`)** | Wired / Field Test | Derived from `S4` full 1:1 readout + `V_SIZE=2208` + Topaz ISP H-crop (`off_x=3968`, `~3.04x` crop). Fail-closed above `30p` (`~41 fps` IMX461 readout limit) and until `S4` `V_SIZE` SPI4 patch is armed. |
| **Open Log Curves & `/LOG/*.flog`** | Wired / Field Test | `ACEScct`, `HLG BT.2020`, `OpenLog-14`, `OpenLog-15`, `OpenLog-12`, parametric curves, and CRC32-verified SD `/LOG/<name>.flog` profiles compiled directly into the `0x00880000` ping-pong 12-bit 3D LUT buffer (RECC + Live View). |
| **WM8962 Audio DSP & Streaming SMPTE 12M LTC** | Wired / Field Test | Live `TSK_AUDIO` / `TSK_WAVE` hooks (`wave_first`/`wave_wrap` use zero-clobber `zclob` stubs to preserve `r12`). Streaming LTC renders `-18 dBFS` onto the right channel across arbitrary DMA chunks (e.g. `720` frames @ 48 kHz), with live `HH:MM:SS:FF` tick on the top sub-LCD (default OFF). |

### Focus & Assist

| Feature | Status | Technical Notes |
|---|---|---|
| **Core 3 PDAF Curve Bounds Guard** | Verified on Hardware | Defensive bounds guard on `paf_sub0/1` (`0x0254650C`) preventing invalid PDAF curve panics. |
| **AF / Eye-AF / 3A / CDAF / Pre-Defect Turbo** | Wired / Field Test | `TSK_CHASE` KCF/FFT kernels, `3A` gain scale, Eye5 + `TSK_FACE` smoothing, 117-zone CDAF peak/init, and 10/12-bit pre-defect hooks. |
| **[Frontal Eye-AF experiments](docs/EYE_AF.md)** | Experimental, opt-in | Add `--eye-window 36` and/or `--eye-retry` to a stills or full build. Defaults remain 40 pixels with retry off. |
| **Subject Detection (CNN Engine + KCF Tuning)** | Wired / Field Test | Freestanding ARMv7-A `SMLAD` INT8 depthwise-separable Tiny-CNN engine (`pro_subject_cnn.{h,c}`, 6 classes, `< 49 KiB` CRC32 `GSC1` blob format, `55,296 B` static `.bss` arena, `0` NEON, `~13.5 ms` analytical @ 600 MHz) wired into `0x0253CB10` + `0x025B2858`. **No trained `GSC1` weights are bundled yet**; without a loaded blob, it cleanly falls back to tuned `TSK_CHASE` KCF ridge damping and suppresses false human-pupil searches in `VEHICLE` mode. |
| **Pro Fn Shortcuts (`IDs 110..118`)** | Wired / Field Test | Hook on Fn dispatch (`0x020DEBC8`) passing stock IDs `0..109` straight through while handling custom Bulb/Snap/Pro shortcuts. |

### Display & Interface

| Feature | Status | Technical Notes |
|---|---|---|
| **Native Menus, Icons & Fonts** | Verified on Hardware | Cleanly extended native tables (zero placebo rows in parent tabs; `FILE FORMAT` left stock), proportional Latin font, 22 custom 4-bit AA icons, 5 strict BKUP guards. |
| **Smoked Slate Menu Palette** | Verified on Hardware | Zero-CPU RGB-only palette swap on `0x03C3199C` (`A_pct` untouched at 100%, eliminating the earlier alpha-glass white flash). |
| **Surround View & Aspect / Crop Guides** | Wired / Field Test | Rangefinder-style translucent matte, brightline perimeter, and corner brackets for `4:3`, `65:24`, `17:6`, `16:9`, `1:1`, `4:5`, `5:4`, `3:2` and `1.0x..2.0x` crops. Touches outer border strips only (zero interior writes, zero `lcdc1` register writes). |
| **Touch-in-Settings Fix** | Wired / Field Test | Fixes left-rail tab switching (`is_child >= 2u` instead of `!= 0u`) without exiting to Live View. |
| **Rear LCD `60 Hz` Refresh** | Wired / Field Test | Throttled `gfx_pro_lcd60_sync()` inside LCDC1 sync with automatic bypass in PAL `25p`/`50p` modes. |
| **Top Sub-LCD & Level/Telemetry HUD** | Verified on Hardware | 5 atomic BL hooks for top sub-LCD status/timecode and live 3-axis level + battery/thermal telemetry (read-only). |

### Connectivity, System & Power

| Feature | Status | Technical Notes |
|---|---|---|
| **System, Math & SPI4 Fast-Poll Turbo** | Verified on Hardware | `memcpy`/`memset`, YUV->ABGR, CLZ `log2`/`uldivmod`, inline `SPI4` `0xFFF6C204` poll loops, and `param_get` fast paths. |
| **Wi-Fi BCM43438 SDIO 512 B & Tuning** | Verified on Hardware | `512 B` SDIO block size paired with `sdioh_req_buf`, TX retry/delay trims, and socket buffer tuning. |
| **USB3 MTP Ping-Pong & DWC3 Tuning** | Wired / Field Test | Boot `DCFG.NUMP=15` + ZLP trims (live); `2x 4/8 MiB` double-buffered MTP engine with `DCTL.RUN_STOP`-gated `GSBUSCFG0` burst (`0x021C88A0`, `0x021C35DC`, `0x021C2ECC`, fail-closed `1 MiB` until arena is armed). |
| **Fast Wake Cache** | Wired / Field Test | Lens catalog cache hook (`0x012247B4`) keyed on camera identity and mount-detect state (fail-closed on lens swap or when disabled). |
| **DRAM-Preserving Soft Sleep & S1 Rail** | Wired / Field Test | 4 APO state-table wrappers + UI event hook + GPIO 44 S1 shutter rail hooks (VD #2 and SPI4 deglitch untouched). |

---

## Quick Start

### Requirements

- **Python 3.10+** (standard library only — `requirements.txt` requires zero pip packages)
- **LLVM / Clang ARMv7 toolchain:** `clang`, `ld.lld` (or `rust-lld`), `llvm-objcopy`, and `llvm-objdump`
- **Your own unmodified GFX100S v2.13 `FWUP0026.DAT`**

### 1. Check Input Firmware & Inspect Profiles

```bash
python3 patch.py --check /path/to/FWUP0026.DAT
python3 patch.py --list-features
```

### 2. Build a RAM-Only `HYB2` SD Card Image

```bash
# Default full profile (~970 KB ffboot.bin + ~42 KB ffinit.bin)
python3 patch.py --input /path/to/FWUP0026.DAT --profile full --output build/sd_card

# Optional profiles: minimal | stills | cinema | full
python3 patch.py --input /path/to/FWUP0026.DAT --profile stills --output build/sd_stills

# Optional custom LLVM toolchain directory
python3 patch.py --input /path/to/FWUP0026.DAT --profile full --toolchain-dir /path/to/llvm/bin --output build/sd_card
```

### 3. Verify the Output Independently

`verify.py` imports **zero** builder modules. It independently validates `HYB2` framing, CRC-32 checksums, embedded identity blocks, patch bounds, zero NOR/BKUP writes, ELF VFPv4-D16 compliance, and repository hygiene:

```bash
python3 verify.py build/sd_card
# Optional full audit including input DAT, ELF, and repo hygiene:
python3 verify.py --dat /path/to/FWUP0026.DAT --card-dir build/sd_card --elf build/sd_card/_build/gfx100s_pro_slot_a.elf --scan-repo .
```

### 4. Boot from SD Card

1. Copy `ffinit.bin` and `ffboot.bin` to the root of a clean FAT32/exFAT SD card in Slot 1.
2. Power on the camera. To return to unmodified stock firmware, power off and remove the card.
3. Optional user asset folders on the SD card: `/LUTS/` (or `/GFXPRO/LUTS/`), `/LOG/`, `/RECIPES/`, `/LENSES/`.

Generate CRC32-verified `.flog` v1 profiles for `/LOG/` using `tools/gen_log_preset.py`:

```bash
python3 tools/gen_log_preset.py --preset openlog-14 --kind param --verify --out /path/to/SD/LOG/openlog14.flog
python3 tools/gen_log_preset.py --preset acescct --kind lut12 --verify --out /path/to/SD/LOG/acescct12.flog
```

---

## Verification & Repository Layout

Enable the local pre-commit hygiene hook and run the self-contained test suite:

```bash
git config core.hooksPath .githooks
python3 -m unittest discover -s tests -v
```

```text
GFX100SFirmwarePatch/
  LICENSE              # GPL-3.0-only
  NOTICE.md            # BYO-firmware policy, attribution, disclaimer
  CHANGELOG.md         # Release notes
  README.md            # This document
  .gitignore           # Excludes firmware inputs, dumps, build outputs
  .githooks/pre-commit # Blocks .DAT, stray .bin, local paths, brand terms
  requirements.txt     # Pure Python 3.10+ stdlib
  features.py          # A/B memory map, identity checks, feature/hook specs
  patch.py             # Standalone builder CLI
  verify.py            # Independent verifier (zero builder imports)
  packer/              # Pure-Python DAT unpacker, payload builder, menu builder, HYB2 packer
    assets/            # Compact open-source XP4 loader binaries (8.2 KiB total)
  payload/src/         # ARMv7 Cortex-A7 VFPv4-D16 C and assembly payload
  tools/               # Local SD /LOG/<name>.flog generator
  tests/               # Unit and repository hygiene tests
```

---

## Acknowledgements & License

- Released under **[GPL-3.0-only](LICENSE)**. See [NOTICE.md](NOTICE.md) for attribution and scope.
- Built on open camera firmware research, including `justjake/fujimod` and `FujiHack`.
- Thanks to [xlxsui](https://github.com/xlxsui/gfx100s-firmware) for the smaller eye-search window and missing-eye retry strategy.

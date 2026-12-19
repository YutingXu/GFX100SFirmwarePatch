# Changelog

## v0.1.0 — Initial Public Release

Initial clean-room, patcher-only public release for **Fujifilm GFX100S Firmware v2.13** (`FWUP0026.DAT`, RAM-only Hybrid NOR SD boot).

### Highlights
- **Standalone pure-Python 3.10+ patcher** (`patch.py`, `verify.py`, `features.py`, `packer/`):
  - In-memory `FWUP0026.DAT` SHA-256 verification and Method-4 decompression (`packer/dat_unpack.py`).
  - Pure-Python `51`-table native menu arena builder (`packer/menu_builder.py`) reading directly from the user's unpacked firmware (`FILE FORMAT` `0x40D` kept 100% stock `n=3`).
  - Pure-Python `HYB2` Hybrid NOR fast-boot SD card generator (`packer/hyb2_sd_pack.py`): `~781 KiB` `ffboot.bin` + `~42 KiB` `ffinit.bin` (`297` standard / `298` debug-gate RAM hooks, `< 5 s` cold boot, zero internal flash writes).
  - Auto-discovered ARMv7 Cortex-A7 `VFPv4-D16` payload builder (`packer/build_payload.py`) enforcing `0` NEON (`0xF2/F3/F4`), `0` `D16..D31`/`Q8..Q15`, `0` `*UND*`, and `0` 64-bit EABI division helpers.
  - Fully independent `verify.py` (imports zero builder modules).
- **Zero-placebo live wiring (`14` standalone + `5` folded live-wired Pro settings; `41` unhooked/staged items hidden)**:
  - Hardware 16³ 3D LUT engine slots (`OPEN REAL`, `CHROMA PRO`, `WARM NEG+`, `USER .CUBE LUT`) with 64 KiB ping-pong DMA buffers and clean-room 58×50 procedural canisters.
  - Open-standard cinema log engine (`ACEScct`, `HLG BT.2020`, `OpenLog-14`, `OpenLog-15`, `OpenLog-12 (Rec709-Knee)`, `Parametric CineLog`) live-wired into the `0x00880000` ping-pong 3D LUT router, plus CRC32-verified SD `/LOG/<name>.flog` v1 loader and `tools/gen_log_preset.py`.
  - Streaming `720`-frame SMPTE 12M LTC (`-18 dBFS` R-channel only, default OFF) live-wired into `TSK_WAVE` (`gfx_pro_audio_wave_block_hook`), plus live RTC/recmvr Timecode tick feeding Top-LCD / HUD telemetry (`gfx_pro_tc_live_tick()`).
  - Rear LCD 60 Hz refresh (`gfx_pro_lcd60_sync()`, auto-bypassed on PAL `25p/50p`) live-wired on the throttled LCDC1 path.
  - Subject AF tuning live-wired on non-NEON XP4: `TSK_CHASE` KCF ridge `lambda` damping (`AUTO`/`HUMAN+EYE`/`BIRD`/`ANIMAL`/`VEHICLE`) and false-pupil suppression in `VEHICLE` mode (no deep CNN/NPU model claimed on XP4).
  - `FILE FORMAT` (`0x40D`) left 100% stock (`n=3`) for `v0.1.0` while continuous movie frame-tap recording is researched for `v0.2`.
- **Stability & safety hardening**:
  - Dual-Slot A/B hot-reloadable architecture with `74/74` `.pro_shared_state` parity and immutable panic/memory guards.
  - Fixed real-silicon `TSK_WAVE` `r12` PCM pointer clobber by routing `wave_first`/`wave_wrap` through `zclob` trampolines.
  - Added Core 3 PDAF curve bounds guard (`0x0254650C`) validating `r0..r3` pointers and spans.
  - Fixed real-silicon touch-in-settings left-rail exit-to-Live-View bug (`is_child >= 2u` instead of `!= 0u`) and `total_items` fallback offset (`+0x10`).
  - Added `5` missing `STOCK_VAL_MAX` BKUP write guards in native menu commit dispatch and aligned Live ND options to `ND2..ND64`.
- **Clean-room hygiene**:
  - Zero proprietary firmware bytes, zero ROM dumps, zero extracted bitmaps, zero hardcoded local paths, and zero third-party camera trademarks.
  - Includes `.githooks/pre-commit` hygiene guard and `tests/test_patcher_v01.py`.

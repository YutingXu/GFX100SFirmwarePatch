# Attribution and License Scope

The original patcher scripts, C/assembly payload source, tools, tests, and documentation in this repository are licensed under **GPL-3.0-only**; see [LICENSE](LICENSE).

This license does **not** grant rights to user-supplied camera firmware. Users must supply their own official `FWUP0026.DAT` (GFX100S Firmware v2.13, `50,197,040` bytes, SHA-256 verified locally). No proprietary firmware image, ROM dump, extracted bitmap, or complete patched firmware binary is included in this repository.

Output licensing depends on its contents, including any generated code; a complete patched boot image built locally from user-supplied firmware is not distributed as a GPL-licensed work.

## Build-Time External Tools

- **Python 3.10+** (standard library only; zero third-party pip packages required).
- **Clang / LLVM** (`clang`, `ld.lld` or `rust-lld`, `llvm-objcopy`, `llvm-objdump`) is an optional external dependency used when compiling `payload/src/` for ARMv7-A Cortex-A7 (`-mfpu=vfpv4-d16`). No compiler or runtime is bundled here.

## Clean-Room & Open-Standard Assets

- `packer/assets/` contains only compact, open-source loader binaries (`early-led-arm`, `sd-boot-v1-xp4-loader`, `sd-boot-v1-xp4-sd-card-fast-read`) used to build the RAM-only Hybrid NOR SD card boot image.
- `payload/src/pro_cinema_log_luts.{h,c}` includes only open-standard and clean-room curves (`ACEScct`, `HLG BT.2020`, `OpenLog-14`, `OpenLog-15`, `OpenLog-12 (Rec709-Knee)`, `Parametric CineLog`). Users can generate local SD card `/LOG/<name>.flog` profiles with `tools/gen_log_preset.py`.
- Custom 3D LUTs are loaded from the user's own SD card (`/LUTS/` or `/GFXPRO/LUTS/`).
- Menu structures and text tables are generated dynamically at build time from the user's in-memory unpacked `FWUP0026.DAT`.

## References & Acknowledgements

- **[justjake/fujimod](https://github.com/justjake/fujimod)**: foundational GFX100S research, loader tooling, and offline emulation infrastructure consulted during development.
- **FujiHack**: pioneering open-source camera firmware research and community documentation.
- **[xlxsui/gfx100s-firmware](https://github.com/xlxsui/gfx100s-firmware)** inspired the optional frontal eye-search experiments. Credit goes to xlxsui for [testing a smaller primary window and retrying missing eyes](https://github.com/xlxsui/gfx100s-firmware/blob/3e0251d/docs/眼搜索优化.md). Our 2.13 implementation saves the incoming seeds, requires a detected partner and uses our own accelerated search and acceptance checks. No upstream code or weights were imported for these changes.

These are independent external references and contributors. This repository does not imply endorsement by any camera manufacturer or upstream maintainer, and all respective licenses remain applicable.

## Experimental Use & Disclaimer

This patcher produces **experimental, RAM-only** SD boot firmware. Building, booting, or using it can cause data loss, card corruption, camera malfunction, or permanent hardware damage. **Zero flash writes** and **zero stock BKUP NVRAM writes** are enforced by the build and verification gates, but offline checks cannot guarantee real-hardware safety. Do not rely on experimental firmware for irreplaceable work.

To the extent permitted by applicable law, the authors and contributors provide no warranty and accept no liability for any loss or damage arising from this repository or its outputs.

# Credits and licence

This project is licensed under the **GNU General Public License, version 2 only** (GPL-2.0-only). See [LICENSE](LICENSE).

Version 0.1.0 was published on 19 December 2026 with a GPL-3.0 label and without some of the credits below. That was wrong. Parts of it were adapted from GPL-2.0 projects. This file corrects the record.

## Code adapted from other projects

### fujimod

[justjake/fujimod](https://github.com/justjake/fujimod), also at [openfugaku/openfugaku-tools](https://github.com/openfugaku/openfugaku-tools). GPL-2.0-only. Compared with commit `21037a1da` of 16 December 2026.

The parts below are Python versions of fujimod's Rust code. Yuting Xu ported and changed them for the GFX100S in December 2026. They were first published here on 19 December 2026.

| Our file and function | fujimod source |
|---|---|
| `packer/hyb2_sd_pack.py`: `build_xp4_ffinit`, `_decode_branch`, `_mov_half`, `_replace_mov_imm16` | `crates/recovery/src/xp4.rs` |
| `packer/hyb2_sd_pack.py`: `_install_fast_read`, `_find_branch_site` | `crates/recovery/src/xp4/sd_card_fast_read.rs` |
| `packer/hyb2_sd_pack.py`: `_attach_early_green_led` | `crates/recovery/src/early_led.rs`, `crates/recovery/src/xp4.rs` |
| `packer/hyb2_sd_pack.py`: `verified_green_led_writes` | `crates/recovery/src/green_led/initialization.rs` |
| `packer/dat_unpack.py`: `decompress_method4` | `crates/firmware/src/lib.rs`, `decode_method4` |

What we changed: rewritten in Python, limited to the GFX100S with firmware 2.13, with our own checks added. The HYB2 image format and the two-slot layout are ours.

Authors named in the history of these fujimod files include Jake Teton-Landis (loader, green lamp and firmware decoder), byxk (fast card read) and fr0styx. The project's own history has the full list.

**Loader files.** Building also needs six small files from fujimod: the XP4 loader, the early lamp program and the fast card read program, each with a description file. They are not in this repository. `patch.py` downloads them from fujimod at commit `52f503729` and checks their size and SHA-256. [packer/loader_files.py](packer/loader_files.py) has the exact addresses.

### xlxsui/gfx100s-firmware

[xlxsui/gfx100s-firmware](https://github.com/xlxsui/gfx100s-firmware), GPL-2.0. The author name in its history is liweijin.

- `payload/src/eye_fast_neon.c` contains the region structure and parts of the patch resampling from `src/eye_search/native_eye_flow.c` (commit `b9532fb`, 5 December 2026). Yuting Xu changed them for firmware 2.13 on 17 December 2026 and again on 20 and 22 December 2026. The search around them is our own faster version. The region ranking in v0.1.0 also came from that file. It was never switched on, and 0.2 removes it.
- `payload/src/pro_eye_retry.c` uses the same idea as `src/eye_search/native_eye_window36.c`: search a smaller window first and try again when one eye is missing. The code is our own.

### xt3-cfw

fujimod's fast card read follows the read plan of [xt3-cfw](https://github.com/johnborillo/xt3-cfw), and our port follows fujimod's. It is distributed under this notice:

> MIT License
>
> Copyright (c) 2026 the xt3-cfw contributors
>
> Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Bird model

`BIRD.GSC`, a separate file on the release page, is our own small network, GPL-2.0-only. It started from random numbers and was trained on 54,906 photos from [Open Images V7](https://storage.googleapis.com/openimages/web/index.html) and on no other photos. Annotations by Google LLC, licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Images listed as [CC BY 2.0](https://creativecommons.org/licenses/by/2.0/). No photos are included. A separate detector, RF-DETR Nano, was used to remove 744 training photos that looked like unlabelled birds. We have not checked what RF-DETR Nano itself was trained on. `tools/pack_subject.py` writes the file format.

## People and eye models

`PEOPLE.GSC` and `EYE.GSC`, two separate files on the release page, are our own small networks, GPL-2.0-only. Both started from random numbers and were trained only on photos from [Open Images V7](https://storage.googleapis.com/openimages/web/index.html). `PEOPLE.GSC` was trained on 306,325 photos, `EYE.GSC` on small cut-outs from training photos of the same collection. Two larger networks helped with the training. They are our own, also started from random numbers and saw the same photos. Annotations by Google LLC, licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Images listed as [CC BY 2.0](https://creativecommons.org/licenses/by/2.0/). No photos are included. The networks find faces and eyes. They do not recognise anyone.

## Animal and vehicle models

`ANIMAL.GSC` and `VEHICLE.GSC`, two separate files on the release page, are our own small networks, GPL-2.0-only. They were trained only on photos from [Open Images V7](https://storage.googleapis.com/openimages/web/index.html). Annotations by Google LLC, licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Images listed as [CC BY 2.0](https://creativecommons.org/licenses/by/2.0/). No photos are included.

## Icons and letters

[tools/gen_artwork.py](tools/gen_artwork.py) draws the tables that it lists, such as icons, film labels, small letters and countdown digits, from coordinates and letter grids written in that file. It reads no font, screen picture or firmware. Two small 5x7 letter tables for the top display, `k_font_5x7` in `pro_toplcd_hud.c` and `k_ss_glyphs` in `pro_soft_sleep.c`, have been in this project since v0.1.0. Their origin is unknown, and we plan to replace them. The camera's own icons and letters can appear beside ours. They are read from your camera while it runs and are not included here.

## Where the numbers come from

- **NATURAL and NATURAL REPRO.** These numbers have three different origins. The daylight matrix comes from public camera data: LibRaw, RawSpeed and RawTherapee publish the same GFX100S matrix. The tungsten matrix is calculated from camera colour matrices that were obtained by analysing another product. The curves, the colour strength by brightness and the hue corrections are fitted to match an output.
- **REALA ACE, FORTE CHROME, WARM NEG+ and NATURAL COLOR.** Hand-made matrices and curves. REALA ACE, FORTE CHROME and WARM NEG+ are inspired by Fujifilm film looks and are not copies of them.
- **Log curves.** Written from published formulas, such as ACEScct and HLG, or our own formulas. They are applied after the camera's film simulation, so the clips do not follow those standards.
- **JPEG, HLG, PQ, sRGB and CRC tables.** From the published standards.

## What is not included

There is no camera firmware image here. You supply your own official `FWUP0026.DAT`. Menu text and tables are read from it while you build. The finished `ffboot.bin` and `ffinit.bin` contain parts of that firmware, which this licence cannot cover. Do not share them.

This repository includes no trained model. The model files are separate files on the release page.

## Names

Fujifilm, GFX, REALA and other product names belong to their owners. They are used only to say what this project works with or was inspired by. This project is not made, approved or supported by Fujifilm or by any of the projects above.

## No warranty

This is experimental software for a camera. It can lose pictures, damage a card's contents or make the camera stop responding, and it could damage the camera. To the extent the law allows, it comes with no warranty and the authors accept no liability. See sections 11 and 12 of the [licence](LICENSE).

# IMX461 Sensor Mode Reference & Video Resolution Limits (GFX100S 2.13)

This document summarizes the 25 factory-populated IMX461 register slots in GFX100S firmware 2.13 (`0x028DFC4C`, `25 x 255 x 8 B`), verified against both firmware tables and live SPI4 register dumps on physical silicon, along with hard sensor readout and video-encoder constraints.

---

## 1. Factory IMX461 Register Slots (`S00`..`S24`)

| Slot | ADC Depth | Readout Geometry (`H x V`) | `reg[0x0001]` | `V_SIZE` (`0x0008..09`) | Readout / Max FPS | Primary Stock Use |
|---|---:|---|---:|---:|---|---|
| `S00` | 16-bit | `11760 x 8842` (102 MP) | `0x00` | `0` (full) | `364.4 ms` (`2.74 fps`) | 16-bit stills (`req_id 1..20`) |
| `S01` | 14-bit | `11760 x 8842` (102 MP) | `0x40` | `0` (full) | `167.1 ms` (`5.98 fps`) | 14-bit stills & mechanical CH (`req_id 21..40`) |
| `S02` | 12-bit | `11760 x 8842` (102 MP) | `0x80` | `0` (full) | `115.0 ms` (`8.70 fps`) | 12-bit ES / fast burst (`req_id 41..60`) |
| `S03` | 12-bit | `11760 x 6364` (74.8 MP) | `0x80` | `6364` | `84.1 ms` (`11.89 fps`) | 12-bit vertical-crop / 35mm fast burst (`req_id 61..80`) |
| `S04` | 10-bit | `11760 x 8750` (102 MP 1:1) | `0xA0` | `8750` | `99.8 ms` (`10.02 fps`) | 1:1 MF Focus Magnification Live View |
| `S05` | 12-bit | `11760 x 2208` (4-line V-skip) | `0x91` | `2208` | `~30 fps` | Stock 4K 16:9 24/25/30p |
| `S06` | 12-bit | `11760 x 2208` | `0x91` | `2208` | `~30-50 fps` | Stock 4K 16:9 variant |
| `S07` | 12-bit | `11760 x 1822` | `0x91` | `1822` | `~40-50 fps` | Stock DCI 4K 17:9 / wide crop |
| `S08` | 10-bit | `3920 x 2912` (3x3 binned 4:3) | `0xAA` | `2912` | `33.1 ms` (`30.22 fps`) | High-res 4:3 LV; basis for Open Gate 4K 4:3 (`3840x2880`) |
| `S09` | 10-bit | `11760 x 970` (9-line V-skip) | `0xAF` | `970` | `11.7 ms` (`85.7 fps`) | Full-width horizontal PDAF / AF-C Live View |
| `S10` | 10-bit | `3920 x 972` (3x3 H-bin, 9-V-skip) | `0xB1` | `972` | `16.6 ms` (`60.07 fps`) | Main Still Live View (verified on live SPI4 dump) |
| `S11`, `S22`..`S24` | 10-bit | `3920 x 972` | `0xB1` | `972` | `60-120 fps` | Alternate LV / EVF Boost / Low-light LV |
| `S12`..`S14` | 12-bit | `11760 x 1092` (6-line V-skip) | `0x92` | `1092` | `30 / 60 / 120 fps` | Stock FHD 16:9 video |
| `S15`..`S17` | 10-bit | `3920 x 1456` | `0xB2`/`0xB3` | `1456` | `~60-75 fps` | 16:9 high-res LV / 75p FHD candidate |
| `S18` | 10-bit | `3920 x 582` | `0xB6` | `582` | `7.1 ms` (`140.1 fps`) | High-speed AF / 120p 720p candidate |
| `S19`..`S21` | 10-bit | `3920 x 324` | `0xB8` | `324` | `4.2 ms` (`240.2 fps`) | Ultra-high-speed AF / flicker metering |

---

## 2. True 1:1 Center-Cropped 4K (`3840 x 2160`, ~3.04x Crop)

### Why Horizontal Crop Does Not Speed Up Sensor Readout
- **Vertical windowing (`reg 0x0008..0x0009 = V_SIZE`) is cut at the sensor level**, directly reducing readout time proportionally to row count.
- **Horizontal cropping has no IMX461 ROI register** (verified across all 25 slots and live SPI4 dumps; focus magnification modes on `S04` still clock out all `11760` columns). Horizontal cropping is performed downstream in the Topaz ISP (`0x0275B60C`, `off_x = 3968`, `w = 3840`).

### 10-Bit (`S04`) vs. 12-Bit (`S03`) 1:1 Center-Cropped 4K
| Base Slot | ADC Depth | Row Time | `V_SIZE = 2208` Readout | Hard FPS Ceiling | Log Video Headroom |
|---|---:|---:|---:|---:|---|
| **`S04`** (`r01=0xA0`) | 10-bit linear | `11.08 us/row` | `~24.3 ms` | **`41.16 fps`** (24/25/30p) | 10-bit linear (1,024 levels; tighter shadow margin in Log) |
| **`S03`** (`r01=0x80`) | **12-bit linear** | `13.2 us/row` | `~29.1 ms` | **`34.3 fps`** (24/25/30p) | **12-bit linear (4,096 levels; matches stock 4K `S05` Log quality)** |

- **Note**: `S03` already uses `V_SIZE` (`6364`) in factory firmware, proving vertical windowing is native to the `r01 = 0x80` 12-bit 1:1 pipeline. Live hardware verification of vertical start offset (`V_START`) is required before arming so the 2208-line window is vertically centered.
- **1:1 4K 60p is physically impossible** on IMX461 (`2160` native rows require `>= 23.9 ms` even at 10-bit `11.08 us/row`, capping at `41.16 fps`).

---

## 3. Higher Video Resolutions (`5.2K` / `5.7K` / `6K` / `8K`) Feasibility

Two separate hardware limits apply:

1. **Topaz XP4 Hardware Video Encoder (MVE / HEVC & AVC)**:
   - XP4 is a 4K60-class encoder (`4096 x 2160` max standard profile; ~`530 Mpx/s` ceiling).
   - Hardware 4K HEVC encoders typically cap horizontal line buffers at **`4096 px`**, which blocks `5.2K` (`5184`), `5.7K` (`5760`), `6K` (`6000`/`6240`), and `8K` (`7680`/`8192`) unless verified otherwise on silicon.
   - Resolutions with `width <= 4096` (such as **`3840 x 2880`** 4K 4:3 Open Gate, **`4096 x 3072`** 4.1K 4:3, **`4096 x 2160`** DCI 4K, and **`4096 x 1716`** 2.39:1 CinemaScope) remain within the `4096`-pixel width boundary.

2. **IMX461 1:1 Readout Physics (`13.2 us/row` 12-bit / `11.08 us/row` 10-bit)**:
   - **4K 16:9 / DCI (`2160` rows)**: `28.9 ms` 12-bit (`34.6 fps`) / `24.3 ms` 10-bit (`41.2 fps`) -> **24/25/30p possible**.
   - **2.39:1 CinemaScope (`1716` rows)**: `22.6 ms` 12-bit (`44.2 fps`) / `19.0 ms` 10-bit (`52.6 fps`) -> **24/25/30p 12-bit or 50p 10-bit possible on sensor**.
   - **5.2K / 5.3K (`2916-2988` rows)**: `38.5-39.4 ms` 12-bit (`25.4 fps` max) / `32.3-33.1 ms` 10-bit (`30p`) -> sensor marginally handles 24/25p, but encoder width `> 4096` is likely hardware-blocked.
   - **5.8K 2.35:1 (`5888 x 2496`)**: `32.9 ms` 12-bit (`30.4 fps`) on sensor, but encoder width `> 4096` is likely hardware-blocked.
   - **6K / 6.2K (`3375-4160` rows)**: `44.6-54.9 ms` 12-bit (`< 22 fps`) -> **sensor too slow for 12-bit 24p**.
   - **8K (`4320` rows)**: `57.0 ms` 12-bit (`17.5 fps`) / `47.9 ms` 10-bit (`20.9 fps`) -> **physically impossible on IMX461** (8K requires the faster dual-readout sensor + XP5 8K encoder in newer bodies).

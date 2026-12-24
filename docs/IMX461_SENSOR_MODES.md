# IMX461 Sensor Mode Reference & Video Resolution Limits (GFX100S 2.13)

> Background notes from before 0.2. They have not been checked again for this release, and some limits are estimates. What 0.2 can record is in [the movie format notes](CINEMA_FORMATS.md) and [the feature list](FEATURE_COVERAGE.md).

GFX100S firmware 2.13 contains 25 IMX461 register slots at `0x028DFC4C`
(25 × 255 register/value pairs). The slot table describes configuration.
The actual samples, conversion depth and encoder limits require separate tests.

---

## 1. Factory IMX461 Register Slots (`S00`..`S24`)

Slot size and sensor cadence alone cannot establish a recording mode.
The [2.13 movie setup replay](CINEMA_FORMATS.md) identifies one native
4:3 source for Open Gate in S08. The stock center crop and resize routines
accept the desired dimensions separately. Their connection to a running
movie encoder remains unverified. The earlier high-rate substitutions
returned only 583 active lines for 1080p75 and 582 for 720p120. Release
0.2 does not use them. Its movie menu has both 4:3 sizes and 1080p75
through other tables. 720p120 and the center crop are not in the menu.

**Depth evidence.** The depth column contains project labels. The 10-bit
entries in `kProSpecs` are assumptions. The ARM receiver setup
(`0x024F6FAC`, `0x024FC030`) gives the same format codes to S03, S04,
S05 and S08. S04 and S08 have a different timing and calibration field.
The receiver codes are consistent with a shared 12-bit word format.
Neither the exact converter setting nor the electrical binning method
has been measured. The 10-bit HEVC recordings establish only the final
recording depth.

| Slot | Nominal ADC | Readout Geometry (`H x V`) | `reg[0x0001]` | `V_SIZE` (`0x0008..09`) | Readout / Max FPS | Primary Stock Use |
|---|---:|---|---:|---:|---|---|
| `S00` | 16-bit | `11760 x 8842` (102 MP) | `0x00` | `0` (full) | `364.4 ms` (`2.74 fps`) | 16-bit stills (`req_id 1..20`) |
| `S01` | 14-bit | `11760 x 8842` (102 MP) | `0x40` | `0` (full) | `167.1 ms` (`5.98 fps`) | 14-bit stills & mechanical CH (`req_id 21..40`) |
| `S02` | 12-bit | `11760 x 8842` (102 MP) | `0x80` | `0` (full) | `115.0 ms` (`8.70 fps`) | 12-bit ES / fast burst (`req_id 41..60`) |
| `S03` | 12-bit | `11760 x 6364` (74.8 MP) | `0x80` | `6364` | `84.1 ms` (`11.89 fps`) | 12-bit vertical-crop / 35mm fast burst (`req_id 61..80`) |
| `S04` | Unconfirmed | `11760 x 8750` (102 MP 1:1) | `0xA0` | `8750` | `99.8 ms` (`10.02 fps`) | 1:1 MF Focus Magnification Live View |
| `S05` | 12-bit | `11760 x 2208` (3×3 steps in request 91) | `0x91` | `2208` | `~30 fps` | Stock 4K 16:9 24/25/30p |
| `S06` | 12-bit | `11760 x 2208` | `0x91` | `2208` | `~30-50 fps` | Stock 4K 16:9 variant |
| `S07` | 12-bit | `11760 x 1822` | `0x91` | `1822` | `~40-50 fps` | Wide crop slot. The measured DCI 29.97 control used S05 |
| `S08` | Unconfirmed | `3920 x 2912` (3×3 steps, 3882 × 2912 active) | `0xAA` | `2912` | `33.1 ms` (`30.22 fps`) | High-res 4:3 LV; basis for Open Gate 4K 4:3 (`3840x2880`) |
| `S09` | 10-bit | `11760 x 970` (9-line V-skip) | `0xAF` | `970` | `11.7 ms` (`85.7 fps`) | Full-width horizontal PDAF / AF-C Live View |
| `S10` | 10-bit | `3920 x 972` (3x3 H-bin, 9-V-skip) | `0xB1` | `972` | `16.6 ms` (`60.07 fps`) | Main Still Live View (verified on live SPI4 dump) |
| `S11`, `S22`..`S24` | 10-bit | `3920 x 972` | `0xB1` | `972` | `60-120 fps` | Alternate LV / EVF Boost / Low-light LV |
| `S12`..`S14` | 12-bit | `11760 x 1092` (6-line V-skip) | `0x92` | `1092` | `30 / 60 / 120 fps` | Stock FHD 16:9 video |
| `S15`..`S17` | 10-bit | `3920 x 1456` | `0xB2`/`0xB3` | `1456` | `~60-75 fps` | 16:9 high-res LV / 75p FHD candidate |
| `S18` | 10-bit | `3920 x 582` | `0xB6` | `582` | `7.1 ms` (`140.1 fps`) | High-speed AF / 120p 720p candidate |
| `S19`..`S21` | 10-bit | `3920 x 324` | `0xB8` | `324` | `4.2 ms` (`240.2 fps`) | Ultra-high-speed AF / flicker metering |

---

## 2. Testing Open Gate and a native UHD center crop

**Open Gate.** The S08 replay found 3882 × 2912
active samples with 3 × 3 steps. The 3840 × 2880 crop keeps about 98.9%
of the still width and height. The 2880 × 2160 variant scales that crop.
Startup and recorder tests exercise both outputs in
private ARM guests. On a camera, only 2880 × 2160 at 23.98 and 29.97p
has been recorded, with the table loaded over USB.

**Native UHD.** All 93 request indices with unit sampling steps in both
axes configure a receiver width of 11760. All 40 with the narrower
3920-column receiver have a horizontal step of three. This survey covers
all 209 request entries. It provides no example of a 3840-column native
sensor readout. An undocumented sensor mode remains possible.

The disabled helper uses S03 as its source. Its original 6364 rows
start at 1273. Centering a 2208-row strip moves the start to 3351.
At 930 clocks per line and 72 MHz, those rows take 28.52 ms before
overhead. A separate sensor replay tests the timing
adjustments needed at 23.976, 24, 25 and 29.97 fps. Both S03 and S08
run out of rows at 60p under the tested clocks.

The recorder test supplies a compact strip from a
synthetic full-width pattern. It verifies an unscaled 3840 × 2160
center crop, a 3.03× horizontal crop relative to 11648 still pixels.
The two even horizontal origins under test are 3960 for the 11760
window and 3968 for the 11776 padded input. Sensor timing, physical
field of view, color alignment, a sustained crop producer and recording
remain open.

---

## 3. Higher Video Resolutions (`5.2K` / `5.7K` / `6K` / `8K`) Feasibility

The estimates below are earlier extrapolations for larger formats. They use
assumed encoder limits and row times. For S03 and S08 use the measured
timing inputs and replay results above.

1. **Topaz XP4 Hardware Video Encoder (MVE / HEVC & AVC)**:
   - XP4 is a 4K60-class encoder (`4096 x 2160` max standard profile; ~`530 Mpx/s` ceiling).
   - Hardware 4K HEVC encoders typically cap horizontal line buffers at **`4096 px`**, which blocks `5.2K` (`5184`), `5.7K` (`5760`), `6K` (`6000`/`6240`), and `8K` (`7680`/`8192`) unless verified otherwise on silicon.
   - Resolutions with `width <= 4096` (such as **`3840 x 2880`** 4K 4:3 Open Gate, **`4096 x 3072`** 4.1K 4:3, **`4096 x 2160`** DCI 4K, and **`4096 x 1716`** 2.39:1 CinemaScope) remain within the `4096`-pixel width boundary.

2. **Earlier 1:1 row-time estimates** (13.2 or 11.08 µs, depth assumptions unconfirmed)
   - **2.39:1 CinemaScope (`1716` rows)**: `22.6 ms` 12-bit (`44.2 fps`) / `19.0 ms` 10-bit (`52.6 fps`) -> **24/25/30p 12-bit or 50p 10-bit possible on sensor**.
   - **5.2K / 5.3K (`2916-2988` rows)**: `38.5-39.4 ms` 12-bit (`25.4 fps` max) / `32.3-33.1 ms` 10-bit (`30p`) -> sensor marginally handles 24/25p, but encoder width `> 4096` is likely hardware-blocked.
   - **5.8K 2.35:1 (`5888 x 2496`)**: `32.9 ms` 12-bit (`30.4 fps`) on sensor, but encoder width `> 4096` is likely hardware-blocked.
   - **6K / 6.2K (`3375-4160` rows)**: `44.6-54.9 ms` 12-bit (`< 22 fps`) -> **sensor too slow for 12-bit 24p**.
   - **8K (`4320` rows)**: `57.0 ms` 12-bit (`17.5 fps`) / `47.9 ms` 10-bit (`20.9 fps`) -> **physically impossible on IMX461** (8K requires the faster dual-readout sensor + XP5 8K encoder in newer bodies).

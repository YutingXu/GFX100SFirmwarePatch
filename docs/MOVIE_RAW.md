# GFX100S 2.13 movie RAW tests

The `movie_raw` build group adds RAW 4K, RAW 3K and RAW 2.3K to FILE FORMAT in the movie menu (stored in setting `7ed`). They record compressed RAW to the card. A camera has recorded one clip, RAW 2.3K on 22 December 2026: 5 seconds at 23.98p, all 120 frames, 37.6 MB/s. By the numbers the frames match a RAW photo of the same scene. On 23 December 2026 converted frames of it were looked at as pictures: a natural picture, no faults seen at 200 %. **RAW 4K, RAW 3K, 25p and 29.97p have run in simulation only.** The camera can't play these clips. Everything after the next two sections is older groundwork and does not depend on that group. A successful Playback check alone says nothing about the signal at HDMI.

## What the format is

A RAW clip is an ordinary `.MOV` file on the card. In place of H.265 pictures it holds one RAW picture per frame, straight from the sensor, before white balance, film simulation, noise reduction and sharpening. The sound is the camera's normal 24-bit, 48 kHz stereo.

| | |
|---|---|
| Picture | Bayer RAW (RGGB), one colour a pixel, from the full 16:9 width of the sensor for RAW 4K. The sensor itself delivers every movie at about a third of its photo resolution in each direction |
| Bit depth | Stored as 16-bit numbers. The sensor delivers about 11 to 12 real bits in movies |
| Compression | Fujifilm's own lossy compressed RAW, made by the same unit that compresses RAF photos. RAW 2.3K takes 4 bits a pixel, about 3 : 1 against 12-bit. RAW 4K and RAW 3K take 3.2 bits at 24p, about 4 : 1 |
| Container | QuickTime MOV, picture track named `gfrw`. This name is ours, no other program knows it |
| Not in the file | White balance, ISO and shutter speed. The DNG files carry a daylight white balance, set your own when developing |
| What opens it | Only `tools/movie_raw.py`. QuickTime Player, Final Cut, Premiere and Resolve do not know the picture track. This is not ProRes RAW or Blackmagic RAW |
| What you get | One uncompressed 16-bit DNG for each frame, with frame rate, time code and clip name, and the sound as `sound.wav` |

### DNG frames and sound on a Mac

In Terminal, once:

```sh
python3 -m venv ~/gfxraw
~/gfxraw/bin/pip install numpy rawpy
```

Copy the clip to the Mac first, then for each clip:

```sh
~/gfxraw/bin/python tools/movie_raw.py CLIP.MOV CLIP-dng
```

The folder then holds `CLIP_000000.DNG` and so on, and `sound.wav`. Programs that take an image sequence of DNG files, such as Resolve, After Effects or Lightroom, are meant to open it. Set the sequence to the frame rate of the clip and lay the sound under it from the first frame. So far the files have only been read back with LibRaw and macOS, not in those programs. A minute at 24p needs 24 GB for RAW 4K, 15 GB for RAW 3K and 8.6 GB for RAW 2.3K.

## Recording compressed RAW

All three need a 4K 16:9 setting with open gate off. Every other setting records a normal clip and says CLIP IS NOT RAW. Full HD uses other sensor buffers.

| Row | Picture | Rates | Bits a pixel | To the card, with sound | Card |
|---|---|---|---:|---:|---|
| RAW 4K | 3840 x 2166, 99 % of the movie picture | 23.98, 24, 25p | 3.2 (3.0 at 25p) | about 82 MB/s, 84 at most over time | V90 |
| RAW 3K | 3072 x 1728 from the middle | 23.98 to 29.97p | 3.2 (3.0 at 25p, 2.5 at 29.97p) | about 53 MB/s | V60 |
| RAW 2.3K | 2304 x 1296 from the middle | 23.98 to 29.97p | 4.0 | 38 to 40 MB/s, 47 to 50 at 29.97p | V60 |

RAW 4K has 2166 lines and not 2160, because 3840 x 2160 is a size the camera's Playback knows: it would hand the RAW data to its H.265 decoder. The header and each picture's own record carry the true size.

**When the card is too slow.** The camera holds eight seconds of film while it writes. For RAW 4K and RAW 3K, as soon as more than three of them are in use the pictures are compressed harder step by step, down to 2 bits a pixel, and go back once the card has caught up. If the card still falls behind, stock's own stop for a slow card ends the clip with its warning. The seconds already recorded are written out, so give the camera time while the card light is on, up to about 15 seconds. The clip is a normal, complete file.

How long a clip lasts, calculated from three photos and the buffers, not measured:

| Speed the card really holds | RAW 4K | RAW 3K | RAW 2.3K |
|---|---|---|---|
| 90 MB/s, what a V90 card promises | no limit | no limit | no limit |
| 80 MB/s | no limit, a little harder compression | no limit | no limit |
| 60 MB/s, what a V60 card promises | most scenes no limit at about 2.4 bits. Noisy scenes at least 23 s | no limit. Noisy scenes at 29.97p at least 45 s | no limit |
| 55 MB/s | at least 19 s | no limit at 24p for most scenes. Noisy scenes at 25p about 2 minutes, at 29.97p 30 s | no limit |
| 45 MB/s | about 15 s | 28 s and more, 18 s at 29.97p | no limit to 25p. At 29.97p about 1 minute |

"No limit" means until the card is full. The highest speed measured in this camera is 62.6 MB/s over 60 seconds, in slot 1 over the older UHS-I bus. A faster card has not been measured. Use a V90 card in slot 2 for RAW 4K. With the camera set to write movies to both cards, the slower card decides.

**What the stronger compression costs.** Tested on the computer with this camera's own photos cut to movie size. At ISO 1600 the darkest tones (0.1 % of white) lose 0.4 to 0.7 stops at 3.2 bits, against 0.1 to 0.4 at 4 bits, and up to 1.5 stops at 2 bits. From 1 % of white upwards the loss stays under 0.2 stops at 3.2 bits. At ISO 100 the picture is so clean that every size loses its deep shadows, RAW 2.3K too: 4 to 5.5 stops at 0.1 % of white and 3 to 4 at 1 %. So expose RAW movies as bright as the highlights allow.

The viewfinder still shows the whole UHD picture. For RAW 3K and RAW 2.3K an amber line marks the recorded middle, 79 % and 60 % of the width and height. Its place is calculated, not yet checked against a clip. With the digital stabiliser on (IBIS/OIS + DIS) there is no line, because stock then shows a picture 1.104 times tighter that also moves. RAW itself is never stabilised digitally. The remaining time on the display counts with the RAW rate. A RAW clip stays on the card it began on.

The recorder's sensor frames go through the unit that compresses still RAW files. The compressed frames take the place of the H.265 frames in the normal MOV. Sound, index and the stop for a slow card stay stock. Each sample is a 64-byte record (`ProRawFrame` in `payload/src/pro_movie_raw.c`) and then the bytes a still RAF holds.

```sh
python3 tools/movie_raw.py CLIP.MOV OUTDIR          # one DNG per frame, and the sound
python3 tools/movie_raw.py CLIP.MOV --info          # frames, gaps, sizes, times
```

The report starts with COMPLETE, INCOMPLETE or BROKEN. INCOMPLETE lists the frames with no picture. BROKEN means the camera never closed the file. It is then searched for whole frames, and the sound is lost. A frame that failed keeps its record with no picture, so the sound stays in step. The first frame decides: if it fails, or a photo is still being compressed, the clip is a normal one. After four failures in a row or eight in a clip the compressor is left alone and the rest of the clip has no pictures. `--cfa` and `--black` set the colour order and black level of the DNG files. RGGB and 4080 are the defaults. RGGB was measured on the first clip against a RAW photo.

[Fujifilm's GFX100S guide](https://app.fujifilm-dsc.com/en/manual/gfx100s/gfx100s_nfg_en_s_f.pdf#page=16) describes simultaneous HDMI RAW and processed SD recording. The [launch specification](https://www.fujifilm-x.com/en-us/news/more-than-full-frame-fujifilm-announces-new-fujifilm-gfx100s-mirrorless-digital-camera/) gives a 12-bit external recording example. The camera's internal packing, bit alignment, black levels, Bayer phase and buffer lifetime must be established independently. An intermediate Bayer buffer could be useful even if the HDMI transmitter uses a different layout.

## What the observer measures

Build with `--profile full --feature-tests`. The existing rear-display callback samples the recorder at most once per eight display commits while the known mode 6 session is present. It reads only fixed RAM fields. Display inactivity can leave the report unchanged. The sampler does not follow the reported addresses, alter the camera mode or copy pixels. No processing time or source frame rate can be derived from its counts.

| 2.13 field | Interpretation |
|---|---|
| `0x01C9843C` and `0x01C9843D` | The first byte selects F-Log output routing (`eFlogOut`). The second byte selects the HDMI RAW mode (`eModeHdmiRawOut`). |
| `0x02F3BDEC`, `0x02FECD64`, `0x02FA30C8` | The recorder, pool and first session must match the recorded controls. A different allocation will give no sample. |
| `0x02F3C88C`, `0x035059E4` | Output size, nominal rate and sensor request. |
| `0x02A1D1E0` | Published source descriptor. Retains the candidate CPU mapping and both 64-bit physical addresses as numbers. |
| `0x02F3CDC8 + 0x7FE0 × i` | Ten notice records. A matching index and start address identify the row pitch and published span. |

The sampler rejects changes to the source and configuration between two reads. This catches some torn observations but cannot grant ownership of a live slot. The desktop controller reads `telemetry.formats.movie.raw_watch` with `hw_status(include_formats=True)` and matching active-slot symbols. It checks the observer code and reads the slot record twice. Version 3 uses a 268-byte record. The first four words hold the sequence, version, invalid-pair count and unstable count. The next three groups of 20 words summarize the selected HDMI RAW modes. The last three words hold the latest F-Log route in each group. Check the sample count before interpreting the route. A group can include more than one F-Log route. The log is volatile. Each bucket counts accepted samples, observed address changes, seen slots and unmatched records. The geometry describes the most recent accepted sample. A stale or empty entry is inconclusive. Playback RUN ALL leaves these observations alone.

### F-Log routing and HDMI RAW

The 2.13 handler at `0x02168C84` searches eleven rows at `0x01587530` by key. The adjacent bytes at offsets 4 and 5 go to two different setters. The stores at `0x01161A24` and `0x01161AA8` update the output route and RAW mode respectively. The corresponding diagnostics identify the two fields by name. The displayed order comes from the choice table at `0x015373D0`.

| Menu rows, zero based | F-Log routing codes in display order | HDMI RAW setting |
|---|---|---|
| 0–4 | 0, 1, 4, 3, 2 | 0 |
| 5–7 | 5, 6, 7 | 1 |
| 8–10 | 5, 6, 7 | 2 |

Version 3 accepts only these eleven pairs and rechecks both bytes for stability. Version 1 required equality and version 2 kept an extra bucket for unequal pairs in the range 0–2. Both older formats missed all six external RAW choices. Their saved counts cannot be reinterpreted as complete histories.

Two on-camera clips, one DCI and one UHD at 29.97p, held the pair (1, 0) in all six register captures. The first observer skipped 36 and 35 samples respectively. In a custom UHD HLG take the stock routing selection changed from row 1 to row 0. The new pair was (0, 0) on all three reads. The same HDMI RAW setting, off, applied throughout. This experiment does not verify a connected recorder.

The controller can also request one immediate sample with `hw_status(include_formats=True, include_movie_source=True)` during recording. Check `telemetry.formats.movie.source_snapshot`. This works independently of the record format on supported, matched builds. It checks the recording state, re-reads the configuration, source and corresponding notice, and never accesses a pixel address. A stopped recorder, unstable data or unmatched slot gives no usable sample.

The immediate controller read on a third clip returned idle before and after recording. During capture it returned a 4,096 × 2,160 output at 29.97p with source request 91, slot 7 and the (1, 0) pair that the earlier controller marked unclassified. The still submit counter stayed unchanged on all three clips. That observation covers only the monitored still call site. It cannot exclude shared hardware elsewhere in the movie path.

### Version 3 hardware retest

The Quick Boot HIL build recorded two UHD 29.97p takes at the custom 75 Mb/s setting. Each immediate read agreed with the observer on the route and HDMI RAW mode. The first observer skipped the (1, 0) pair. V3 accepted it on the camera.

| Take | Pair on both live reads | Samples added | With matching notice | Unmatched | Invalid or unstable |
|---|---|---:|---:|---:|---:|
| Custom HLG | (0, 0) | 35 | 34 | 1 | 0 |
| Original output route with bitrate override | (1, 0) | 44 | 43 | 1 | 0 |

The HDMI RAW off counter advanced from 0 to 35 to 79. The unmatched counter went from 0 to 1 to 2. Subtract the start record from the parked record for each take. The cumulative slot mask spans both routes. The observations are samples of descriptor state and cannot be used to count dropped movie frames. Neither external RAW bucket advanced. The still compressor stayed at one submission across both clips. HDMI negotiation, access to source pixels and compressed movie recording to SD or USB remain unverified.

### Controlled comparison on a test body

1. Use the same stock UHD frame rate, exposure and short recording length for each take. Preserve a baseline with HDMI RAW off. Stop, allow card writes to finish and save the report before changing settings.
2. For each available compatible recorder, confirm its input format independently. Select the matching HDMI RAW setting and repeat. Collect the status after each take within the same boot. A selected menu value alone cannot confirm a negotiated stream.
3. Compare slot turnover, request, pitch, span and active row width. The next engineering step is establishing a frame-completion event and a lease that survives a copy. Validate phase and depth against a recorded chart before any live route. An unattended reader must never chase a reported physical address.
4. Keep the [USB data-role test](USB_RECORDING.md) separate from recording. A computer receiving data and a camera hosting a drive require different USB roles. USB-C MODE is unnecessary for these menu tests.

### What the stored controls establish

Two later stock UHD and two later DCI snapshots with request 91 each supplied ten notices. Each source started 540,800 bytes into its slot and declared 7,774 active bytes per row, 8,192 bytes of pitch and 2,208 rows. The matching notices cover 2,204 rows. This leaves 32,768 bytes of unexplained difference. It cannot be resolved by dropping four rows from either end without pixel evidence. These controls predate the simultaneous HDMI observation. The emulator injects the paired menu values independently. The stock metadata routine and the resize memory calls are insufficient evidence of an accessible HDMI payload.

## Fuji still compression and movie RAW

Use the full `--feature-tests` build. **Playback → LSRAW TEST → RUN GROUP** runs eight checks on private data with Live View off. The checks read three fixed 2.13 call sites to confirm the expected path from the still wrapper to the driver. They model its parameter rules. The stock setup function can issue register writes even on failure, so only the offline emulator calls it for test inputs.

| Option | Expected behavior |
|---|---|
| SOURCE | The observed 7,774-byte active row would contain 3,887 two-byte lanes. Reject that width because it is indivisible by 24. |
| 4K LOSS | Test a 3,840 × 2,160 lossless candidate at (24, 24). The byte offset is 196,656, with five 768-sample blocks across and 360 groups of six rows. |
| 4K RATE | Test the same window with the mode-2 lossy budget of 3,072 per side. This is a configuration check. |
| DEPTH | Model acceptance of codes 0, 1 and 2 and rejection of 3. Request 91 selected code 2 in all stock replays. That gives no measurement of actual sample precision. |
| PITCH | Reject rounding up to 3,888. The extra column exceeds the observed active width and 2,208 rows exceed the notice. The coded 4,608 lanes also exceed the 4,096-lane pitch. That difference is advisory. Stock setup alone accepts this case. |
| OFFSET | Reject a 22-lane left offset on alignment and a 2,204-row height on divisibility by six. |
| 1080P | Check a 1,920 × 1,080 window at (984, 564), including 2,304 coded lanes. |
| CADENCE | Model eight serial jobs against 30,000/1,001 and 24 fps. The simulated queue misses six and one deadlines, respectively. These counts use synthetic durations. |

### Reading an actual still job

1. With the matching build and controller, read `hw_status(include_formats=True)` and save `telemetry.formats.raw.lsraw_watch`. An empty record is expected before a qualifying still. Keep the project RAW override at stock for a baseline.
2. Take a normal losslessly compressed RAW still. After the card is idle, read the record again in the same boot. Check that the call count advanced and the last result succeeded. Repeat with compressed RAW if available. The records are per firmware slot. **RUN ALL** never creates a still or clears these counters.
3. Compare the actual width, height, pitch, configured depth code, budget, output bytes and estimated duration. The 96-byte observer times the existing stock submit-and-wait call at `0x02298560`. It includes scheduling and completion waits. It excludes upstream sensor readout, parameter building and downstream RAF/card writing. A successful observation requires a nonzero stock return, an affirmative result byte and a positive size within the destination capacity. Min and max times pool successful timed jobs across settings. Save the latest record for each shot.
4. Check `clock_valid` before using `last_us`. The estimate uses the 54 MHz timer and 10 ms software epoch. It drops torn, zero, implausible or unexpected-reload readings. A delayed timer interrupt can still bias an estimate by 10 ms. A still latency cannot establish movie throughput.

The first hardware control was a 16-bit lossless still. The observer returned 132,074,752 bytes in an estimated 132,690 µs. The RAF compressed strip had exactly that size, including the 80-byte header and length table. The 11,808 × 8,754 job used 11,808 input lanes per row with 12,288 coded columns. This demonstrates why coded width greater than input pitch alone cannot disqualify a window. It does not reveal how the hardware supplies the padding.

Two additional exposures on the same body used **SMALL** and **FAST**. Both selected the existing 16-bit lossy path at 2,304 per side. SMALL returned 53,065,184 bytes in about 133 ms. FAST returned 53,062,320 bytes in about 133 ms. The 111 µs difference falls inside the clock uncertainty. These settings have the same budget at this depth. Two stills cannot establish speed, image quality or sustained movie performance.

### Reusing the compressed still data

The two custom RAFs each decoded at 11,808 × 8,754. For each file, the comparison also reconstructed a 3,840 × 2,160 view from the first 2,160 rows of five 768-column compressed blocks starting at x = 3,840. It copied each block's quantizer entries and retained only a prefix of the encoded stream. The reference for each crop was the full decode of that same lossy file. No additional compression was applied.

| 16-bit choice | Complete RAF | 26% prefix payload | Different samples | 25% prefix |
|---|---:|---:|---:|---|
| SMALL | 55,109,600 B | 4,400,912 B | 0 of 8,294,400 | Decode failed |
| FAST | 55,108,272 B | 4,400,864 B | 0 of 8,294,400 | Decode failed |

The two successful payloads include the LSRAW header, lengths and quantizers. Repeating those sizes at 29.97p would require about 132 MB/s before filesystem, audio or container overhead. This experiment checks two still images with similar content. It gives neither a general stream boundary nor a throughput measurement. The shorter views failed offline with a LibRaw read error. No shortened file was written to the camera.

### Comparing a movie source

For a saved sample in `telemetry.formats.movie.raw_watch.buckets`, inspect `lsraw_candidate`. The controller checks request 91 at UHD or DCI 29.97p, the observed slot and matching notice, active width, byte alignment and the shorter of the two spans. It reports coded padding separately. It treats two bytes per lane and the even crop offsets as assumptions. The HDMI-off geometry can match the control. Other known menu states get an arithmetic comparison only. Some older controls lack a simultaneous reading of both menu fields.

The offline test covers 160 jobs using four saved controls with two descriptors, two compression policies and ten cases each. Adding `--pitch-control` exercises a further 16 jobs at 3,864 × 2,160 from (8, 24). All 16 passed setup with 4,608 coded columns and 4,096 input lanes per row, bringing the total to 112 accepted and 64 rejected. It records register-write intentions without starting the driver. Stock setup accepted all 16 centered UHD cases at its selected mode and all 16 centered FHD cases. A full-height 2,208-row case may pass setup but exceeds the matching notice. Actual motion recording still needs confirmed packing, Bayer phase, a completed frame with a verified lifetime, a bounded destination and a pixel comparison after a real encode. At 29.97p sustained completions must average one per 33.37 ms before allowing for storage overhead.

## Private frame and storage tests

**Playback → ROUTE TEST** validates an immutable frame with explicit generation, sequence, dimensions, stride, lengths and either packed MSB-first pairs or 12-bit codes in little-endian 16-bit words. Each destination exercises a staged writer. A revoked lease, short input, invalid sample or write failure discards the pending frame. Short writes can resume at byte granularity. A failed discard blocks new writes. The test sink holds 48 bytes. Even the full host test uses local files. The 24-byte conversion scratch is unsuitable for direct per-chunk device I/O. Batch transfers and measure stalls first.

**Playback → CODEC TEST** checks both packed DNG and a lossless JPEG strip using [T.81 Annex H](https://www.w3.org/Graphics/JPEG/itu-t81.pdf#page=136). Neighbouring Bayer columns use separate component predictors. A staged file reserves the first 416 bytes for the TIFF header, then fills that header after learning the strip length. The chart matrix is illustrative. This checks still frames, with no movie container, audio or recording clock. FR10 preserves 10-bit input. Reducing 12-bit samples to 10 bits first loses precision.

| Nominal UHD rate | Packed 12-bit MB/s | 16-bit lanes MB/s |
|---|---:|---:|
| 23.976 | 298.30 | 397.73 |
| 24 | 298.60 | 398.13 |
| 25 | 311.04 | 414.72 |
| 29.97 | 372.88 | 497.17 |

Each UHD image has 8,294,400 samples. The table uses decimal bytes, exact fractional rates and no padding, header, filesystem or audio overhead. At 29.97p a 100 ms interruption spans roughly 37.3 MB of packed data. A single [UHS-II bus](https://www.sdcard.org/developers/sd-standard-overview/bus-speed-default-speed-high-speed-uhs-sd-express/) peaks at 312 MB/s. At 25p the nominal margin is only 0.96 MB/s. At 29.97p two perfectly independent, evenly striped cards would each need 186.44 MB/s. Independent camera paths remain unproven. The [GFX100S USB-C port](https://www.fujifilm-x.com/en-us/products/cameras/gfx100s/) has a [5 Gb/s signalling rate](https://usb.org/usb-32-0). The observed device-mode connection provides no evidence of camera-side SSD enumeration or filesystem support.

Three disjoint UHD crops of one supplied 16-bit still, black-subtracted and rounded to 12 bits, required 7.41–8.07 MB per lossless DNG. Repeating those sizes at 29.97p would require 222–242 MB/s. Uniform random 12-bit codes expanded to 16.89 MB per frame. The desktop experiment used packed fallback for the latter. Losslessness is relative to the 12-bit input, and the reduced noise of a selected still could overstate compression available in actual video. No result measures the encoder speed on the camera.

## Reproduction

Use local stock controls, a matching 2.13 build and a full-size RGGB RAF. The first two commands require the Unicorn 2 headers and library, with optional `--include` and `--lib`. The file replays require NumPy and rawpy with LibRaw. Output files contain image data from the local RAF.

```sh
PYTHONPATH=. python3 tests/replay_raw_watch.py "$CARD/_build" "$RAM" "$UHD" "$DCI" "$OUT/raw-watch.json"
PYTHONPATH=. python3 tests/replay_lsraw.py "$RAM" --uhd "$UHD" --dci "$DCI" --pitch-control --json "$OUT/lsraw.json"
python3 tests/replay_lsraw_files.py "$RAF" --watch "$WATCH" --json "$OUT/raf-comparison.json"
python3 tests/replay_lsraw_files.py "$RAF" --keep-percent 26 --json "$OUT/prefix-comparison.json"
python3 tests/replay_raw_route.py "$RAF" "$OUT/frames" --sanitize
python3 tests/replay_ljpeg12.py "$RAF" "$OUT/frames"
```

The first command verifies saved register receipts and the two copies of the observer linked to the display. It tests the eleven valid pairs in the guest, plus invalid, idle, torn, stopped and unmatched cases. For the third command, set `WATCH` to the corresponding post-exposure status JSON. Supply multiple RAFs with a matching `--watch` for each file in order. It compares an in-memory view of five consecutive 768-column compressed blocks with the same region in the full LibRaw decode. By default the full compressed blocks remain available. The fourth command limits each one to a prefix, rounded up to 16 bytes. A short prefix can fail to decode or cause sample mismatches. A successful byte count includes tables and potentially unused trailing data. A percentage that works on one image can fail on another. For a lossy RAF the reference is the already compressed still. The last two commands compare decoded samples to the quantized 12-bit source, including the fallback test. Sample equivalence alone does not qualify a live recorder.

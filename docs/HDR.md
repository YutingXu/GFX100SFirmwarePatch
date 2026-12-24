# HDR still export on GFX100S 2.13

**Desktop export accepts an original GFX100S RAF alone or a RAF and matching full-resolution camera JPEG.** The RAF-only command uses the camera's embedded preview at its stored resolution. In the camera, JPEG QUALITY > ULTRA HDR adds a gain map to the saved JPEG. It is off by default and has only been replayed offline so far.

## Export one pair

Use a local copy of a large, full-resolution RAW+JPEG capture. From the repository root on macOS, use Python 3.10 or later with a C compiler available as `cc`. Install the optional photo dependencies once in a virtual environment.

```sh
python3 -m venv .venv-hdr
.venv-hdr/bin/python -m pip install numpy Pillow rawpy
.venv-hdr/bin/python tools/export_ultra_hdr.py "photos/frame.RAF" "photos/frame.JPG" "photos/frame HDR.jpg"
```

The third argument must be a new `.jpg` or `.jpeg` path in an existing directory. The command verifies the result, then publishes it with an exclusive hard link. Use a filesystem that supports hard links, such as APFS. Both inputs stay unchanged. The export keeps the original Exif, including camera and lens identifiers, and the XMP rating. Review that metadata before sharing.

The default highlight threshold is 3/16 of the decoded RAW code range, or 12,288 black-subtracted counts for the tested 16-bit capture. This is a rendering choice. Append `--white 8192` for a lower threshold that boosts more highlights, or `--white 16384` for a higher one. Use a new output filename each time. If the frame has no usable highlights above the threshold, the command leaves the original SDR file alone.

* File names can differ. The RAF preview and JPEG must agree on camera model, body serial, shot counter, timestamp, orientation, shutter, aperture and ISO. The command reads the actual RAF crop and per-capture black levels. It needs no sidecar files, precomputed alignment, firmware dump or emulator.
* Use a stored landscape raster, including a JPEG displayed upright by Exif rotation, with both dimensions divisible by eight. The tool assumes a centered, unscaled camera crop before geometric correction. Small, resized, edited, metadata-stripped or already packaged images are unsupported.
* Registration compares local green-channel gradients. It fits an affine and radial correction with at least 12 training tiles and checks at least 12 other tiles. Both sets must span half of each image dimension. It keeps a centered fit if that is at least as accurate and passes validation. A 90th-percentile error of four pixels or more, weak image detail or any sample outside the active rectangle stops the export.
* The command builds the project's Bayer sampler, gain JPEG encoder and `pro_still_export` in a temporary directory. It checks the original JPEG scan and metadata, the MPF offsets, XMP gain length and ISO parameters. Pillow independently decodes the gain JPEG. The command rejects an empty map or more than four codes of error.

On the tested 11,648 × 7,768 pair, the command exported a 45,410,651-byte JPEG. Independently decoding all 90,481,664 SDR pixels with Pillow produced identical RGB bytes in the original and exported versions. macOS ImageIO recognized the ISO gain map and reported 8× headroom. The peak of the 1,456 × 971 extended-linear HDR render was 5.014× SDR white. ImageIO's two SDR decodes differed by up to 0.0091 in linear sRGB on 1,490,944 unscaled samples, about one sRGB code near white. The stored SDR scan was byte-identical.

## Export from one RAF

Use the same environment and supply the RAF and a new output path. The optional `--sdr-out` saves a byte-for-byte copy of the original embedded JPEG. Both outputs retain camera metadata including identifiers.

```sh
.venv-hdr/bin/python tools/export_ultra_hdr.py --embedded "photos/frame.RAF" "photos/frame HDR.jpg" --sdr-out "photos/frame SDR.jpg"
```

The preview must be a proportional reduction of the active RAW crop. Both rasters must have dimensions divisible by eight. The command estimates displacement on the preview, validates it on independent tiles in native sensor pixels, and applies the full-resolution Bayer sampler. It then downsamples linear green values before computing gains and rechecks alignment against the preview. A mismatched aspect ratio, insufficient scene detail, failed registration or empty gain map stops export. Some RAFs have two trailing NUL bytes after the XMP end marker. Only the packaged copy replaces them with XML whitespace. The camera JPEG scan stays intact and the command compares every RGB pixel in the SDR decode before saving.

For a preview covering the full active crop, the sampler has no spare rows or columns. The exporter checks the fitted translation against both edges of each axis using the sampler's fixed-point rounding. It moves the whole grid by the smallest required translation while retaining the fitted lens correction. If the two edges cannot fit together, export stops. The held-out accuracy test applies to the adjusted model and the C sampler checks every cell.

Three indoor RAFs with 11,648 × 8,736 active samples produced 4,000 × 3,000 JPEGs and 500 × 375 gain maps. The default threshold affected only four cells per image. With the optional `--white 6144` rendering choice, 10,376–12,978 cells received gain. This threshold uses black-subtracted counts from those 16-bit decodes and has no absolute brightness calibration. All 36 million SDR pixels matched the originals. macOS ImageIO recognized the ISO maps and reported 8× metadata headroom. The measured peaks in the 500 × 375 HDR renders ranged from 1.91× to 2.04× SDR white.

For the real-file regression set `HDR_EMBEDDED_RAF` to a compatible local RAF and run `.venv-hdr/bin/python tests/test_hdr_export.py`. The separate macOS 15+ check takes the saved SDR and HDR JPEGs in that order.

```sh
cc -O2 -std=c11 tests/check_export_imageio.c -framework CoreFoundation -framework CoreGraphics -framework ImageIO -o /tmp/check_export_imageio
/tmp/check_export_imageio "photos/frame SDR.jpg" "photos/frame HDR.jpg"
```

## Read a saved capture over USB

`tools/card_ultra_hdr.py` uses the existing `hw_mcp` card reader and the desktop exporter above. Use a completed capture on an idle card. The command only requests `hw_card_list` and `hw_card_read`. It leaves camera controls, Live View and the original files alone. Processing and the new JPEG stay on the host.

When a controller already owns the connection, reuse its `HilMcpServer` in the same Python process. Give `--stem` the exact folder and filename without the extension. This selects the matching `.RAF` and `.JPG` even if there are higher file numbers. The call returns the verified per-file and per-chunk receipts and leaves the session open.

```python
from tools import card_ultra_hdr

receipts = card_ultra_hdr.main([
    "--slot", "2", "--stem", "DCIM/103_FUJI/DSCF0001", "frame HDR.jpg",
], server=server)
```

To identify a new shot without entering its number, save the inventory before capture. Run the second call once the camera has finished saving one RAW+JPEG pair. Each output must be a new local path.

```python
card_ultra_hdr.main(["--slot", "2", "--snapshot", "DCIM/103_FUJI", "before.json"], server=server)

# After one completed RAW+JPEG capture
receipts = card_ultra_hdr.main(["--slot", "2", "--since", "before.json", "new HDR.jpg"], server=server)
```

`--since` also accepts an existing successful `hw_card_list` controller receipt for the same slot and folder. It requires exactly two additions with matching stems. A partial pair, duplicate names, additional files, changed sizes or removed entries stop the export. The reader checks the difference again after transfer. If several photos arrived, choose one with `--stem`.

For a standalone connection, make `hw_mcp` importable and supply the existing `gfx100s_live_loop` executable. Here `FUJIMOD` points to the companion checkout. Replace the sample slot and names with the saved capture. You can also supply the two paths explicitly as shown below. For a preview-based export, omit the JPG input and add `--embedded`. An optional `--cap` forwards a card-files capability JSON path.

```sh
PYTHONPATH="$FUJIMOD/research/gfx100s-pro" .venv-hdr/bin/python tools/card_ultra_hdr.py \
  --live-loop-bin "$FUJIMOD/target/release/examples/gfx100s_live_loop" \
  --slot 2 DCIM/103_FUJI/DSCF0002.RAF DCIM/103_FUJI/DSCF0002.JPG "frame HDR.jpg" --white 6144
```

The reader checks every requested range, path, slot, byte count and SHA-256 digest in temporary storage. It verifies the assembled file and checks the listed size again before export. These checks cannot detect a same-size replacement on the card during transfer. The regular shot identity, registration and gain checks still apply.

`python3 tests/test_card_ultra_hdr.py` runs offline. For the optional saved-transfer test, set `HDR_CARD_REPLAY` to a directory with one post-shot `hw_card_list` and the matching `hw_card_read` records named `*-reply.json`, their part files, the source RAF and JPG, and the desktop outputs `expected.jpg` and `expected-embedded.jpg`. Include the pre-shot receipt as `before.json` to exercise both pair selectors at the default threshold. The older single-inventory fixture uses `--white 6144`.

The recorded highlight shot added one pair to 920 directory entries. Both selectors verified 17 RAF and six JPEG chunks and matched the full 45,095,438-byte desktop HDR output exactly. This replay uses the real server handler with a local transport. Live use of the automatic selectors remains unverified.

## Camera integration

Both ordinary ARM slots contain a [single-call Ultra HDR save path](JPEG_WRITER.md) from Bayer16 through registration, gain JPEG encoding, packaging and the stock card writer. A [two-stage handoff](JPEG_WRITER.md#producer-and-writer-handoff) can also encode the gain map before the JPEG is ready and release the RAW workspace. The four-argument writer receives only an explicitly offered render. No live caller supplies that offer or redirects the stock save. Camera source mapping, calibration, cache handoff and buffer lifetimes remain unverified. JPEG QUALITY controls only SDR compression. HLG and PQ still encoding also requires an independent Main10 encoder.

A hardware run read a FAST RAF (55,108,272 bytes) and its original 11,648 × 7,768 JPEG (43,655,148 bytes) from Slot 2. All 13 read receipts and both directory size checks passed. The selected 6,144-count reference gave 81,900 boosted cells and a 43,720,288-byte Ultra HDR JPEG on the host. ImageIO recognized the ISO map and rendered a 4.78× peak at 1,456 × 971. All 90,481,664 SDR pixels and the Exif bytes matched the camera JPEG. In offline replay, the installed and V3 builds reproduced the file byte for byte from both ARM slots on both simulated drives. The physical card received no HDR write.

### Replay a verified card transfer

For an offline test, keep local copies of the same two card originals and save the controller's returned `receipts` with `json.dump(receipts, stream)`. Use the two-file version of the export above. The test reads only the supplied local files. Give it the same white setting as the desktop export.

```sh
PYTHONPATH=".:$FUJIMOD/research/gfx100s-pro" python3 tests/trace_jpeg_writer.py "$RAM" \
  --build "$BUILD" --hdr-card "$RAF" "$JPEG" "$RECEIPTS" \
  --hdr-white 6144 --expect-hdr "$DESKTOP_HDR" --include "$INCLUDE" --lib "$LIB"
```

The runner checks the card slot and paths, chunk order, sizes and SHA-256 digests. It recreates the crop and registration from the verified files in a temporary folder. It uses the same independent held-out tile check and ARM writer comparison as `--hdr-pair`. Each firmware slot must supply the expected JPEG to both simulated drivers. No camera session is opened. This test also uses NumPy, rawpy, Pillow and the sibling controller's RAF parser.

Add `--handoff` to either paired command to require both producer and writer entry points and exercise both save routes. Use a matching feature-test build that retains the offer and cancellation functions. With `--expect-hdr`, the runner requires eight complete byte comparisons across the two slots, two routes and two simulated drives. Earlier builds can still run the direct-lease replay without this flag.

An optional `--hdr-job "$FIELDS"` adds a [post-save route check](JPEG_WRITER.md#post-save-evidence) using a complete passive receipt. The observed RAW+JPEG job flags caused both linked slots to preserve the original JPEG in that test. The successful HDR comparisons use controlled flags in a separate run. The camera still needs a live owner for the Bayer data and JPEG mappings, a verified call-time route and a completion boundary for release.

### Comparing a full capture with both ARM slots

On a paired 16-bit SMALL RAF and 11,648 × 7,768 camera JPEG, `--white 6144` boosted 89,205 of 1,413,776 cells. This is a test reference for a dim scene. At the default 12,288 the same pair boosted 28 cells. With 6,144, the encoder produced a 67,188-byte gain JPEG and 43,713,907 bytes overall. Independent gain decoding differed by at most two codes. macOS ImageIO recognized the ISO gain map and measured a 4.76× peak on the 1,456 × 971 HDR render. Its sampled SDR render matched the original on 1,490,944 pixels.

Each of the two emulated ARM slots submitted identical JPEG bytes on both simulated drives. Repeat the paired writer check with the registration file, saved capture receipts and explicit white level used for the desktop output. `--expect-hdr` compares every submitted chunk, rejects extra or missing data and requires four successful comparisons.

```sh
PYTHONPATH=. python3 tests/trace_jpeg_writer.py "$RAM" --build "$BUILD" \
    --hdr-pair "$RAF" "$JPEG" "$FIT" --hdr-white 6144 --expect-hdr "$DESKTOP_HDR" \
    --include "$INCLUDE" --lib "$LIB"
```

### Lossless capture with bright highlights

The Quick Boot HIL test saved a 16-bit lossless RAF and its camera JPEG. The still monitor reported 132,707,024 bytes, exactly the length of the compressed RAF strip. The desktop exporter and both emulated ARM slots produced the same 45,095,438-byte Ultra HDR JPEG. Both simulated drives matched on each slot. The camera saved the source pair only.

The two-stage replay of the same pair used a 2,827,552-byte linear grid and 1,413,776 gray bytes. After encoding, it revoked guest access to the decoded RAW, registration, grid and gray pages. The writer needed only 74,003 bytes of gain JPEG and 56 bytes of map metadata from that step. Its input still included the 45,020,226-byte camera JPEG and a separate buffer for the completed file. The eight submissions matched the desktop export exactly. These sizes describe one capture. Textured highlights can require more compressed space.

At the default 12,288-count threshold, 80,245 of 1,413,776 cells received gain. Median registration error was 1.18 native pixels and the 90th percentile was 2.44 on 67 independent tiles. The gain JPEG had at most two codes of error. All 90,481,664 SDR pixels and the Exif payload matched the original. macOS ImageIO read the ISO map and measured a 5.13× peak in the 1,456 × 971 linear HDR render. The 419 fully white 8 × 8 SDR blocks all received more than 4× gain. No adjacent pair of those blocks differed by 22 gain codes or more. This shows a brightness increase. The white areas alone provide little evidence of additional texture.

The same RAF exposed a one-pixel overrun in the initial preview fit near the top edge. With the bounded translation the 90th-percentile error was 3.76 native pixels, below the four-pixel limit. The final preview check measured 0.87 preview pixels. All 12 million decoded SDR pixels matched and 9,683 of 187,500 cells received gain at the same threshold.

## Which file to use

For sharing, choose one Ultra HDR JPEG. A viewer that ignores the gain map gets the conventional JPEG. Actual HDR display depends on the viewer, operating system and screen. [Android 14 and later](https://developer.android.com/media/grow/ultra-hdr/display), [Apple Adaptive HDR](https://developer.apple.com/videos/play/wwdc2024/10177/) and [Adobe Lightroom](https://helpx.adobe.com/lightroom/desktop/edit-photos/hdr-output.html) support gain-map workflows. Editing, recompression and metadata removal can discard the map.

The offline API in `payload/src/pro_still_export.h` selects one primary rendition. JPEG quality remains independent. The separate SDR option reuses the stock JPEG. An invalid request returns zero files so the caller can keep the original save.

| Primary | Separate SDR option | Intended use |
|---|---|---|
| SDR JPEG | Off | Ordinary stock output |
| Ultra HDR JPEG | Off or on | Adaptive display with the original SDR image embedded |
| HLG HEIF | Off or on | A workflow that accepts scene-relative HLG stills |
| PQ HEIF | Off or on | A workflow that accepts display-referred PQ stills |

[HLG and PQ](https://www.itu.int/dms_pubrec/itu-r/rec/bt/R-REC-BT.2100-3-202502-I%21%21PDF-E.pdf) specify different transfer functions. HLG video playback alone does not establish HLG still support. Here both still variants use HEVC Main10 inside HEIF with the [Fujifilm .HIF extension](https://app.fujifilm-dsc.com/en/manual/x100vi/menu_shooting/image_quality_setting/). The optional SDR companion is useful for viewers that cannot open HEIF.

## Color and capture

The [recording LUT](ISP.md) determines which look can reach the saved SDR image. A selected film simulation, USER .CUBE or BAKE+MON can be retained. MONITOR is preview-only. Custom films, baked LUTs and Open Log share the same custom color stage. The most recent explicit choice wins.

For a single registered exposure, `gfx_pro_uhdr_prepare` averages black-subtracted linear luminance over each 8 × 8 region, with support for already reduced and pitched sources. The first version applies a highlight-only boost of `clamp(log2(Y / diffuse_white), 0, 3)` stops. The provider must supply a calibrated diffuse white and luminance registered to the final crop, lens correction and orientation. Gain is scalar with zero offsets. It preserves the grade in the base JPEG and avoids reversing deliberate color and tone changes. It cannot restore missing chroma, recover sensor clipping or reconstruct detail smaller than a gain-map cell from clipped SDR pixels. The three-stop ceiling is a rendering choice, not a measured dynamic-range gain.

The prepass retains only the compressed map. A full-size 1,456 × 1,092 16-bit luminance grid takes about 3.03 MiB and its 8-bit map takes 1.52 MiB. The completed output needs its own contiguous allocation. A grid with no usable highlight gain falls back to SDR. The application must give every capture and every distinct render a nonzero identifier and hold the prepared map immutable until both card transfers complete. `gfx_pro_uhdr_finish` checks these identifiers and geometry, accepts up to 16 mapped JPEG fragments, preserves the primary scan and Exif prefix and adds XMP, ISO gain-map metadata and the MPF index. The older paired 8-bit test helper does not establish the camera's luma scale.

Matching dimensions alone cannot register a gain map. In one local RAW and JPEG pair, trimming 484 rows from each end of the 11,648 × 8,736 active area matched the JPEG size but left a median alignment error of 8.03 pixels on held-out tiles. That is about one gain cell. A fitted radial and affine correction reduced the median to 1.10 pixels for this pair. The provider must account for lens and crop geometry on each render. These measurements do not establish a reusable calibration.

### Registered Bayer replay

The ARM save entry calls `gfx_pro_uhdr_bayer_grid`. It takes an active Bayer16 rectangle with its original row pitch, four black levels in active raster order, green site parity and a per-render geometric fit. Coordinates are centered in the stored JPEG and both axes use half the JPEG width as their unit. The sampler evaluates the two displacement polynomials with Q8 coefficients at each 8 × 8 cell center and rounds to a sensor pixel. It sums the 32 green sites before subtracting their pedestals, preserving negative noise until the final mean. It rejects mismatched capture identifiers, overlapping storage, invalid extents and any window outside the active rectangle. This first path supports landscape JPEG dimensions divisible by eight.

Two local capture headers reported different sensor-order black levels, (4108, 4107, 4112, 4113) and (3945, 3945, 3947, 3943). The provider must associate each level set with its capture and account for the active origin when passing it to the sampler. Both ordinary slots tested these level sets on padded synthetic Bayer input, including both green phases and a stale capture identifier. The second header supplied metadata only.

The local 11,648 × 7,768 replay used an active origin of (8, 7), a further 484-row trim and the original 23,616-byte pitch. The odd top margin changes which green diagonal to sample. The integer sampler's held-out residuals measured 1.24 pixels at the median and 2.13 at the 90th percentile over 67 independent tiles. Both ARM slots matched all 1,413,776 cells of a separate NumPy implementation. The reduced plane takes 2,827,552 bytes.

The two green channels provide a **proxy** for scene luminance. This capture has no calibrated diffuse-white target. The explicit black-subtracted reference selects the highlight threshold. The example values below are rendering choices in digital sensor counts.

| Reference | Cells boosted before JPEG compression | Peak code out of 255 |
|---:|---:|---:|
| 8,192 | 124,024 | 247 |
| 12,288 | 1,605 | 197 |
| 16,384 | 400 | 162 |

At 12,288 the original Q75 gain JPEG introduced errors of at least a quarter stop in 11 cells. Keeping the DC quantization step of 8 and reducing AC steps to 1 increased the gain JPEG from 17,442 to 19,353 bytes. Independent decoding reduced the maximum error from 42 to 2 codes (0.0235 EV). The 45,390,089-byte stock JPEG became a 45,410,651-byte Ultra HDR package with unchanged SDR scan and rating. Both simulated drives matched every byte on both slots. ImageIO recognized the ISO gain map. The declared 8× headroom is the metadata ceiling. The highest uncompressed code in this example corresponds to about 5×.

The camera still needs a reliable source mapping, per-render calibration, producer and consumer synchronization and cache handling. This replay used the previously recorded RAW and JPEG and simulated ownership. It did not invoke camera hardware.

### Metadata and HEIF

This section is about HEIF for photos as they are taken, which 0.2 does not have. RAW CONV. HDR HIF in the playback menu is another path. It converts a saved RAW. It passed replay, but an earlier version saved no file in a camera test. See row 34 of [the feature list](FEATURE_COVERAGE.md).

The packager preserves the camera's Exif and JPEG scan. For the stock XMP rating packet it adds the gain-map description inside the existing RDF envelope and recalculates the packet length and MPF offsets. Duplicate, extended, conflicting or oversized XMP packets fall back to SDR. This support is limited to the observed RDF envelope.

The HEIF paths take graded, linear RGB with BT.709 primaries as input to the P010 converter. HLG uses a scene-linear peak. PQ requires absolute output levels with 65,535 representing 10,000 cd/m². An encoder must produce independent, full-range BT.2020 Main10 pictures matching the supplied configuration, dimensions and transfer. The muxer verifies the SPS visible tile dimensions after chroma cropping, bit depth, 4:2:0 format and full-range BT.2020 VUI with transfer 18 for HLG or 16 for PQ. It rejects unsupported syntax including extra temporal layers, custom scaling lists, PCM, predicted reference sets and long-term references. It cannot validate the grade or decode the slices. The camera's still encoder, Exif integration, orientation, thumbnail and playback support remain unverified.

### Sharing the video unit

HDR HEIF uses the unit that the recorder and Playback use for clips. It runs only for a RAW conversion that Playback's own menu starts, never after a photo. A conversion over USB stays an ordinary TIFF and counts in `elsewhere`.

- Stock's users set the flag `0x01878171` with the clock and then open the driver. Our clock calls never touch that flag. When it is set, no new picture goes to the unit, and the clock stays on. They set it a few instructions after the clock (`0x01202220`, `0x01202238`). So we pause once before we switch the clock off, look at the flag without a pause for about 1 ms after it, and once more after a last pause, and switch it on again if the flag is set. Only a user whose task is interrupted between those two instructions, just as we switch off, could be without a clock: usually for 10 to 20 ms, but if it is held up beyond our last pause, until someone switches the clock on again.
- The driver accepts an opening in every state but 1, also over an open session. Whose session it is shows in the buffer addresses at `0x01B08E38`, which only an opening writes. We ask for a close only while they are ours.
- The encoder's memory is the RGB buffer of stock's own job. We return only when the unit has stopped writing: its job has ended, it has confirmed our reset, or the next opening has reset it.
- If none of that can be shown, there is no picture from this conversion, `stuck` in `g_pro_hdr_still` counts it, and HDR HEIF stays off until the next start. The RAW is not touched. Stock then frees that memory, with the clock off. If the unit ignored our reset too, its old job could still write there for a moment when the next user switches the clock on, until their opening resets it. That is why the message asks for a restart.

A conversion that did not become a HEIF is saved as a 16-bit TIFF. The next shooting view then shows `HDR HEIF SKIPPED`, or `RESTART THE CAMERA` in the last case. The reason is `error` in `g_pro_hdr_still`.

All this is a second line of defence. While Playback develops or saves a RAW (states 9 and 16 at `0x03B7C608`), stock's handler `0x0432649C` ignores every key. It only notes a request to leave or stop at `0x03B9CA31` and follows it after "done" (`0x12D0`). `tests/replay_convert_keys.py` runs that handler with every key code.

In the short time between our opening and our settings, stock would refuse another user with its own error.

`tests/replay_hdr_still.py` runs the whole conversion with a model of the driver. `tests/replay_video_takeover.py` checks that model against stock's real driver task.

## Measurements and reproduction

Run the desktop tests with the photo dependencies above. The first command generates its own small test images. The second checks a local pair through the command line and compares every decoded SDR pixel. The optional macOS 15+ check needs a capture with bright highlights and the export from that capture.

```sh
.venv-hdr/bin/python tests/test_hdr_export.py -v
HDR_EXPORT_RAF="$RAF" HDR_EXPORT_JPEG="$JPEG" .venv-hdr/bin/python tests/test_hdr_export.py -v
cc -std=c11 -O2 tests/check_export_imageio.c -framework ImageIO -framework CoreGraphics \
    -framework CoreFoundation -o check_export_imageio
./check_export_imageio "$JPEG" "$ULTRA_HDR_JPEG"
```

Run from the repository root with the ARM toolchain and Unicorn 2. The RAM argument adds the actual stock ISP and writer traces. The ImageIO test needs macOS 15 or later. Full HEIF decoding uses heif-convert with an HEVC decoder.

```sh
PYTHONPATH=. python3 tests/emulate_wiring.py --full-frame --stock-ram "$RAM"
PYTHONPATH=. python3 tests/check_hdr_looks.py --full-frame
HEIF_FULL_FRAME=1 python3 -m unittest discover -s tests -v
# Optional local stock JPEG containing an XMP rating
HDR_STOCK_JPEG="$JPEG" python3 tests/test_hdr_jpeg.py -v
# Optional paired replay on an ordinary linked build
PYTHONPATH=. python3 tests/emulate_wiring.py "$BUILD" --stock-ram "$RAM" \
    --hdr-pair "$RAF" "$JPEG" "$FIT" --hdr-white 12288
```

The paired test additionally needs rawpy, NumPy and Pillow. The helper checks each input against its appended `.transfer.json` receipt and reads the RAW's appended `.decode.json` for the active crop and black levels. Supply the local fit JSON and its sibling `<fit-stem>-tiles.csv` containing held-out matches. The helper rejects a fit that fails to improve median error over a centered crop or misses half a cell at the 90th percentile. It writes intermediate data only in the test's private temporary directory. The ordinary tests require none of these local photographs.

- Both ARM slots calculated all 1,589,952 gain samples within 0.55 of an 8-bit code of a logarithmic reference. Each produced a 556,656-byte gain JPEG on the smooth synthetic test.
- macOS ImageIO decoded all eight synthetic look cases. Sampled SDR values matched the original JPEG. Across 1×, 2×, 4× and 8× boosts, the worst measured RGB gain error was 1.18%. These patches use exact LUT nodes. Real camera interpolation and grading still need validation.
- Full 16-bit grayscale, primary and secondary ramps stayed within 0.61 of a 10-bit output code for HLG and 0.56 for PQ. libheif decoded single-picture and tiled HLG and PQ files. The 11,648 × 8,736 fixtures repeat one synthetic 512 × 512 tile over a 23 × 18 grid. A separate four-tile image checks order and edge cropping. Software-encoded fixtures stand in for camera encoder output.
- The [stock JPEG writer](JPEG_WRITER.md) accepted separate simulated jobs with distinct filenames and mirrored each to both mocked card drivers. Both ARM slots replayed 56 adapter cases each, plus seven more on builds with the producer handoff. A failed card can report failure in the status byte even when the function returns success. Persisting two files is not atomic.
- A supplied 11,648 × 7,768 stock JPEG of 45,390,089 bytes produced a 45,412,289-byte package using a **synthetic** four-level gain grid. Both mocked drivers matched the result from each ARM slot. An independent XML and JPEG check verified the original rating, Exif, FPXR and scan, a single primary XMP packet and correct MPF offsets. This test measures file compatibility only.

A synthetic 102 MP ImageIO raster at quality 0.90 produced the following file sizes. This scene has a smooth highlight grid. Fine texture and noisy gain maps can require more space.

| Output | Bytes |
|---|---:|
| Original SDR JPEG | 52,901,873 |
| Single Ultra HDR JPEG | 53,459,895 |
| Both files | 106,361,768 |

The extra copy costs one more SDR file's worth of writes per destination. On a single hypothetical 100 MB/s path that adds about 0.53 seconds of transfer demand. This excludes file creation, synchronization, concurrent processing and card contention. It does not predict shutter lag or buffering time.

## First hardware checks

1. Establish stock SDR, RAW+JPEG and manual film baselines with a color chart and highlight step wedge. Check actual per-output switches, recording masks and which LUT reaches the final JPEG.
2. Trace a matching linear plane or reduced luminance grid. Verify black level, white calibration, timing, pitch, crop, distortion mapping and unique job IDs. Confirm available memory and cache ownership before any output substitution.
3. Verify the CPU address, separate writer source and byte count for an ordinary single-fragment JPEG. Verify release timing on success and error. Confirm the DCF service allocates a second filename before testing a separate SDR job.
4. For HEIF, establish whether the camera can accept an independent Main10 still tile without disturbing the movie pipeline. Check transfer metadata, frame boundaries, tile padding, save extensions, thumbnails and playback before enabling either variant.

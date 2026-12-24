# GFX100S 2.13 custom cinema checks

> **These checks do not show that the curves are right.** They show that the clips were recorded, tagged and decoded, and that the camera used the intended table. The table is applied after the camera's film simulation, so the clips are not true log or HLG. HLG clips still carry the HLG tag (transfer code 18), so players treat them as real HLG. Standard conversion LUTs will not give correct brightness or colour. The numbers 12, 14 and 15 in the profile names are not stops of dynamic range.

Six on-camera takes exercised the built-in color profiles with the 75 Mb/s override. The HIL runner used the movie menu, UHD 3,840 × 2,160 and 30,000/1,001 fps. Each take produced a saved HEVC MOV with 120 video samples on Slot 1. The clips contain 10-bit luma and chroma. The numbers in the names OpenLog-12, -14 and -15 identify profiles.

| Color profile | Menu value | LUT mode | MOV nclc | HEVC description | Video Mb/s |
|---|---:|---:|---|---|---:|
| HLG | 4 | 10 | 9/18/9 | 9/18/9 | 76.11 |
| OpenLog-15 | 3 | 12 | 2/2/2 | Omitted | 76.11 |
| OpenLog-12 | 5 | 13 | 1/2/1 | 1/2/1 | 75.02 |
| OpenLog-14 | 2 | 11 | 9/2/9 | 9/2/9 | 76.58 |
| ACEScct | 1 | 9 | 2/2/2 | Omitted | 75.37 |
| Parametric CineLog | 6 | 14 | 9/2/9 | 9/2/9 | 76.10 |

The three codes are color primaries, transfer characteristics and matrix coefficients. The two 2/2/2 MOVs have an explicit zero HEVC color-description flag. Applications cannot distinguish those looks from the tags alone. Keep the chosen profile with the footage. These short recordings do not measure highlight latitude, chart accuracy or sustained performance.

All 720 decoded frames were I pictures. Each clip had 120 distinct decoded checksums, continuous timestamps and 192,192 samples per channel of 48 kHz stereo audio. Video and audio each ran for 4.004 seconds. The scan of every luma row found no flat or exactly repeated runs. One of the two OpenLog-12 RAW monitor snapshots was unstable. It was excluded from the HDMI route interpretation. The other eleven stable snapshots indicated HDMI RAW off.

A separate comparison sampled the original 10-bit luma every ten frames. For each take it formed a median image of 40 × 40 pixel tile means. Across the 15 pairs of takes, the smallest mean absolute tile difference was 7.51 codes. The largest mean difference between an individual sample and its own take's median image was 1.42 codes. This measures differences between recordings. Lighting, exposure and subject movement could also affect them.

## Reproduce the checks

Use Python with NumPy and make FFmpeg with `trace_headers` and FFprobe available on PATH. Supply a new output filename. A complete MOV supports packet, frame, timing and audio checks. Every luma row is checked with `--all-rows`, up to 300 frames.

```sh
python3 tools/check_cinema.py "$CLIP" --profile hlg --target 75 --all-rows --out check.json
python3 -m unittest discover -s tests -p 'test_cinema_inspection.py'
```

The six option names in table order are `hlg`, `log15`, `log12`, `log14`, `aces` and `param`. Pass `--width 4096` for DCI. Video bitrate is the sum of indexed video sample sizes divided by video duration. The nominal target is for reporting. The inspector flags mismatched profile metadata, a run of 16 flat luma rows or 16 identical neighboring rows. An evenly lit surface can produce a legitimate flat band, so inspect a flagged result. A return code of 2 requests review. A read or decoding error returns 1.

For a partial transfer, supply the `.MOV.header` file with the corresponding `.chunk` and `.first` files. Additional chunks can be checked using a `.co64` file and indexed samples named `.fN`. Keep the recording manifest with these parts. The inspector reports exactly which samples it decoded. `--evidence` adds a check against a completed HIL capture directory, including two active profile observations and the restored settings.

## Highlight check on the Quick Boot build

The second HLG take saved 120 distinct intra pictures at 76.17 Mb/s. Timestamps were continuous, audio and video each ran for 4.004 seconds and the full row scan found no repeated or flat bands. The 32,768 bytes read from the selected HLG table matched the desktop generator and both emulated slots. The three route and table counters each advanced by 37 between the two active reads.

With `--all-rows`, the checker now reports the distribution of the original 10-bit luma codes across the entire clip. Both HLG streams signaled full range. Each row below covers 995,328,000 samples.

| HLG scene | Median | 99th percentile | Codes 921–1023 | Code 1023 |
|---|---:|---:|---:|---:|
| Earlier scene | 643 | 829 | 0.0011% | 0% |
| Bright highlights | 795 | 1,023 | 20.06% | 2.40% |

The second scene reaches the encoded ceiling. Different scenes and exposure conditions prevent a direct measurement of dynamic range or highlight recovery.

### DCI 4K HLG at 50 Mb/s

The Quick Boot camera recorded 4,096 × 2,160 at 30,000/1,001 fps with the custom 50 Mb/s selection. Both live reads showed menu code 35, a 50,000,000 b/s target and a 6,250,000-bit peak setting. The saved file measured 50.2777 Mb/s across 120 distinct 10-bit intra pictures. MOV and HEVC both reported 9/18/9. The full luma scan found zero flat or repeated bands. The stereo audio and video durations were both 4.004 seconds.

For captures with rate-control receipts, the checker now verifies both live records, their hashes and addresses, the menu selection, target, frame clock, peak setting and HEVC level. Earlier captures without these records retain their measured rates. A short recording cannot establish sustained card bandwidth.

```sh
python3 tools/check_cinema.py "$DCI_MOV" --profile hlg --width 4096 --target 50 --evidence "$DCI_CAPTURE" --all-rows
```

### Output route 1

The [route 1 regression](MOVIE_RAW.md#version-3-hardware-retest) uses the 1/6/6 signal and retains the camera's output routing with the custom color override off. Tags alone cannot identify the route. The checker requires the recording receipts, two independent readers agreeing on (1, 0), advancing V3 counts with new matches, and restored capture settings.

```sh
python3 tools/check_cinema.py "$ROUTE_CLIP" --profile route1 --evidence "$ROUTE_CAPTURE" --target 75 --all-rows
```

## Check the actual table selected by the camera

The firmware built a different 32,768-byte table for each profile. The read before each recording matched all 4,096 nodes in the production generator. Two active observations per clip retained the same pointer and showed advancing lookup counters. The six tables also matched the ARM generators on both slots in each of the two tested builds. This confirms the table only. It does not confirm the colors or brightness of the clips.

The HLG and series arguments below point to the respective HIL captures. `CARD` is a retained build directory containing the pair of firmware files and `_build`. Supply additional `--card` arguments to compare builds. The host generator can run without `--card`, `--include` or `--lib`.

```sh
python3 tests/replay_cinema_luts.py "$HLG_CAPTURE" "$SERIES" --card "$CARD" \
  --include "$INCLUDE" --lib "$LIB"
```

## What the recordings establish about RAW

The ordinary routing menu was on its film-simulation row during the six takes. The [two output fields](MOVIE_RAW.md#f-log-routing-and-hdmi-raw) read (0, 0). The observed movie request was 91. During the HLG take, the 4:3 planner staged request 161 for 3,840 × 2,880 with eight RAW and sixteen output buffers. Its binding flag remained zero. This was a 16:9 recording. The 4:3 replay uses separate host processing.

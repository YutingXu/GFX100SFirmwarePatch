# Playback self-tests for GFX100S 2.13

Build with `--profile full --feature-tests`. Treat moving onto a test option as a possible command. On the Wake Fix build, the camera reported a complete run with **RUN** selected before the controller sent OK. Each test uses private samples or reads fixed 2.13 format tables and instruction words. A test never commands the sensor, shutter, lens, USB or card. The regular menus and automatic hooks are separate.

## Using the test card

1. With the matching pair of binaries installed and the camera idle, enter Playback. Live View can stay off.
2. Record any results you need to keep before opening **ALL TESTS**. Select **RUN** (expanded text **RUN ALL SELF TESTS**) once. Check for a fresh result before pressing OK. A second command can repeat the run.
3. Read **PASS** or **FAIL** for the last run. The same command checks all thirteen groups. A failed group does not stop later groups.
4. To isolate a failure, use **RUN GROUP** or the individual action in a named group. **READY** clears that group's results. Clearing **ALL TESTS** clears every group. PASS and FAIL are read-only.
5. Read the aggregate before rerunning a single action. Retesting one action invalidates the aggregate. The group label now reports the last action, and other per-action results remain available to the controller. Results live in the active firmware slot's RAM and reset on cold boot.

A PASS confirms the tested software path, including expected refusals. It cannot establish camera timing, image quality, saved files or sustained throughput. A 4:3 PASS can coexist with an unavailable recording mode.

For controller runs, check the runtime guard and save the initial sequences before opening the picker. Read the records again after opening it and after moving the cursor. Stop on a new stack warning, guard rejection, failed action or inconsistent record. A new, complete aggregate with matching group references is sufficient. A selection or clear can advance a sequence by two, so sequence changes alone do not count successful runs.

## What each group runs

| Playback group | Options and checks |
| --- | --- |
| MOVIE TEST | **4K 4:3** and **2.9K** read the S08 geometry and validate RAW, processing and output descriptors for six stock pools. Both active-area and center framing plans are checked. **4K 1:1** checks S03 and the proposed center strip. **75P** and **120P** check the sensor shortfalls and timing fields. **SYNC**, **SQUEEZE** and **BREATH** test scan timing, de-squeeze ratios, breathing crop and T-stop calculations. |
| RAW TEST | **ND2, ND4, ND8, ND16, ND32, ND64** accumulate and resolve a small 16-bit ramp, with clipping, alternating brightness and a tail. **DGO** covers 14-bit and 16-bit gain fusion. **GND** applies five gradient strengths. |
| IMAGE TEST | **HDR** creates a gain-map JPEG and preserves a separate SDR file. **HEIF** converts samples to 10-bit P010 and packages supplied Main10 tiles as HLG and PQ. **I.Q.** tests shadow lift, mask protection, Clarity ownership and crop arithmetic. **RECIPE** checks tone and warmth, **LENS** applies an adapter factor, and **MIRROR** verifies the same HDR and SDR streams in two private sinks. |
| ASSIST TEST | **SHIFT** checks Pixel Shift settling. **FRAME** checks Surround View. **LEVEL** covers telemetry, **LTC** covers timecode, **ANGLE** covers shutter conversion and **EYE** covers Eye AF pair classification. **LEVEL+** checks keystone and stability. **BLINK** uses a directional detail estimate on a synthetic eye crop. |
| MEDIA TEST | **DNG** packs a 12-bit row. **RAW** checks the FR10 envelope and rate arithmetic. **MJPEG** checks a header and inactive ring sizing. **LOG** checks color tags. **AUDIO** measures levels. **SCOPES** tests small histogram and waveform grids, zone, false color and exposure headroom. **PIP** resamples a small monitor image. **PRE** checks reserved-slot ring capacity and wrap. |
| SYSTEM TEST | **WAKE** tests lens catalog reuse and detach. **USB** checks view sizes and Burst parameters. **MTP** advances private descriptors. **SLOTS** tests card cache sizes. **FOCUS** checks a Playback crop. None requires a cable change. |
| STACK TEST | **SHIFT4** combines four offset samples, **DRIZZLE** accumulates eight, **BRACKET** plans 24 focus, exposure and shift combinations, **FOCUS** selects a plane and **TRAILS** subtracts dark signal and decays prior peaks. **NR** rejects motion. **HDR+** registers eight small Bayer windows and streams a 2 × 2 uncompressed DNG to a test sink. **ASTRO** registers sky and ground independently. The DNG uses a synthetic matrix. |
| CONTROL TEST | **TRAP** checks motion debounce and rearming. **RACK** covers position limits and interrupted focus. **BULB** steps the actual timer through delayed start, completion and cancellation. **RECALL** restores three settings on release and input loss. **DUAL** tests independent exposure and shadow dials. **STAR** chooses the narrowest valid star. **SNAP** calculates a hyperfocal target. **FLASH** checks an illustrative shutter overlap interval. No commands are sent. |
| BURST TEST | **C30** simulates half-press, rollover, full press, 20 prior frames and 10 following frames on the S08 proposal. **S03** and **S02** run at their respective proposed cadences. **EARLY**, **CANCEL**, **DROP** and **BUSY** check short holds, fresh generations, missing or stale frames and failed delivery. **C30 DNG** streams 30 tiny private DNGs. See [C30](CAPTURE.md#c30-pre-capture). |
| ROUTE TEST | **RAW12** checks packed input. **SD**, **USB** and **SSD** use 12-bit samples in 16-bit lanes and three private destinations. **INVALID**, **FULL** and **ABORT** inject bad data, backpressure and a lost lease or write. **RATE** calculates packed UHD and DCI byte budgets. The destinations never open storage or USB. |
| CODEC TEST | **FR10** and **UNPACK** encode and decode the two-phase 10-bit residual stream. **CDNG** and **SEQ** check packed 12-bit DNG and a second representation using lossless JPEG. **HD60** and **UHD24** process 1,920 and 3,840 samples in 32-sample packets. **SHORT** and **LOSS** reject truncated input, undersized output and values outside the 10-bit range. Rates label targets only. |
| EXTRA TEST | **PREVIEW** uses the production RAW cache and save-stage decisions. **ES** calculates ring capacity for four modes. **SHUTTER**, **MF**, **POWER**, **CLEAN**, **GAIN** and **IBIS** model limits, focus direction, power interlocks, cleaning, gain and horizon decisions without hardware actuation. |
| LSRAW TEST | **SOURCE** checks the odd input width. **4K LOSS**, **4K RATE** and **1080P** model Fuji still compressor setup. **DEPTH** checks mode codes, **PITCH** checks padded rows, **OFFSET** checks misalignment and height, and **CADENCE** simulates two frame deadlines. Each test verifies three stock code words. No compressor job runs. |

The 99 actions and [55 settings](FEATURE_COVERAGE.md) overlap. Some settings are hidden or automatic. The passive [movie RAW and still compression observers](MOVIE_RAW.md#fuji-still-compression-and-movie-raw) and optional [USB-C event log](USB_RECORDING.md) are independent of RUN ALL.

## How the controller reads a result

The companion controller can read `telemetry.formats.feature_tests` through `hw_status(include_formats=True)` using the matching slot ELF and binary. It checks the writer and layout first and reads the records twice. The default status call does no extra work. Keep the matching `_build` directory on the computer.

Version 4 has fourteen records of 288 bytes each. The desktop decoder also supports the older seven-, nine- and thirteen-record versions. Each begins with eight little-endian 32-bit words — sequence, version, group, action count, tested mask, passed mask, last selection and result. Eight sets of eight detail words follow. An odd sequence is in progress. Bit zero corresponds to option one. The version 3 and 4 aggregates use four words per child, in order of sequence, tested mask, passed mask and zero. Two references share each detail row. Group IDs are zero-based. A zero result means idle or cleared, 1 means pass and 2 means fail. Group status concerns the last selection. Use the tested and passed masks for history.

## Reproducing the offline checks

Start from the repository root. Supply a local stock DAT and the matching zero-based 2.13 RAM image. The emulator uses Unicorn 2 with C headers. Use `--include` and `--lib` if the headers or library are outside the compiler search path.

```sh
python3 patch.py --input "$DAT" --profile full --feature-tests --keep-build --output "$CARD"
python3 verify.py --card-dir "$CARD" --elf "$CARD/_build/gfx100s_pro_slot_a.elf"
python3 verify.py --elf "$CARD/_build/gfx100s_pro_slot_b.elf"
PYTHONPATH=. python3 tests/emulate_playback_tests.py "$RAM" "$CARD/_build" --out "$RESULTS"
PYTHONPATH=. python3 tests/ledger_matrix.py --stock-ram "$RAM" --package "$CARD" --out "$MATRIX"
```

Choose a new directory for `MATRIX`. The matrix runs the packaged components and menu actions in both slots and also builds a separate full-frame processing harness. The optional `--research` argument adds a replay of the earlier research tree. The separate harness and prototypes do not run on the camera.

The Playback replay checks the card hashes, original patch words, table labels, normal and invalid selections, clear, and rerun behavior. It injects four bad movie table values and three altered LSRAW branch instructions one at a time into emulator memory. It checks the exact failures and recovery after each restoration. The emulator restricts action writes to the private stack, result records, lock, stills and burst scratch and movie plan. No camera transport or live filesystem is available to the guest. A separate run in the same test replays the still wrapper with both the original and instrumented submit calls. A stub supplies simulated results and a timer. That run saves a 96-byte `lsraw-watch.bin` sample for the controller. The movie observer replay permits only its private report and stack to change.

## Capture boundaries

Both 4:3 sizes are in the movie menu. Full HD at 75p is not. Of the 4:3 sizes, only 2880 x 2160 has been [recorded on a camera](CINEMA_FORMATS.md), with the table loaded over USB. The center crop still needs a source and ISP pair, and 120p has no sensor mode that is fast enough. Neither is in the menu. A replayed Main10 clip cannot establish sensor bit depth. [Live ND and paired dual gain](LIVE_ND.md) need matched frames and scratch storage. [Ultra HDR](HDR.md) needs registered inputs, calibration and a complete save handoff. HEIF for photos as they are taken needs a camera encoder. RAW CONV. HDR HIF, which converts a saved RAW, passed replay, but an earlier version saved no file in a camera test. Other experimental controls and stacks still need their physical input and output owners. Real [Live GND](GND_MAPPING.md) has its own capture trace. A gradient self-test cannot diagnose an earlier camera bypass.

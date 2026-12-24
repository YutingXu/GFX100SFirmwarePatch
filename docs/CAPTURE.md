# Multi-frame capture on GFX100S 2.13

> Not in 0.2: FOCUS STACK. What this page says about them is work for a later release.

The standard build exposes single-frame Live GND and additional settle time for stock Pixel Shift. LIVE ND, STAR TRAILS and MERGE take and merge a series with one press in a build with the group `capture_merge`, see [Merging at the press](#merging-at-the-press). The older kernels below need a capture backend that can identify and own each shot, and run in the simulated tests only.

## C30 pre-capture

**Playback → BURST TEST → C30** runs a software shutter sequence. It is separate from the ES FAST / PRESHOT row in the shooting menu, which uses the camera's own 12-bit burst request and pre-shot drive and is described in [the feature list](FEATURE_COVERAGE.md). The ring is armed at a simulated half-press. Completed frames carry a generation, ID and timestamp. A simulated full press drains the newest 20 in order, then 10 more pass through the same sink. The producer owns one slot at all times. Cancellation, stale callbacks, a missing ID or sink failure must never publish the current writer. This implementation requires serial callbacks and a synchronous consumer. Actual camera buffer ownership, timing and file completion remain open.

The project proposal uses S08 at 3,920 × 2,912, with 10 bits per sample. That is 14,268,800 bytes per tightly packed image, a 14,270,464-byte aligned stride and 328,220,672 bytes for 23 slots. The proposed rate needs 428.064 MB/s during sustained acquisition. A different packing could exceed that stride. The S08 movie table's 3,968 × 2,956 and 3,882 × 2,912 rectangles describe other stages. None of these numbers proves S08 depth or a 30 fps sensor feed.

The Playback test carries 2 × 2 tiles. **C30 DNG** exercises a private 16-bit test file stream. For a full-size synthetic host run on macOS, use the following command from the project root. Replace `-Wl,-dead_strip` with `-Wl,--gc-sections` on Linux.

```sh
clang -O2 -std=c11 -ffunction-sections -fdata-sections -Wl,-dead_strip -Ipayload/src \
  tests/replay_c30.c payload/src/pro_trial_burst.c payload/src/pro_trial_codec.c -o "$TMPDIR/replay_c30"
"$TMPDIR/replay_c30"
```

This checks IDs 11–40 after 40 synthetic completions, 342,451,200 retained samples, ring padding and a full FR10 round trip for frame 40. The clock is virtual. The C30 layout is separate from the [movie RAW source](MOVIE_RAW.md).

## Suitability

| Mode | What the code does | Limit |
|---|---|---|
| Live ND | Accumulates 2–64 equally exposed Bayer frames into a 32-bit sum and rounds the mean once. The last pass fuses addition and normalization. | Useful for fixed-camera motion blur. Gaps between exposures can make trails discontinuous. Camera shake also blurs stationary detail. |
| SW DGO | Combines a low-gain frame with a later high-gain frame, normalizes around black level and fades to low gain before clipping. | This is a sequential pair. Motion, flicker and registration errors can change the second shot. A per-pixel test falls back to low gain when the disagreement exceeds 1/128 of the usable range. That threshold still needs sensor calibration. |
| Pixel Shift | Adjusts the stock wait for key `0x22CC3` at `0x024F466C`. GYRO lets stock's repeating settle timer run on in 50 ms steps, at `0x024E6C00` and `0x024F084C`, until the reported sensor position has been still for 300 ms or 1.5 s have passed. Nothing sleeps. The hooks at `0x024E6A18` and `0x024F06F4` end a wait that a cancelled series left behind before the next one starts. | No in-camera reconstruction. The values are the sensor position, not a gyro, and whether they refresh during Pixel Shift has not been seen on the camera. The threshold of 4 counts is a guess until it is measured. Without a refresh GYRO waits the fixed 150 ms. The timer cannot correct movement during an exposure. |

These kernels do not perform geometric alignment, focus selection, super-resolution or robust handheld denoising. A shared arithmetic mean would produce ghosts or soften detail in those modes. Focus stacking needs a local sharpness measure and a blend across focus boundaries. Pixel Shift needs calibrated subpixel offsets and Bayer reconstruction.

## Capture ownership

The compressor sees a RAW descriptor and bit-depth flag. It cannot infer sequence membership or actual conversion gain from call order. A verified producer must bind `ProLndDgoOps` before use and supply a coherent contiguous RAW view, exclusive scratch storage, an exposure key, measured gain, and unique ordered shot metadata. Switch slots or unregister a provider only after cancelling and draining its burst. The backend must cancel on timeout, missing shots, card errors and mode changes outside DRIVE.

- `pro_multiframe.c` serves LIVE GND. Its older versions of LIVE ND, STAR TRAILS, SW DGO and FOCUS STACK are in the `held_frames` build group, which the ready-made profiles leave out. What the menu offers is described in [Merging at the press](#merging-at-the-press). Stock takes the exposures: CH or the interval timer for LIVE ND and STAR TRAILS, AE BKT for SW DGO, Focus BKT for FOCUS STACK. LIVE GND edits each photo on its own. The hook at `0x02304658` edits the RAW while stock's own mapping is live, so the JPEG and the compressed RAW both show the result. Scratch planes come from stock pool class 0x1B and never wait. A refused frame is saved as an ordinary photo. The rest of this list describes the older `ProLndDgoOps` engine, which the menu no longer arms.
- A rejected reservation, mismatched ID, unexpected index, wrong gain, changed exposure, insufficient scratch or non-ES frame prevents fusion. The stock compressor still receives each job. Intermediate files may be saved. The merged data goes into the final job only.
- At 11,648 × 8,736, the current RAW plane takes 194.1 MiB. ND needs another 388.2 MiB for the accumulator and DGO needs another 194.1 MiB for its reference. These sizes exclude other camera allocations. No exclusive camera arena has been verified.
- The 2.13 burst timer at `0x022EE280` receives a calculated interval that includes EEPROM compensation. Replacing it with a 1 ms request can shorten unrelated delays. That site is not patched. The selector at `0x0239BB00` is hooked for ES FAST. It returns request 41 with flag 0, the same pair the service setting selects. The S03 crop experiment also stays uninstalled pending matching ISP geometry and timing.

## Image quality in ARM emulation

SW DGO uses the high-gain plane to resolve shadows and keeps the low-gain plane for highlights. The default merge samples up to 2,048 pairs of same-color Bayer sites two columns apart. It subtracts the common gradient contribution from the noise estimate and rounds the low-gain weight to eighths. Strong edges, large discrepancies and bright samples are excluded from estimation. With too little evidence the shadow blend defaults to high gain. The per-pixel disagreement check still applies. A single global weight cannot model every local light level.

The 16,384-sample fixtures in `tests/arm_stack.h` compare each result with a known clean signal. PSNR uses the usable peak (saturation minus black). The improvement over a single low-gain frame is `10 log10(MSE_low / MSE_merged)`. Both slots produced these results with a 4× gain ratio.

| Synthetic input | 14-bit PSNR change | 16-bit PSNR change |
|---|---:|---:|
| Shadows, independent equal noise after normalization | +2.90 dB | +2.99 dB |
| Shadows, identical errors | 0.00 dB | 0.00 dB |
| Shadows, high gain has ¼ the normalized noise amplitude | +12.01 dB | +12.05 dB |
| Shadows, signal-dependent noise plus read noise | +6.16 dB | +6.23 dB |
| Shadows, noisier high-gain plane | +0.73 dB | +0.83 dB |
| Noisy ramp through high-gain clipping | +1.00 dB | +1.00 dB |

Before weighting, independent equal noise gave −0.15 and +0.01 dB respectively. The new near-3 dB result corresponds to roughly halving mean squared error using two exposures. The 12 dB result follows from the injected noise ratio. None of these synthetic numbers establishes a sensor dynamic-range gain. In the large-motion fixture every output matched the low-gain reference. Lower-contrast motion can still ghost.

Hardware validation will need matched dark frames, flat fields and a step wedge under constant illumination to measure black levels, relative gain, read noise and clipping. Compare with a single exposure and a same-gain two-frame average. Also test moving edges, artificial light flicker, cancellation, full-resolution memory pressure and time to save.

## ARM workload

Run `PYTHONPATH=. python3 tests/emulate_wiring.py --full-frame` with Unicorn 2. The full-size tests verify every output sample of ND2 and two clipped DGO ramps at 11,648 × 8,736 through the simulated capture provider. Smaller fixtures count guest instructions per sample. The runner flushes translated blocks when changing instrumentation and rejects missing counts.

| Workload | Before | After |
|---|---:|---:|
| ND8 first / intermediate / final frame | 4.02 / 6.03 / 8.03 | 2.03 / 2.28 / 4.78 |
| DGO shadows, cleaner high-gain plane, both depths | 29.00 | 21.00 |
| DGO shadows, equal noise, both depths | 29.00 | 26.00 |
| DGO noisy ramp, 14 / 16-bit | 16.46 / 16.46 | 14.49 / 14.68 |
| DGO highlight transition, 14 / 16-bit | 38.91 / 38.90 | 28.94 / 32.91 |

ND counts include the dispatcher. DGO counts cover the merge loop. The extra weight estimate took about 156,000 instructions on the equal-noise fixture and samples at most 2,048 pairs even at full resolution. This setup cost matters on small images. Instruction counts cannot predict camera latency, cache behavior or memory bandwidth.

## Host benchmark

From the repository root, run the synthetic full-resolution benchmark on a host with enough free memory for the input and accumulator.

```sh
cc -O3 -std=c11 -Ipayload/src tests/bench_live_stack.c payload/src/pro_live_nd_dgo_hook.c -lm -o /tmp/bench_live_stack
/tmp/bench_live_stack
```

One host run on 101,756,928 samples per frame gave the following results. The benchmark excludes sensor exposure, I/O, compression and frame generation. The ND times include the simulated dispatch and all accumulation passes. DGO times cover just the two-plane merge. These measurements cannot predict camera frame rate.

| Test | Host elapsed | Result |
|---|---:|---|
| ND2 | 23.59 ms | 3.01 dB lower noise power |
| ND8 | 58.33 ms | 9.03 dB lower noise power |
| ND64 | 485.78 ms | 18.04 dB lower noise power |
| DGO 14-bit | 47.53 ms | Exact clipped-ramp reconstruction |
| DGO 16-bit | 44.21 ms | Exact clipped-ramp reconstruction |

Independent flat-field noise should fall by `10 log10(N)` dB. Correlated noise, scene motion and flicker violate that assumption. The clipped ramp checks numerical correctness. It does not measure dynamic-range gain.

The default test suite checks the full 14- and 16-bit high-gain code ranges against a wider integer reference, plus black level, highlights, moving edges and sequence failures. For the additional full-size GND mapping test run

```sh
clang -std=c11 -O2 -DLND_FULL_FRAME -fsanitize=address,undefined -Ipayload/src tests/test_live_nd_dgo.c payload/src/pro_live_nd_dgo_hook.c -o /tmp/test_live_stack
/tmp/test_live_stack
```

## Merging at the press

With the build group `capture_merge` one press takes and merges the whole series. On a camera, with build 0.2-m7, the build before the movie-rate fix, LIVE ND 2 in mode M took three photos with one press and merged them in 30 to 35 seconds, in all three tries. In the one series whose RAW files were compared, the third RAW was the average of the first two. LIVE ND 8 was only stopped on purpose, so no finished LIVE ND 8 exists yet. LIVE ND 4 and 16 have only been tested in simulation. One press with HDR MERGE took a bracket of three photos, and the camera reported it as merged, in all three tries. Whether the HDR MERGE picture is right has not been checked yet. STAR TRAILS has only run in simulation. The `full` and `stills` profiles have it. All modes are OFF until you choose one.

1. Set RAW RECORDING to UNCOMPRESSED and use a tripod.
2. LIVE ND and STAR TRAILS: single drive and the electronic shutter. Choose LIVE ND with 2, 4, 8 or 16 photos in DRIVE, or STAR TRAILS with 4, 8 or 16 under MULTI EXPOSURE. MERGE: choose HDR MERGE under BKT and set AE BKT SETTING to 3 frames, CONTINUOUS. The camera keeps both. HDR MERGE works only with AE BKT SETTING on 3 frames and CONTINUOUS. With one photo per press, the camera shows HDR MERGE NOT READY, and each press takes one ordinary bracket photo that is not merged. This is a known fault: the press should be refused. A fix is planned for after 0.2. With 2 frames and CONTINUOUS a full press takes no photo and the screen names what to change, by the code and in simulation. HDR MERGE does not set them itself: the camera would store them, and after a power-off nothing would know the earlier ones. DRIVE sets single drive or AE BKT below them, and the mode stays on until you choose another drive.
   While the mode is on, Live View shows its name: LIVE ND 8, STAR TRAILS 16 or HDR MERGE. It stays there after a turn of the mode dial, also to C1 or C2, and after movie mode and Playback. By the code the modes are OFF again after a restart, because every start loads our settings from the card. Nobody has tried that on a camera, so check DRIVE. Below HDR MERGE the camera's own drive stays AE BKT. If something keeps the mode from working, the line says so: LIVE ND NEEDS ES, or LIVE ND NOT READY when another drive is set. An old choice of STAR TRAILS with 2 photos counts as 4.
3. Press the shutter button once. LIVE ND and STAR TRAILS take the chosen number of photos and one more. Each is on the card before the next one starts.

While the camera develops the last photo, it reads the saved RAWs back from the card and merges them. The last photo then holds the result, as JPEG and as RAF. MERGE puts the first two frames of the bracket into the third. All other photos stay on the card as they were taken, and are opened for reading only.

- There is no time limit for a whole merge. On a camera, merging LIVE ND 2 took 30 to 35 seconds. More photos take longer. LIVE ND 16 reads about 3.3 GB back from the card, and nobody has measured how long that takes.
- LIVE ND and STAR TRAILS merge only when every photo has the same shutter speed, aperture and ISO. Use mode M with a fixed ISO. In P, S or A, or with AUTO ISO, the camera may change the exposure between photos. It then says PHOTOS DO NOT MATCH and makes no merged picture. This happened on a camera in mode A, where the shutter speed changed from 1/45 to 1/42 second. The photos already taken stay on the card. We plan a later version that keeps the exposure the same for the whole series.
- If writing fails in the middle, the last photo is partly overwritten. The photos of the series stay as they are.
- To stop, press the shutter button halfway or press PLAY. A photo that has already begun is still finished and saved. The power switch, the card door, a card, low battery and heat stop it too. The last photo then stays an ordinary one. On a camera, PLAY ended LIVE ND 8 at its third photo, and a half press ended a merge. A full press, held down, stops the series too. The half press during the photos and the full press were each tried once on a camera, on 23 December 2026 with the test form of 0.2-m9 and button presses sent over USB, both at the fourth photo of LIVE ND 8: no further photo was taken and nothing was merged.
- After a power, Playback or card event a new series starts only when the button has been let go and is pressed again.
- If something does not fit, you get an ordinary photo and a line that says why: compressed RAW, no RAW, the mechanical shutter, a photo still being saved, fewer than 3 bracket frames.
- A series that is complete on the card but has no result can still be merged in Playback, as described below. A series that has its result is not merged again.
- Tests: `tests/replay_capture_gate.py`, `tests/replay_capture_merge.py` and `tests/replay_capture_message.py`, on both slots.

## Merging saved photos

This merge in Playback has never run on a camera. The `series` build group holds what the four modes share and needs at least one of them: `series_nd` adds LIVE ND to DRIVE (2, 4, 8 or 16 photos), `series_trails` adds STAR TRAILS to MULTI EXPOSURE in DRIVE (4, 8 or 16 photos), `series_hdr` adds HDR MERGE to BKT in DRIVE (2 photos), `series_focus` adds FOCUS STACK to the SHOOTING menu. A mode that is left out has no row, and a stored choice of it reads as OFF. MERGE merged 10 of 10 real pairs from five brackets at ISO 8000 in tests on a computer. In the darkest rows a color can be off: in the worst of the ten pairs blue was up to 9.3 % too low, about 4 of 16,383 steps. FOCUS STACK is not ready: it refused a real focus bracket at ISO 8000. With `capture_merge` the merge runs right after the press, and this way is for a series that has no result yet. FOCUS STACK, and every mode in a build without `capture_merge`, does nothing while shooting. The merge then runs in Playback's RAW CONVERSION:

1. Set RAW RECORDING to UNCOMPRESSED and take the photos from a tripod, with consecutive file numbers. All need the same exposure, except for MERGE.
2. Choose the mode and the number of photos.
3. Open the first photo of the series in Playback (for MERGE the darkest one, so take that one first) and start RAW CONVERSION. Without `capture_merge` the merge turns the mode off again.

The result is a normal JPEG, TIFF or HEIF from stock's converter. No merged RAF is written. The saved photos are opened for reading only. With HDR JPEG on, a converted JPEG stays an ordinary JPEG and the photos before and after it keep their gain map (`tests/replay_merge_uhdr.py`, simulated).

- A series that does not fit changes nothing: other settings, lens or focal length, a missing number, another folder, a compressed file, a busy card. The photo is converted as usual. A line in Playback says why for about 6 seconds, for example NOT MERGED: PHOTO MISSING, and `pro_ser_notice` holds the reason. MERGE also refuses when the light or the scene changed too much between its two photos. Photos count as one series by their numbers and settings only, so unrelated photos taken with the same settings are merged too.
- The merge stops when the camera leaves Playback, and when the power switch, shutter button, play button, a card or the card door changes. It looks at stock's own key states every 10 to 20 ms while it waits for the card. The read on its way ends first, a piece of 32 KB. A conversion that stops ends in stock's error.
- A RAW that was changed and not finished is refused until stock loads it again.
- Each file is opened only while all of stock's file places are free, two on each card, so one stays for a photo on either card.
- The camera measures the black level for every photo, so it differs by a few steps within a series. Up to 1/64 of the level is accepted, and LIVE ND and STAR TRAILS move each photo by the difference.
- STAR TRAILS keeps the brightest value of each place, and that includes noise. At high ISO the dark parts get brighter with every photo. In a test with 16 photos at ISO 1600 the darkest fifth became 1.4 times as bright.
- Pauses between exposures stay visible: dashed trails, steps in moving water. Photos are not aligned.
- The card never writes into stock's memory. It writes to a 32 KB block of ours, and the card task copies from there while the merge waits. Stock has no sure time limit for an answer. After 10 s without one, nothing is merged until the camera is restarted, and an answer that comes later changes nothing.
- `pro_stack_merge.c` reads the RAFs in strips, `pro_stack_series.c` is the hook at `0x02306E44` and the card side. The merge borrows stock's class 0x23 memory.
- Tests: `tests/test_stack_merge.c`, `tests/test_stack_series.c`, `tests/check_stk_modes.sh` on the host, `tests/replay_stack_series.py` on both slots.

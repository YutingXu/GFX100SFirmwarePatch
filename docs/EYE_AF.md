# Frontal Eye-AF on GFX100S 2.13

The standard `stills` and `full` builds use the original 40 × 40 primary search window with retry disabled. Both builds include the Stage 5 fix. The stock picker writes two scores and two coordinate pairs, so the wrapper now provides storage for both candidates and uses the first result.

## Trying the optional search

Add either option independently to a build with `af_capture`. To try both together, run

```sh
python3 patch.py --input /path/to/FWUP0026.DAT --profile stills \
  --eye-window 36 --eye-retry --output build/eye-trial
```

These options are experimental. The build manifest records `eye_window` and `eye_retry`. Omitting both on the next build restores the baseline search.

Thanks to [xlxsui for testing a smaller window and retrying missing eyes](https://github.com/xlxsui/gfx100s-firmware/blob/3e0251d/docs/眼搜索优化.md). Our implementation wraps the 2.13 frontal pair call at `0x025A8E38`. It saves both input estimates before the stock pair routine runs. The optional 36-pixel setting changes only the primary sampling grid at `0x025A7A90`. Both edits require the expected 2.13 instructions.

A retry requires a completed primary search with exactly one missing point and one valid partner. We search once with the accelerated kernel using a 40 × 40 grid over 35% of face width. The result must be inside the image, within 10% of face width of its starting estimate and at least 20% of face width from the other eye. Cancellation, a failed search or a rejected candidate leaves the primary results intact. The camera retains eye priority and lens control. Retry candidates stay out of the primary-search telemetry.

## Offline comparison

The [BioID Face Database](https://www.bioid.com/face-database/) provides 1,521 frontal photos of 23 people with manually marked eye positions. We used the highest-scoring YuNet face per image for face width and both starting estimates. The manual labels were used only for scoring. All four variants used the same 384 × 286 images packed as Y0, Y1, Cb, Cr with neutral chroma, zero roll and a simulated Stage 5 threshold of 80. The 40-pixel baseline includes the buffer fix.

A point counts as accurate here if its distance from the corresponding label is at most 10% of the distance between the two annotated eyes. The denominator includes missing eyes. This tolerance measures point localization, not the camera's AF box or final image sharpness.

| Primary grid | Retry | Points returned | Within tolerance / 3,042 | Photos with both accurate / 1,521 | Mean ARM instructions per pair |
|---|---|---:|---:|---:|---:|
| 40 × 40 | Off | 2,493 | 2,188 (71.93%) | 853 | 168,983 |
| 40 × 40 | On | 2,758 | 2,425 (79.72%) | 1,060 | 202,982 |
| 36 × 36 | Off | 2,731 | 2,412 (79.29%) | 1,020 | 143,293 |
| 36 × 36 | On | 2,857 | 2,521 (82.87%) | 1,115 | 171,729 |

On the 36-pixel grid, retry added 126 points. Of these, 109 met the tolerance and 17 fell outside it. Existing points on that grid were unchanged. Comparing 36 with retry to 40 without retry, 433 points moved inside the tolerance and 100 moved outside it or were lost. The instruction counts include the loop over image pairs in the FujiMod Dynarmic Cortex-A7 runner. They exclude face detection, scheduling and lens movement. The benchmark uses the actual 2.13 pair routine and compiled slot A hooks with initialized menu state. No photographs or models are distributed with the patcher.

## Remaining checks

- Check task stack headroom and deadline margin on the camera. The retry wrapper adds a stack frame around the stock pair call.
- Compare closed eyes, occlusion, side views and small subjects in AF-S and AF-C. Record first correct lock, reacquisition, wrong-eye switches and missed shutter deadlines.
- AF-centered face recovery remains unimplemented. BioID supplies frontal faces and cannot measure false face detections on empty scenes. The local FujiMod XP4 face device models register traffic and returns no detections. Before adding a crop pass, compare full-frame and AF-centered detection on labeled negative scenes and multi-person sequences using real XP4 results. Measure new off-target boxes and subject switches as well as reacquisition.
- Run `python3 -m unittest discover -s tests -v` for the hook checks and, where host Clang is available, the sanitizer regressions.

# Offline subject tracking and lens control

The [firmware comparison](GFX_AF_PORT.md) motivates a small controller for the original GFX100S. It is outside the payload build lists. It has no camera hooks, motor transport or direct access to camera state.

## Decision path

1. Pass up to eight boxes from one selected specialist (Bird, Animal or Vehicle) to `gfx_af_follow`. Coordinates use a 4096-unit frame on each axis. A tap or stick override starts a new selection near the AF point. A new serial distinguishes each selection.
2. Associate by predicted position, scale and score. After two observations, report a lock and a 40 ms forecast. A close tie or missing box holds the marker for up to 180 ms from the last observation. The held marker cannot authorize motion. Reacquisition takes two observations. After expiry search near the original AF point again. This is geometric association and can still switch similar subjects.
3. `gfx_af_drive` needs an observed lock and a calibrated signed focus error with the same timestamp and serial. It returns a bounded position, stop request or no action. Busy feedback prevents a new move. Reversal requires confirmation and a deadband reduces hunting. Disabling control, losing measurements or losing the target cancels pending motion. A 2D detection provides no depth measurement.

Call both functions on each update, including loss, and zero the states when starting a stream. A future adapter would also need exclusive ownership, a watchdog for missing callbacks and explicit handling of command failures. Do not connect these outputs to a lens directly.

## Labeled replay

We used the [DAVIS 2017 train/validation 480p archive](https://davischallenge.org/davis2017/code.html) with blackSwan (archive key blackswan), flamingo, mallard-fly and mallard-water. Each of the 280 frames has an object 1 mask. A rectangle around that mask provides the target. We simulate 40 ms frame intervals and set the initial AF point to the first target center.

For the controller-only run we supply the rectangles and omit three consecutive observations at the midpoint of each clip. The tracker reported a lock on 258 frames, never during the 12 omitted observations. All four clips regained lock on the second returning frame, 40 simulated ms after the first. On 254 locked frames with a following label, the mean Euclidean error for the next center was 59.9 normalized units versus 64.1 for holding the last center. These are correlated video frames and scripted dropouts. They do not establish field reacquisition time or optical focus.

The ARMv7-A controller compiled freestanding with no unresolved symbols and passed the D16 audit. Its decisions in the FujiMod XP4 runner agreed byte for byte with the host on all 280 labeled frames. The separate GF63 simulation moved from 2000 to 2640 in four steps of 160. It then interrupted a move toward 2800 on loss, held at 2683, and reached 2800 after reacquisition. These values are invented simulator units with a synthetic signed error.

## Detector replay

Each model runs at threshold 24 on the same clips without injected dropout. Only the first target center seeds selection. Later labels are used exclusively for scoring. The crop takes half the width and height around the previous decision's forecast, clamped to the frame, with the initial tap as fallback. Each variant runs one 96 × 96 inference per frame. A match requires a locked observation with box IoU ≥ 0.5 against the annotated bird.

| Bird weights | Input | Matching locks / 280 frames | Other locked frames |
|---|---|---:|---:|
| [Expanded V2](BIRD_TRIAL.md) | Full | 7 | 38 |
| V2 | Crop | 19 | 36 |
| V3 | Full | 8 | 25 |
| V3 | Crop | 16 | 21 |

All 16 matching V3 crop locks came from mallard-fly. Other locks may cover a bird poorly or select an unannotated subject. None of these clips provides a negative-only control. The detector remains unsuitable for automatic drive.

## More Bird data

We selected [COCO 2017](https://cocodataset.org/dataset/detection-2017.htm) bird annotations (category 16), excluding images with crowd birds and IDs in COCO128. The training selection contains 2,971 photos, 6,872 boxes and 1,226 multi-bird scenes. Validation contains 112 photos and 233 birds. All validation scenes contain birds, so unmatched predictions here cannot estimate negative-image triggers.

V3 adds 2,334 whole images with at least one bird spanning four samples on each axis, plus 3,267 jittered crops to the V2 training mix. We rejected exact luma duplicates and trained for 220 epochs versus 180 for V2. The data and schedule both changed. Repeated evaluation sets are development checks.

| Metric at threshold 24 | V2 | V3 |
|---|---:|---:|
| COCO bird validation matches / 233 | 12 | 18 |
| COCO bird validation unmatched predictions | 27 | 36 |
| VOC 2007 test matches / 576 | 67 | 66 |
| VOC 2007 negative images triggered / 4,663 | 694 | 674 |
| CUB test matches / 5,794 | 3,364 | 3,310 |
| COCO128 matches / 16 | 0 | 0 |
| COCO128 negative images triggered / 124 | 33 | 21 |

With the earlier VOC 2012 calibration rule, V2 at 32 and V3 at 31 matched 4 and 11 COCO validation birds respectively. Both matched 24 VOC test birds while negative triggers rose from 98 to 124. Keep both candidates offline. The 14,960-byte V3 model at 24 matched host C on 126 COCO128 frames in the ARM runner, averaging 6,227,567 guest instructions. This does not measure camera latency.

## Replay locally

Use Clang, Python, Pillow and NumPy with the official 480p zip. Omit the model for the label-only run. The optional model must be a local Bird GSCS file. Errors in the JSON are sums over the reported forecast count.

```sh
python3 -m tools.replay_af_follow DAVIS-2017-trainval-480p.zip --bird bird.gscs
python3 -m unittest discover -s tests -p 'test_af_follow.py' -v
```

To repeat training, use the [V2 command](BIRD_TRIAL.md) with a fresh output directory and add `--coco /data/coco --coco128 /data/coco128`. The COCO root needs the official instances JSON files in annotations and the selected photos under train2017 and val2017. The loader reads a full annotation file into memory. Keep all 128 images in the exclusion directory under images/train2017. Pass the V2 weights as the baseline.

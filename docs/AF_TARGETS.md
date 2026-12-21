# Which subject does the AF replay follow?

The original DAVIS replay used object 1 in every clip. In `classic-car` this selected a driver. In `train` it selected one carriage. Both choices affected the initial AF point and the scoring box. The [target manifest](../tools/replay_af_follow.py) now selects the intended vehicle before replay. The two changes affect 143 of the 388 Vehicle frames.

## Selection rules

| Mode | Clips | Target mask IDs |
|---|---|---|
| Bird | blackswan, flamingo, mallard-fly, mallard-water | 1 |
| Animal | bear, dog, cows, elephant, sheep, dogs-jump | 1 |
| Vehicle | car-roundabout, car-shadow, car-turn, drift-straight | 1 |
| Vehicle | classic-car | 3, the car body |
| Vehicle | train | Union of 1, 2, 3 and 4, the entire train |

Each of the 1,128 frames in these 16 DAVIS 2017 clips contains all selected IDs. The loader rejects unknown clip names and frames with no selected pixels. It takes the smallest upright rectangle enclosing the visible target pixels. In crossing scenes the same individual remains the target throughout. The group of four IDs applies only to the connected train. A per-carriage test would require its own scoring rule.

Only the initial rectangle center is supplied as a simulated user tap. The [replay](../tools/replay_af_students.py) keeps masks separate from the detector and tracker. For each displayed marker it measures two independent properties.

- **Box match** requires intersection over union of at least 0.5 with the target rectangle. Report matches against all frames, including missing markers.
- **Center hit** requires the displayed center pixel to fall on the selected mask. The JSON field `centers` separates target, other labeled objects and background (ID 0) for each clip. These three counts sum to the number of displayed markers. Unlabeled objects can contribute to background.

An occluded or curved subject can have a bounding box whose center falls outside the visible subject. A small box on the correct object can also miss the box threshold. Both measures describe the displayed marker. Actual focus depends on the camera's sampling region, depth estimate and lens position.

## Corrected Vehicle results

Same full-frame settings, [model thresholds and timing](AF_OPTIMIZATION.md) as the earlier trial. The comparison includes six correlated clips. The train is a miniature on a model railway.

| Graph | Earlier box matches / 388 | Corrected box matches / 388 | Center hits / shown | Train box matches / 80 | Train center hits / shown |
|---|---:|---:|---:|---:|---:|
| Base 128 | 190 | 190 | 192 / 192 | 0 | No marker |
| Base 192 | 184 | 225 | 195 / 231 | 41 | 9 / 45 |
| Student 192 | 183 | 224 | 198 / 228 | 38 | 12 / 42 |
| Teacher 320 | 147 | 222 | 179 / 222 | 75 | 32 / 75 |

The teacher's 75 train markers all pass the box test, yet **43 centers land on background**. The 128 base graph displays no train markers and no classic-car markers. Its perfect center rate among displayed markers therefore needs the coverage denominator. Full-frame Student 192 gets three matches on the 63-frame classic-car clip. All other full-frame graphs get zero there.

We reran all nine Vehicle graphs under full, crop and adaptive search. For each of the 27 runs, the four unchanged clips reproduced the previous per-clip counters. The emulated ARM tracker reproduced all 10,476 host display records byte for byte with host detections. No camera latency, optical lock or motor behavior was measured.

## Reproduce

Use the [DAVIS 2017 480p training and validation archive](AF_FOLLOW.md) and the [specialist build and calibration commands](AF_OPTIMIZATION.md#reproduce). Set `mode=vehicle` and run each size with its own calibrated scores. For the 320 teacher, pass the original `references/vehicle.onnx` with the corresponding single-threshold evaluation JSON. Each policy reports the target IDs beside the box counters and center counts. The optional `--runner` check compares display bytes using the same recognition replies.

```sh
python3 -m unittest discover -s tests -p 'test_af_targets.py' -v
python3 -m tools.replay_af_students --mode vehicle --davis "$davis" \
  --scores vehicle128/plain.json --runner "$runner" \
  vehicle128/baseline.onnx vehicle128/student.onnx
```

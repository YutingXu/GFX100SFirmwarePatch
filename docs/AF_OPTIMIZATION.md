# Choosing a detector for each AF mode

These trials compare three separate host detectors. The [compact ARM worker](AF_SYSTEM.md) uses different, much smaller GSCS weights. The ONNX results below cannot predict its accuracy or latency. Neither experiment changes camera AF. The [next comparison](AF_IDENTITY.md) tests confidence, identity and compute reuse on these models.

## Cost and training

Starting with the [320 NanoDet references](AF_SYSTEM.md#reproduce), reduce the input side and fit only the classification outputs. Each variant of a given size and mode has identical convolution cost. Resizing to 128 saves 84% of convolution work and 192 saves 64%. Each graph still occupies about 4.4 MiB in FP32. Preprocessing, scoring and tracking are extra.

| Mode | 128, million MACs | 192, million MACs | 320, million MACs | Training images |
|---|---:|---:|---:|---:|
| Bird | 69.54 | — | 434.60 | 5,290 |
| Animal | 69.80 | 157.04 | 436.23 | 4,205 |
| Vehicle | 69.63 | 156.68 | 435.21 | 3,925 |

[Bird](BIRD_REFINEMENT.md) uses COCO and VOC 2007 training images. For each other mode we use all 2,501 VOC 2007 train images and VOC 2012 train images containing a mapped subject. Animal covers cat, cow, dog, horse and sheep in VOC. Vehicle covers car, motorbike, aeroplane and train. Evaluation is by subject group. Detections outside the VOC annotations may count as errors.

The [trainer](../tools/bird_student.py) fits each of the 1, 9 or 4 class channels independently at strides 8, 16, 32 and 64. It aligns the teacher logits at the corresponding and next coarser levels, keeps active locations, and fits a regularized correction to the smaller graph. Accumulating the normal equations per filter bounds training memory. The pretrained features and all 32 box channels stay frozen. Every class at every level had training data.

## Separating distillation from calibration

Compare the resized weights (base) and the fitted weights (student) with two calibration methods.

- **Single** chooses the lowest score from 0.10 in steps of 0.01 with alerts on at most 1% of VOC 2012 validation negatives.
- **Levels** fits four cutoffs to maximize coverage of distinct VOC 2007 validation boxes before suppression, subject to the same limit on the union of alerted negative images. Subtracting each cutoff's log odds from the class biases gives a common threshold of 0.50. This can change candidate ranking. It adds no convolutions.

The [evaluation](../tools/eval_af_students.py) uses 4,952 VOC 2007 test photos, including difficult and truncated targets. A hit requires a unique match at IoU ≥ 0.5. Other predictions include duplicates and bad boxes. Alerts count images with at least one detection and no labeled target. The 1% target applies only to calibration. Model selection here is exploratory and needs a fresh holdout.

| Mode and side | Weights | Calibration | Hits / targets | Other | Alerts / negatives | Full | Crop | Adaptive |
|---|---|---|---:|---:|---:|---:|---:|---:|
| Bird 128 | Base | Single 0.31 | 155 / 576 | 94 | 43 / 4663 | 115 | 159 | 117 |
| Bird 128 | Student | Single 0.20 | 163 / 576 | 102 | 37 / 4663 | 127 | 182 | 136 |
| Bird 128 | Base | Levels | 151 / 576 | 96 | 40 / 4663 | 112 | 168 | 121 |
| Bird 128 | Student | Levels | 166 / 576 | 114 | 42 / 4663 | 120 | 159 | 121 |
| Animal 128 | Base | Single 0.34 | 1044 / 1935 | 179 | 29 / 3713 | 287 | 339 | 290 |
| Animal 128 | Student | Single 0.22 | 982 / 1935 | 168 | 25 / 3713 | 147 | 303 | 147 |
| Animal 128 | Base | Levels | 1069 / 1935 | 248 | 30 / 3713 | 285 | 324 | 299 |
| Animal 128 | Student | Levels | 1088 / 1935 | 285 | 31 / 3713 | 178 | 287 | 189 |
| Animal 192 | Base | Single 0.43 | 1238 / 1935 | 103 | 22 / 3713 | 296 | 331 | 297 |
| Animal 192 | Student | Single 0.28 | 1261 / 1935 | 170 | 33 / 3713 | 230 | 288 | 231 |
| Animal 192 | Base | Levels | 1278 / 1935 | 176 | 30 / 3713 | 276 | 318 | 327 |
| Animal 192 | Student | Levels | 1362 / 1935 | 268 | 39 / 3713 | 201 | 316 | 232 |
| Animal 320 | Teacher | Single 0.45 | 1435 / 1935 | 130 | 44 / 3713 | 338 | 331 | 330 |
| Vehicle 128 | Base | Single 0.42 | 1075 / 2523 | 123 | 34 / 3542 | 190 | 191 | 190 |
| Vehicle 128 | Student | Single 0.29 | 995 / 2523 | 91 | 28 / 3542 | 189 | 190 | 190 |
| Vehicle 128 | Base | Levels | 1126 / 2523 | 199 | 50 / 3542 | 184 | 200 | 184 |
| Vehicle 128 | Student | Levels | 1098 / 2523 | 162 | 41 / 3542 | 183 | 187 | 184 |
| Vehicle 192 | Base | Single 0.48 | 1259 / 2523 | 80 | 25 / 3542 | 225 | 146 | 213 |
| Vehicle 192 | Student | Single 0.36 | 1208 / 2523 | 82 | 25 / 3542 | 224 | 206 | 218 |
| Vehicle 192 | Base | Levels | 1373 / 2523 | 279 | 54 / 3542 | 202 | 140 | 198 |
| Vehicle 192 | Student | Levels | 1382 / 2523 | 356 | 51 / 3542 | 181 | 105 | 175 |
| Vehicle 320 | Teacher | Single 0.50 | 1428 / 2523 | 81 | 26 / 3542 | 222 | 89 | 204 |

## Video and false markers

The final three columns count correct markers across 280 Bird, 460 Animal and 388 Vehicle frames. The [replay](../tools/replay_af_students.py) uses 4, 6 and 6 DAVIS clips respectively. Only the initial tap uses the center of the first labeled target. The scorer compares each displayed rectangle with the bounding box of the [audited target IDs](AF_TARGETS.md) at IoU ≥ 0.5. Frames are correlated and the initial tap is favorable. The score measures localization, with no lens or sharpness measurement.

Each request gets one detector call. Full uses the whole image. Crop takes half of each axis around the marker or initial tap. Adaptive searches the whole frame until a marker appears, then uses twice its larger normalized side, clipped to 50–100%. All three use 40 ms frames, at least 120 ms between requests and an assumed 80 ms delivery delay. With host detections, the emulated ARM tracker reproduced the display outputs byte for byte.

For stills the 192 students with level calibration come closest to the 320 teachers in recall. Relative to the **same calibration on the resized weights**, distillation adds 84 Animal hits and just 9 Vehicle hits. Vehicle unmatched boxes increase from 279 to 356. Both students exceed 1% test alerts. Keep these as recall comparisons. The plain 192 models with single thresholds have substantially fewer extra boxes and alerts.

## First candidates for instrumented testing

Prefer the 128 graphs for the first compute trial. We also tested the same 500 VOC test negatives per mode across all four 128 variants with repeated static frames, a center tap and two-hit confirmation. A persistent mistake can survive this check. Static negatives overlap the still evaluation and do not measure real-world false lock rates.

| Mode | Graph and search | Correct / frames | Wrong markers | Static scenes marked / 500 |
|---|---|---:|---:|---:|
| Bird | Student 0.20 crop | 182 / 280 | 19 | 4 |
| Animal | Base 0.34 crop | 339 / 460 | 79 | 4 |
| Vehicle | Base 0.42 full | 190 / 388 | 2 | 1 |
| Vehicle comparison | Base levels crop | 200 / 388 | 7 | 3 |

Bird gains 23 correct crop markers from distillation. Animal loses 36 under single calibration. The Vehicle comparison gains ten correct markers but adds five wrong markers and triggers on 50 of 3,542 negative test photos, versus 34 for the full-frame candidate. Test both in shadow mode. Verify scene changes and target loss before allowing any focus decisions.

## Reproduce

Use the [reference preparation and dependencies](AF_SYSTEM.md#reproduce) and the official VOC splits in separate directories. Set the paths below. Use a fresh directory per run. Repeat with vehicle and side 192 as needed. For bird use side 128 and replace the trainer's `--voc12` argument with [the two COCO paths](BIRD_REFINEMENT.md). Keep VOC 2012 for calibration.

```sh
mode=animal
side=128
dir="$mode$side"
voc=/data/trainval/VOCdevkit/VOC2007
voc12=/data/VOCdevkit/VOC2012
test_set=/data/test/VOCdevkit/VOC2007
davis=/data/DAVIS-2017-trainval-480p.zip
runner=/path/to/gfx100s_af_bench
python3 -m tools.bird_student --mode "$mode" --reference "references/$mode.onnx" \
  --voc "$voc" --voc12 "$voc12" --out "$dir" --side "$side"
python3 -m tools.eval_af_students --mode "$mode" --voc12 "$voc12" --test "$test_set" \
  "$dir/baseline.onnx" "$dir/student.onnx" > "$dir/plain.json"
for input in baseline student; do
  output=control
  if [ "$input" = student ]; then output=tuned; fi
  python3 -m tools.af_scale_fit --mode "$mode" --voc "$voc" --voc12 "$voc12" \
    --model "$dir/$input.onnx" --output "$dir/$output.onnx" > "$dir/$output-levels.json"
done
python3 -m tools.eval_af_students --mode "$mode" --voc12 "$voc12" --test "$test_set" \
  --fixed .50 "$dir/control.onnx" "$dir/tuned.onnx" > "$dir/levels.json"
for group in plain levels; do
  if [ "$group" = plain ]; then set -- baseline student; else set -- control tuned; fi
  python3 -m tools.replay_af_students --mode "$mode" --scores "$dir/$group.json" \
    --runner "$runner" --davis "$davis" --voc-test "$test_set" \
    "$dir/$1.onnx" "$dir/$2.onnx" > "$dir/$group-clips.json"
done
```

For a 320 comparison pass the original mode reference to the same evaluation and replay tools with a single calibrated score. Omit `--runner` for host-only replay or `--voc-test` to skip the 500 stationary controls.

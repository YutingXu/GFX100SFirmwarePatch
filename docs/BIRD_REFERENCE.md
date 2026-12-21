# Rethinking Bird acquisition

**Do not promote V3 or lower its threshold.** Give the tracker more reliable observations. Use a stronger offline detector to quantify the opportunity before spending the XP4 instruction budget on another small model.

## Where the 215 misses came from

On the same [112 COCO validation photos](AF_FOLLOW.md), V3 returned 54 boxes. Only 18 met the one-to-one IoU ≥ 0.5 rule. Its highest-ranked center landed inside a bird on 25 photos. Even that weaker criterion leaves 87 photos without a useful first point.

| Shorter side on a 96 × 96 frame | Birds | V3 matches | Pretrained reference matches |
|---|---:|---:|---:|
| Under 4 pixels | 86 | 0 | 4 |
| 4 to under 8 | 37 | 0 | 9 |
| 8 to under 16 | 42 | 1 | 20 |
| 16 to under 32 | 44 | 5 | 29 |
| 32 or more | 24 | 12 | 22 |

V3 floor-samples a single luma image and predicts one box per cell on a 6 × 6 grid. During training it skips augmented boxes smaller than four samples on either axis. Two targets with centers in the same cell compete for one training slot. These are structural limitations. A bounding box can span cells and the model can regress sub-cell centers, so 16 pixels is not a hard minimum. V3 also missed half the largest group.

## Controlled checks

The offline FP32 reference uses [NanoDet-Plus-m](https://github.com/RangiLyu/nanodet), 320 × 320 BGR, a 0.35 score floor, bird as the winning class, 0.45 suppression and at most eight predictions. V3 uses its compiled C inference kernel. The operating points differ. The reference tests what stronger inputs could do for tracking and is not a candidate firmware dependency.

| Run | Matches / 233 | Unmatched boxes |
|---|---:|---:|
| V3 threshold 24 | 18 | 36 |
| V3 threshold 16 | 27 | 110 |
| V3 threshold 0 | 44 | 587 |
| Reference with grayscale reduced to 96 then enlarged | 28 | 14 |
| Reference with grayscale at 320 | 71 | 13 |
| Reference with color at 320 | 84 | 17 |

The last three runs keep the network and threshold fixed. Removing spatial detail cost 43 matches in grayscale. The color input added 13 at full size. The remaining errors include many very small birds. Neither model provides reliable general-scene recall. These photos have been used repeatedly in development.

On a separate sample of 500 VOC 2007 test images without bird labels, V3 fired on 77 images and the color reference on 4. To select this subset, order image IDs by SHA-256 of the ID text, skip images with any bird box and take the first 500. The count measures negative-image triggers, not optical false locks.

A separate 43,773-parameter RGB Bird-only pilot trained from scratch at 192 × 192 with a 12 × 12 grid and log-scale size targets. After 150 epochs at an initial decision threshold of 0.5 it matched only 7 birds, with 8 unmatched boxes and 14 negative images triggered. This single operating point does not compare recall at equal false-positive rates. Keep the pilot experimental.

## Detector and tracking are different problems

Replay the same four DAVIS clips with the [existing C controller](AF_FOLLOW.md). Each clip starts with one simulated tap at the first label center. Later labels only score predictions. A lock here is an association decision, never an optical measurement.

| Input | Detector observations requested | Matching locked frames | Other locked frames | Matching held markers | Other held markers |
|---|---:|---:|---:|---:|---:|
| V3 every frame | 280 | 8 | 25 | 0 | 0 |
| Reference every frame | 280 | 244 | 3 | 0 | 0 |
| Reference every fourth frame | 71 | 53 | 3 | 153 | 13 |

The 244 matches comprise 49, 77, 49 and 69 frames in blackswan, flamingo, mallard-fly and mallard-water. These are highly correlated observations from four clips. The sparse trial subsamples cached outputs starting at index zero. Between observations it scores a frozen display rectangle without updating the controller. Held markers cannot authorize lens motion. The simulated cadence assumes instantaneous inference and excludes a watchdog. No time savings were measured.

## Architecture decision

Keep the selectable Bird specialist. Use the large model on the development machine to teach a smaller model where a bird is, retain color and fine scale in a crop around the selected AF point, then use the existing XP4 tracker between recognition updates. Require independent focus confirmation. Evaluate independent clips with absence, crossings, partial occlusion and defocus before enabling control. Report target switches, time to acquire, final sharpness and measured camera latency at matched negative trigger rates.

The local FujiMod 320 INT8 graph metadata and benchmark report indicate roughly 1.24 MiB of graph storage and 1.04 MiB of activation memory. Its runtime uses NEON, outside this project's core-integer SMLAD and D16 profile. The results above used host FP32 inference. They cannot be quoted as XP4 accuracy or throughput.

## Reproduction

Use the same [dataset layout](AF_FOLLOW.md) with NumPy, Pillow, ONNX Runtime and Clang. The reference file used here has SHA-256 `4f12723cce3d48e47ca92cb925ba74d97a965c069208edca660bbb9f7ce2c610`. No external weights or photos are bundled.

```sh
python3 -m tools.bird_reference --bird v3.gscs --reference nanodet_plus_m_320.onnx \
  --coco /data/coco --coco128 /data/coco128 --voc-test /data/test/VOCdevkit/VOC2007 \
  --davis /data/DAVIS-2017-trainval-480p.zip
```

The CLI covers the V3 and FP32 reference comparisons. The independently trained 192 pilot is a separate experiment.

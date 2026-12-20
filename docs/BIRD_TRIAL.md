# Bird AF with more real scenes

**Use the new weights for offline experiments only.** The detector locates a whole bird in one frame. It cannot choose an eye, measure focus error or drive the lens. General-scene recall remains low even though both tested operating points improved on the earlier [Bird specialist](AF_SPECIALISTS.md) in a fresh test.

## Fresh scene test

We froze both model files and both threshold choices before evaluating the separate [VOC 2007 test set](https://www.robots.ox.ac.uk/~vgg/projects/pascal/VOC/voc2007/index.html). Its 4,952 images contain 576 labeled birds and 4,663 images with no bird label. A match requires IoU ≥ 0.5 with an unused bird box. Each negative image counts once if any prediction appears. Unmatched predictions also include duplicate and poorly localized boxes on positive images.

| Weights | Threshold | Matched / 576 | Recall | Unmatched predictions | Negative images triggered / 4,663 |
|---|---:|---:|---:|---:|---:|
| Earlier | 24 | 42 | 7.3% | 1,267 | 945 (20.3%) |
| Expanded | 24 | 67 | 11.6% | 823 | 694 (14.9%) |
| Earlier, calibrated | 33 | 5 | 0.9% | 149 | 123 (2.6%) |
| Expanded, calibrated | 32 | 24 | 4.2% | 116 | 98 (2.1%) |

The default threshold of 24 gives the fairest fixed-setting comparison. For a separate low-trigger experiment we selected each model's threshold using only 5,449 negative images from [VOC 2012](https://www.robots.ox.ac.uk/~vgg/projects/pascal/VOC/voc2012/index.html) validation. We chose the lowest integer threshold with at most 4% of those images reaching it in any grid cell. This is an experimental target. It cannot guarantee a field false-lock rate. The expanded model at 32 still missed 552 birds on the fresh test.

## Other checks

| Split | Earlier at 24 | Expanded at 24 | Earlier at 33 | Expanded at 32 |
|---|---:|---:|---:|---:|
| [CUB-200-2011](https://data.caltech.edu/records/65de6-vp158) test matches / 5,794 | 1,675 | 3,364 | 427 | 1,775 |
| VOC 2007 validation matches / 305 | 23 | 40 | 4 | 13 |
| VOC 2007 validation negative triggers / 2,359 | 443 | 374 | 38 | 66 |
| [COCO128](https://docs.ultralytics.com/datasets/detect/coco128/) matches / 16 | 0 | 0 | 0 | 0 |
| COCO128 negative triggers / 124 | 33 | 33 | 2 | 3 |

CUB has one annotated bird per photo and no negative scenes. Its gain overstates the general-scene result. The calibrated model also triggered more often than its predecessor on the two smaller negative checks. A useful next test would stratify recall by bird size and compare an AF-point crop against the full frame at a matched negative trigger rate.

## Training and runtime

The original Bird pilot used 182 positive and 2,319 negative training images. This run combined the official CUB training partition with the VOC 2007 and 2012 training splits. We removed two repeated 96 × 96 luma frames. The resulting 6,574 positive and 7,636 negative frames had no exact pixel overlap with the evaluation or calibration sets. This check does not rule out similar shots of the same scene.

Each of the 581 positive VOC scenes received ten sampling entries to balance the 5,993 unique CUB examples. We used the same compact network, seed and augmentation as the earlier specialist, with 180 epochs of 1,024 positive and 1,024 negative draws. Both the training schedule and data changed. The comparison cannot isolate the effect of any single change.

The model is still 14,960 bytes. The calibrated export matched the host C kernel byte for byte on 126 COCO128 images under ARM emulation and averaged 6,214,989 guest instructions per call. Camera latency and continuous tracking are unmeasured. No weights or photos ship in this repository.

## Reproduce

Use the [specialist prerequisites](AF_SPECIALISTS.md). CUB requires its images and three annotation files at the dataset root. Keep the VOC 2007 trainval and test archives in separate directories. The optional baseline compares a local copy of the earlier Bird model. Use a fresh output directory.

```sh
python3 -m tools.bird_trial --voc2007 /path/to/trainval/VOCdevkit/VOC2007 \
  --voc2012 /path/to/VOCdevkit/VOC2012 --cub /path/to/CUB_200_2011 \
  --voc-test /path/to/test/VOCdevkit/VOC2007 --baseline /path/to/old/bird.gscs \
  --output build/bird-trial
```

Use `--model /path/to/bird.gscs` to skip training. The trial emits the calibrated exports and a JSON report. Use the [separate ARM and COCO128 commands](AF_SPECIALISTS.md) with `--mode bird` and the desired file. For this run the calibrated file's SHA-256 was `2c8a05d23a0ae01452070f4c3637b3c6fd3c5cf5fb52f1b0bba0223b8524536e`.

# Can a small CNN drive subject AF on GFX100S 2.13?

See [one compact detector per AF mode](AF_SPECIALISTS.md) for the Bird, Animal and Vehicle experiments.

**Keep the detector offline.** The ARM kernel ran correctly against the host reference, but the available experimental model missed all 122 labeled targets at its default threshold. This PR adds evaluation tools. It leaves the firmware build flags and subject tracking behavior unchanged. There is no bundled model and no startup call to the existing model loader.

See the [camera dataset guide and real-photo training pilots](AF_DATASETS.md) for the follow-up experiments.

## Photo evaluation

We ran [the C kernel](../payload/src/pro_subject_cnn.c) on [COCO128](https://docs.ultralytics.com/datasets/detect/coco128/). Of 128 photos, 126 had matching label files. We excluded images 250 and 508 instead of counting missing labels as negatives. The mapping uses zero-based COCO indices for animals (15–23), birds (14), cars (2), motorcycles (3), airplanes (4) and trains (6). Other labels, including trucks and buses, are outside this test.

We converted JPEGs to grayscale with Pillow, then sampled the full frame at floor(x × width / 96), floor(y × height / 96). This mirrors the live-view chase sampler. Feeding full-size images directly to the kernel would select different pixels. JPEG luma is an approximation to the camera feed.

We enabled all six classes and used the model's 45% non-maximum suppression threshold. Each prediction in descending score order can match one unused ground-truth box of the same class at intersection over union (IoU) ≥ 0.5. A negative image has no mapped target label. The table counts detections and images separately.

| INT8 objectness threshold | Correct boxes | Unmatched predictions | Missed targets | Negative images with predictions / 80 |
|---:|---:|---:|---:|---:|
| 0 | 3 | 73 | 119 | 47 |
| 12 | 1 | 57 | 121 | 36 |
| **24 (model default)** | **0** | **48** | **122** | **29** |
| 48 | 0 | 26 | 122 | 19 |
| 72 | 0 | 9 | 122 | 8 |

At the default, 42 photos produced boxes. As a control, the same model found 423 of 429 targets with zero extra predictions on 512 procedural frames generated locally by FujiMod's `make_dataset(512, seed=11345)`. That generator draws a single shape or an empty background. Its results do not transfer to photographs. This small photo sample measures one model and mapping. It cannot establish field accuracy or the stock XP4 face detector's false-positive rate.

## ARM cost and alternatives

The GSC1 network uses a 96 × 96 luma input, depthwise and pointwise INT8 convolutions and a 6 × 6 grid with 11 values per cell. One pass costs 2,443,392 nominal multiply-accumulates. The 49,316-byte blob, 55,296-byte activation arena and 9,216-byte luma buffer total 113,828 bytes before context, output, stack and any extra frame buffering.

We ran slot A under FujiMod's Dynarmic ARMv7 runner with NEON disabled. Each build used Apple Clang 21 and passed both slot audits. Across the 126 photos, both builds exactly matched the host's 396 raw output bytes per image, counts and decoded boxes at the default threshold.

| CNN compilation | Slot A bytes | Mean guest instructions / detect | Min–max |
|---|---:|---:|---:|
| Current `-Os` | 316,144 | 13,690,140 | 13,451,619–13,831,716 |
| Experimental `-O3` | 317,360 | 11,823,013 | 11,586,299–11,965,263 |

Compiling just the CNN with `-O3` saved 13.6% of instructions for 1,216 more bytes. At 30 detections per second this would still require about 355 million guest instructions per second. The measurement covers `gfx_pro_subject_cnn_detect` on prepared luma, including decoding. It excludes model loading, live-view sampling and scheduling. Instruction counts cannot establish camera latency or shutter deadline margin.

If the current network is too expensive, test half-width stages (8, 16, 32, 48, 64, 64 channels) at the same resolution before reducing spatial detail. Summing kernel area × input channels × output channels × output area, with one filter per input channel for depthwise layers, gives 760,896 MACs. The same packing scheme would require 15,396 model bytes and 27,648 activation bytes. These are design estimates. This variant needs retraining, a distinct model version and kernel changes. The current loader enforces the full-width layout.

## Reproduce offline

Run from the repository root with host Clang, Python and Pillow. Supply a local GSC1 file and the extracted COCO128 directory. No camera firmware is needed. Use `--threshold 0` on the first command to try a different threshold. The optional second command needs the patcher's ARM build tools and a local FujiMod `gfx100s_af_bench` executable. Repeat with `--o3` to compare builds.

```sh
python3 -m tools.bench_subject_cnn --model SUBJECT.GSC --coco128 coco128
python3 -m tools.bench_subject_arm --model SUBJECT.GSC --coco128 coco128 \
  --runner /path/to/gfx100s_af_bench
```

The test inputs are external. For comparison, the SHA-256 digests were

- `SUBJECT.GSC` — `db49f8d27a5f6150a489d15faf70e326b4507394da49f65bcc81f6ae05de4f1c`
- `coco128.zip` — `61e5e3028863d8ffc3b81d6a514603954889f0edd5e4b44c4ce60b2da99aeb8e`

## Before camera integration

1. Train on real luma crops with small subjects, clutter, motion blur and hard negatives. Hold out complete scenes and sequences. Check each subject mode separately. The current decoder selects the strongest enabled class, so a mask can change the winning label.
2. First log predictions without changing AF targets. Copy luma while the producer owns the frame. The cached YUV pointer alone cannot ensure buffer lifetime. Skip stale or repeated frames, throttle detection and track between updates. Measure task stack use, worst-case timing, false locks and reacquisition on hardware.
3. Keep predictions out of the stock face list until its ABI is verified. The existing [injection code](../payload/src/pro_stock_af_chase_neon.c) replaces the count, writes pixel coordinates and leaves history indices at offsets `0x94` and `0x95` untouched. The [consumer](../payload/src/pro_stock_cdaf_eye5_neon.c) indexes history through those bytes and treats centers and size as Q7 values (128 units per pixel). Prefer a separate subject candidate path that preserves face and eye priority.

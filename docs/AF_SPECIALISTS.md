# One compact detector per AF mode

**Use the selected subject mode to pick one model.** This offline experiment trains independent Bird, Animal and Vehicle detectors. The Animal and Vehicle pilots improved on the full-width baseline in the VOC comparison. Bird produced too many false triggers. All three still miss most targets. Leave lens control and the stock face list untouched.

The [expanded Bird trial](BIRD_TRIAL.md) adds CUB, more negative scenes and a separate threshold calibration set.

## Selection and memory

| Camera mode | Menu ID | Offline weights | Target |
|---|---:|---|---|
| Bird | 3 | `bird.gscs` | Bird |
| Animal | 4 | `animal.gscs` | Cat, cow, dog, horse or sheep in VOC |
| Vehicle | 5 | `vehicle.gscs` | Car, motorcycle, airplane or train |

The [native menu](../payload/src/pro_native_menus.h) exposes one Vehicle option. The detector only needs to localize the selected group. Human + Eye retains the existing face and eye path. Off and Auto do not select a specialist. Running all three per frame would defeat the compute savings.

Each model is trained from scratch. They share the SMLAD kernel and architecture, with no shared weights. The six hidden widths are 8, 16, 32, 48, 64 and 64. Each 6 × 6 grid cell predicts objectness and four box parameters. Removing the predicted class scores lets a single-target model rank boxes by objectness. The channel reduction accounts for most of the savings.

| Resource per active detector | Six-class GSC1 | Single-mode GSCS |
|---|---:|---:|
| Model bytes | 49,316 | 14,960 |
| Activation scratch bytes | 55,296 | 27,648 |
| Luma bytes | 9,216 | 9,216 |
| Total bytes before stack, context and output | 113,828 | 51,824 |
| Nominal multiply-accumulates | 2,443,392 | 747,072 |

All three files together need 44,880 bytes of storage. The benchmark loads one at a time. A future camera integration should stop inference before reusing a model buffer, discard old detections on mode changes, verify the new file and mode, and leave subject inference off if loading fails. The current camera build has no such loader. Its existing static reservations are unchanged.

The GSCS research layout uses a separate magic, the native mode at byte offset 32, and a CRC covering that field. The benchmark requires a matching mode. It builds only the detector source with `GFX_SUBJECT_SPECIALIST_BENCH` and executes the isolated kernel. Normal builds retain GSC1. The earlier padded six-class experiment used a different head and format.

## Matched-mode comparison

On the [VOC 2007 split](AF_DATASETS.md), each run uses the same 2,510 validation photos. For the baseline, the previous full-width VOC model uses the camera's corresponding class mask. All allowed subtypes count as one target group, including for Vehicle. A match requires IoU ≥ 0.5 with an unused target. A negative photo has no mapped target of the selected group. Each row is a separate mode test. Results cannot be summed to describe a single automatic pass.

| Mode | Labeled boxes | Baseline matches | Specialist matches | Baseline negative photos triggered | Specialist negative photos triggered |
|---|---:|---:|---:|---:|---:|
| Bird | 305 | 10 | 23 | 114 / 2,359 | 443 / 2,359 |
| Animal | 997 | 64 | 124 | 257 / 1,851 | 195 / 1,851 |
| Vehicle | 1,360 | 130 | 178 | 235 / 1,790 | 195 / 1,790 |

The default objectness threshold was 24 and NMS was 45%. Score calibration differs. Raising Bird to 30 reduced negative triggers to 111, near the baseline's 114, but left only 7 matches. The Bird training split had just 182 positive images. Prioritize more diverse bird examples and difficult backgrounds before any camera trial.

The specialists used 60 epochs of 2,048 samples, half positive and half negative, sampled with replacement, with scale, translation, horizontal flip, brightness and contrast augmentation. Training retained the largest target per grid cell and skipped boxes under four pixels on either side. The earlier six-class pilot used a different training schedule and sampling strategy. This compares complete pilots and cannot isolate the effect of specialization alone.

## External check and ARM cost

On the same 126 labeled COCO128 photos used in the [original benchmark](SUBJECT_CNN.md), the compact host C and ARMv7 implementations agreed on all 180 raw output bytes per frame, counts and decoded boxes for every mode. The runner used the size-optimized slot A payload with NEON disabled.

| Mode | Matched boxes | Unmatched predictions | Mean guest instructions per call |
|---|---:|---:|---:|
| Bird | 0 / 16 | 39 | 6,165,274 |
| Animal | 5 / 46 | 19 | 6,157,554 |
| Vehicle | 1 / 60 | 23 | 6,116,041 |

The full-width VOC pilot averaged 13,638,294 instructions per call in the prior all-class run. Each specialist uses about 55% fewer instructions. These measurements exclude camera scheduling, frame acquisition and lens movement. Hardware latency remains unknown.

## Reproduce locally

Use Python, Pillow, NumPy, PyTorch and host Clang. The trainer uses MPS when available and otherwise runs on CPU. Supply the extracted VOC 2007 trainval directory. No firmware, photos or weights are distributed here.

```sh
python3 -m tools.train_subject_specialists --voc2007 /path/to/VOCdevkit/VOC2007 --output build/specialists
python3 -m tools.bench_subject_cnn --mode animal --model build/specialists/animal.gscs --voc2007 /path/to/VOCdevkit/VOC2007
python3 -m tools.bench_subject_cnn --mode animal --model /path/to/full.gsc --voc2007 /path/to/VOCdevkit/VOC2007
```

Pass `--mode bird`, `--mode animal` or `--mode vehicle` to the trainer to train only one. The optional ARM check requires the patcher toolchain, an extracted COCO128 directory and the local FujiMod runner.

```sh
python3 -m tools.bench_subject_arm --runner /path/to/gfx100s_af_bench --mode animal \
  --model build/specialists/animal.gscs --coco128 /path/to/coco128
```

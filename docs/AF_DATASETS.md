# Datasets for subject AF

See [one compact detector per AF mode](AF_SPECIALISTS.md) for the Bird, Animal and Vehicle experiments.

The first question is whether the detector can find a subject in a single frame. A useful camera also has to choose a focus point on that subject, keep its identity through occlusion, and move the lens in time. Each step needs different labels.

| What to test | Data to use | Measurement |
|---|---|---|
| Six-class subject detection | [PASCAL VOC 2007](https://www.robots.ox.ac.uk/~vgg/projects/pascal/VOC/voc2007/index.html) for a pilot, [COCO](https://cocodataset.org/#download) for more varied training scenes | Per-class recall and precision by subject size. Reserve COCO validation for evaluation. [COCO128](https://docs.ultralytics.com/datasets/detect/coco128/) is drawn from COCO training, so exclude those IDs from training if retaining that check. |
| Bird focus point | [Caltech CUB-200-2011](https://data.caltech.edu/records/65de6-vp158) has bird boxes and part locations | Score visible landmarks in a higher-resolution crop after detection. Report missed birds separately. |
| Pet head selection | [Oxford-IIIT Pet](https://www.robots.ox.ac.uk/~vgg/data/pets/) provides head boxes and segmentation | Check whether the selected AF point lands inside the head. Keep head labels separate from whole-animal boxes. |
| False locks in clutter | [Caltech Camera Traps](https://lila.science/datasets/caltech-camera-traps) includes empty scenes and 140 camera locations | Hold out locations. Count triggers on explicitly empty images. A missing box alone does not establish absence. |
| Continuous tracking | [LaSOT](https://vision.cs.stonybrook.edu/~lasot/download.html) supplies target boxes and flags for full occlusion and leaving the frame | Split by video. Count stale locks during absence, then measure frames to reacquire the original subject. Other objects in a single-target video may be unlabeled. |
| Defocus and focus selection | [Learning to Autofocus](https://learntoautofocus-google.github.io/) provides 510 focal stacks | Check how detections change across a focus sweep. Its focus indices cannot calibrate a GFX lens. |

**Recommended next experiment.** Add more real training images from COCO, balance small and large subjects, and hold out entire scenes. In parallel, check a crop-based bird or pet head localizer. The current pilot found only one of 305 labeled birds on VOC validation. A second stage cannot recover a target the first stage never proposes. Measure both stages separately.

For final validation, capture GFX100S live-view sequences with frame timestamps, target markings, occlusions and lens or focus state where available. Replay detections without commanding the lens. Only hardware tests can establish shutter delay and final focus. The datasets above do not establish the stock XP4 face detector's false-positive rate. Check each provider's terms before distributing images or weights.

## VOC 2007 pilot

We used the official train and validation IDs from `VOCtrainval_06-Nov-2007.tar` ([archive checksum reference](https://github.com/pytorch/vision/blob/main/torchvision/datasets/voc.py)). The training split had 2,501 photos and validation had 2,510. IDs and exact 96 × 96 luma frames were disjoint. The validation split contained 2,662 mapped boxes and 994 photos without a mapped target. These photos may contain people or other objects.

The [VOC annotations](https://www.robots.ox.ac.uk/~vgg/projects/pascal/VOC/voc2007/htmldoc/index.html) use one-based inclusive box coordinates. We grouped cat, cow, dog, horse and sheep as animal and kept bird, car, motorbike, aeroplane and train separate. We scored difficult and truncated instances too. This diagnostic uses [the same class and IoU ≥ 0.5 matching rule](SUBJECT_CNN.md) as the COCO128 run. It does not compute official VOC average precision.

| Weights | Matched / 2,662 | Recall | Unmatched predictions | Triggers on negative photos / 994 |
|---|---:|---:|---:|---:|
| Original GSC1 | 15 | 0.56% | 774 | 297 |
| VOC full width | 146 | 5.48% | 592 | 157 |
| VOC half width | 60 | 2.25% | 372 | 96 |

The two pilots trained from scratch for 30 epochs with the same 96 × 96 luma inputs, horizontal flips, translation, brightness and contrast changes, then post-training INT8 quantization. Training kept the largest target when several centers occupied the same grid cell and skipped boxes narrower or shorter than four pixels. Both pilots used objectness threshold 24 and NMS 45%. Score calibration can differ between models. Lower trigger counts alone do not establish better AF.

All three models missed all 122 mapped targets on the separate 126-photo COCO128 check. Neither pilot is suitable for controlling focus. On those photos the ARM payload and host C agreed byte for byte on both pilots' raw outputs and detections.

**SMLAD** is the ARM instruction used by the pointwise convolution kernel. GSC1 contains the weights and quantization parameters. The half-width network uses 8, 16, 32, 48, 64 and 64 channels. Its experimental compact export is 15,396 bytes. To test it through the existing kernel, we zero-padded channels to the 49,316-byte GSC1 layout. These checks establish no compact-runtime speedup. The current firmware loader accepts only the full layout.

## Recheck a local model

With Pillow and host Clang installed, point the benchmark at the extracted VOC directory. The command always reads the validation split. It rejects incomplete or repeated ID lists. The pilot weights, training photos and compiler outputs stay outside the repository.

```sh
python3 -m tools.bench_subject_cnn --model SUBJECT.GSC --voc2007 /path/to/VOCdevkit/VOC2007
```

For this run, the full-width pilot file had SHA-256 `a2a387d53b54b9996a6c4c4ffaf4251de0b134e765c322746e3b082de181ea3e`. The padded half-width file had SHA-256 `455ac7d00104e8682af934a40c3d5db53fc0be199ea1ddf83a42e0399bd44e8a`.

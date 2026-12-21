# Bird acquisition, head and eye refinement

The best lower-compute trial searches near the selected point from the first frame. A separate model refines the bird into an estimated head and eye. Both run on the development host. The [motor experiment](GF50_MOTOR.md) uses independent synthetic depth observations.

## Detector compute

The [student builder](../tools/bird_student.py) resizes the [320 Bird graph](AF_SYSTEM.md) to 128 × 128. It keeps the pretrained backbone and box filters frozen. From 2,971 COCO training photos and 2,319 VOC 2007 train negatives, it fits a regularized residual to the class logits at each scale. Targets are the larger teacher's scores aligned to the smaller grids. This is limited head distillation. Reducing resolution provides the compute savings.

- The reference uses 434,596,800 convolution multiply-accumulates per pass. Both 128 variants use 69,535,488, an 84% reduction. Model storage stays near 4.4 MiB in FP32.
- [Calibration](../tools/bird_calibrate.py) chooses the lowest threshold from 0.10 in 0.01 steps that triggers on at most 1% of the 5,449 VOC 2012 validation images without labeled birds. The baseline uses 0.31 (53 triggers) and the student uses 0.20 (52). This calibrates the full-frame detector. The same thresholds are reused for crops.
- On 112 [COCO development photos](BIRD_REFERENCE.md) both calibrated full-frame variants matched 36 of 233 birds with 10 other predictions. At the uncalibrated 0.35 setting the baseline matched 29 and the student 14. The 320 reference matched 87 at 0.35. The lower resolution loses detail. Distillation did not improve full-frame recall at the calibrated operating points.

## Tracking and reacquisition

[Replay](../tools/bird_refine.py) uses the same four DAVIS clips, first-label tap, 120 ms minimum request interval, 80 ms simulated delivery delay and two-hit confirmation as [the stream benchmark](AF_SYSTEM.md). Later annotations are only used for scoring. Each request calls one detector. The crop spans half the frame in each dimension, centered on the projected marker or the initial tap when there is no marker. Mixed mode starts full-frame and uses a crop only while the marker is visible.

| 128 variant | Search | Correct markers / 280 | Other markers | Absent |
|---|---|---:|---:|---:|
| Baseline | Full | 115 | 14 | 151 |
| Baseline | Mixed | 115 | 32 | 133 |
| Baseline | Crop | 159 | 30 | 91 |
| Student | Full | 127 | 32 | 121 |
| Student | Mixed | 137 | 37 | 106 |
| Student | Crop | 182 | 19 | 79 |

The student crop produced 42, 75, 32 and 33 correct markers in blackswan, flamingo, mallard-fly and mallard-water. On 500 repeated VOC test stills without labeled birds, the student produced five full-frame markers and four crop markers using the frame center. Those controls are independent of video motion. The 320 reference achieved 213 correct markers on the same videos. A correct marker requires intersection over union at least 0.5. This is a development comparison on correlated frames with a favorable initial tap.

## Eye refinement

[The landmark network](../tools/bird_landmarks.py) trains on the official [CUB-200-2011](https://www.vision.caltech.edu/datasets/cub_200_2011/) split, using 5,994 training photographs for 20 epochs. An 80 × 80 RGB crop includes 10% padding on every side. The network predicts two 20 × 20 heatmaps in one pass. The head label is a proxy formed from at least two visible landmarks among beak, crown, forehead, nape and throat. Search for an eye within 0.2 normalized units of the estimated head. The cost is another 13,273,600 convolution MACs per selected bird.

There are 5,794 test photographs. 5,623 have at least one visible eye annotation. Score a hit if the predicted point is within Euclidean distance 0.05 of either visible eye after normalizing each axis by the padded ground-truth crop dimensions. This is a research tolerance. All applicable photos count, including detection misses. For annotated crops, the predicted head was within 0.10 of the proxy on 4,983 of 5,793 eligible photos.

| Input to the landmark network | Crops evaluated | Eye hits / 5,623 before confidence filtering | Hits / points emitted at score ≥ 0.80 | Points on 171 photos without visible eye labels at ≥ 0.80 |
|---|---:|---:|---:|---:|
| Annotated bird box | 5,794 | 3,900 | — | — |
| Highest scoring student box | 4,449 | 2,901 | 706 / 786 | 15 |
| Highest scoring reference box | 5,540 | 3,710 | 1,026 / 1,128 | 21 |

At a 0.50 eye score the reference emitted points on 142 of 171 photos with no visible eye label. At 0.90 it emitted only 87 points across the entire test set. Score is a heatmap value, not a calibrated probability. Withhold eye priority when evidence is weak. Further evaluation needs small, occluded and defocused subjects. The CUB experiment uses full-frame acquisition and the highest-ranked box. The DAVIS experiment evaluates boxes only. There is no end-to-end optical AF accuracy result.

## Reproduce

Use the [existing data layout](AF_FOLLOW.md), PyTorch, Pillow, NumPy, ONNX and ONNX Runtime. CUB needs the parts directory as well as images and bounding boxes. Pass the generated 320 Bird reference from the previous walkthrough. Use a fresh directory for the student graphs.

```sh
python3 -m tools.bird_student --reference references/bird.onnx --out low \
  --coco /data/coco --coco128 /data/coco128 --voc /data/trainval/VOCdevkit/VOC2007
python3 -m tools.bird_calibrate /data/VOCdevkit/VOC2012 low > calibration.json
python3 -m tools.bird_refine --models low --calibration calibration.json \
  --coco /data/coco --coco128 /data/coco128 --voc-test /data/test/VOCdevkit/VOC2007 \
  --davis /data/DAVIS-2017-trainval-480p.zip
python3 -m tools.bird_landmarks /data/CUB_200_2011 landmarks.pt
python3 -m tools.bird_cascade --cub /data/CUB_200_2011 --weights landmarks.pt \
  --model low/student.onnx --threshold .20
python3 -m tools.bird_cascade --cub /data/CUB_200_2011 --weights landmarks.pt \
  --model references/bird.onnx --threshold .35
```

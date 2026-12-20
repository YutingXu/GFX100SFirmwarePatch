# Can the marker stay on the intended subject?

Use **weak continuation for Bird**, **appearance memory for Animal** and **geometric gating for Vehicle** as candidates for shadow testing. Leave lens selection native. The tracker still struggles with crossings and the center of a correct box can lie on background. This is an exploratory comparison on previously examined clips. A fresh set of scenes and camera measurements is needed.

## What changed

The [host policy](../tools/af_identity.py) uses the selected 128-pixel detector and the [corrected target manifest](AF_TARGETS.md). Bird and Animal use a half-frame crop at the marker or tap. Vehicle uses a full frame. Only the initial tap comes from a label. A separate policy instance owns each tap and mode. The C display tracker checks two observations and uses patch translation between replies. The 40 ms frames, 120 ms requests and 80 ms latency are simulated. Host policy state assumes that every request completes in order before the next one. A device implementation would have to commit state only on a valid, unexpired completion and discard it on reselection.

- **Base** uses thresholds of 0.20, 0.34 and 0.42 for Bird, Animal and Vehicle respectively. **Low** always uses 0.10.
- **Support** retains base acquisition and selection. With a displayed marker and a recent strong candidate, it also admits weak boxes overlapping the marker by at least 0.35 IoU when there is no strong overlap. Weak evidence expires after 240 ms without a strong refresh.
- **Gated** starts near the tap, ranks candidates by overlap and confidence, and abstains on close ties. It can use weak evidence near a recent strong box during confirmation or recovery. A candidate anchors the host search before the display tracker confirms lock.
- **Memory** adds cosine similarity to the initial and most recent strong appearance. Cached evidence expires after 480 ms without a strong update. **Reuse** checks appearance at the motion-projected marker before recognition. At most one detector call can be skipped after each strong observation. This tests display continuity only. A verified crop supplies no new depth measurement.

## Results

A box match requires IoU ≥ 0.5. The next three columns count where displayed centers landed. Unshown frames are part of the denominator. The negative control repeats each of 500 VOC test images per mode through the first two decisions with a center tap. It measures initial false markers on stationary scenes. It cannot measure drift after the target leaves. Frames within a clip are correlated.

| Mode | Policy | Boxes / frames | On target | Other ID | Background | False markers / 500 | Detector calls | Appearance crops |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| Bird | Base | 182 / 280 | 119 | 0 | 82 | 4 | 95 | 0 |
| Bird | Low | 191 / 280 | 113 | 0 | 106 | 29 | 95 | 0 |
| Bird | Support | 192 / 280 | 123 | 0 | 81 | 4 | 95 | 0 |
| Bird | Gated | 195 / 280 | 108 | 0 | 99 | 3 | 95 | 0 |
| Bird | Memory | 183 / 280 | 84 | 0 | 108 | 3 | 95 | 121 |
| Bird | Reuse | 183 / 280 | 85 | 0 | 116 | 3 | 73 | 121 |
| Animal | Base | 339 / 460 | 339 | 55 | 24 | 4 | 155 | 0 |
| Animal | Low | 367 / 460 | 386 | 22 | 9 | 91 | 155 | 0 |
| Animal | Support | 339 / 460 | 339 | 61 | 24 | 4 | 155 | 0 |
| Animal | Gated | 323 / 460 | 334 | 19 | 38 | 2 | 155 | 0 |
| Animal | Memory | 336 / 460 | 345 | 12 | 42 | 2 | 155 | 231 |
| Animal | Reuse | 331 / 460 | 339 | 25 | 36 | 2 | 98 | 220 |
| Vehicle | Base | 190 / 388 | 192 | 0 | 0 | 1 | 131 | 0 |
| Vehicle | Low | 240 / 388 | 315 | 2 | 17 | 116 | 131 | 0 |
| Vehicle | Support | 200 / 388 | 204 | 0 | 0 | 1 | 131 | 0 |
| Vehicle | Gated | 204 / 388 | 208 | 0 | 0 | 0 | 131 | 0 |
| Vehicle | Memory | 204 / 388 | 208 | 0 | 0 | 0 | 131 | 98 |
| Vehicle | Reuse | 201 / 388 | 208 | 0 | 0 | 0 | 102 | 100 |

Animal memory reduces other-object centers from 55 to 12. On dogs-jump it only puts 6 centers on the intended dog and leaves 36 frames without a marker. Abstention explains some of the reduction. For Vehicle, reuse avoids 29 of 131 detector calls and keeps the same 208 on-target centers as memory, with three fewer box matches. Keep the simple gate as a reference. The emulated ARM display path matched the host byte for byte on the memory and reuse runs. The two neural networks and proposal selection ran on the host.

## Training and compute

[Three small appearance models](../tools/af_embedding.py) learn to match two independently transformed views of the same labeled object. Each pair passes through shared weights. Training uses VOC 2007 and 2012 train boxes with short side ≥3 in the 96-unit frame. Each model trains for 12 epochs of 16 batches. The 32 × 32 RGB network uses four stride-two convolutions and a pooled 16-dimensional representation. Structured pruning keeps half the channels by batch normalization scale. The resulting widths are 8, 16, 24 and 32, aligned for paired arithmetic after the RGB input. A student can also match the teacher embedding during retraining. The quantization-aware variant simulates signed per-filter weights and 0–127 hidden activations during the second half of training. It runs in floating point with simulated quantization. The descriptor is separate from GSCS.

| Mode | Training crops | Validation crops | Wide teacher | Pruned only | Retrained | Distilled | Distilled with simulated quantization |
|---|---:|---:|---:|---:|---:|---:|---:|
| Bird | 863 | 256 | 214 | 178 | 214 | 215 | 213 |
| Animal | 3,581 | 960 | 909 | 751 | 908 | 912 | 912 |
| Vehicle | 3,624 | 1,280 | 1,180 | 942 | 1,208 | 1,182 | 1,190 |

Each hit identifies the corresponding transformed crop among 64 VOC 2007 validation crops. Incomplete batches are excluded. This proxy cannot establish tracking performance. The retrained Vehicle model wins the proxy. The video experiment uses the quantization-aware model consistently for all modes. Its convolution cost is 212,480 MACs per crop, down from 738,304. Counting every descriptor and detector call, Vehicle reuse saves about 22% of convolution work versus base. No timing claim includes transfer, preprocessing or scheduling. Cache entries store descriptors, not the full detector feature pyramid.

## Motion and point placement

The [motion control](../tools/af_motion_compare.py) fixes detection replies from the base replay and applies zero, one or twice the estimated displacement to the displayed box. One application reproduced the original display bytes. Box matches for the three settings were 179 / 182 / 175 on Bird, 330 / 339 / 327 on Animal and 190 / 190 / 189 on Vehicle. Doubling the shift reduced all three box scores, yet increased Bird center hits from 119 to 126. This isolates display motion with fixed inputs. It cannot identify how the [newer cameras](AF_MEASUREMENTS.md) handle their phase regions.

The [point trial](../tools/af_bird_point.py) applies the [CUB landmark model](BIRD_REFINEMENT.md) to the current visible box. In 204 displayed Bird support frames, 123 box centers, 129 predicted head points and 136 predicted eye points landed somewhere on the bird. Refreshing the head offset only on replies gave 126 hits at 68 refreshes. The comparison computed all frames for scoring. None of the eye scores reached 0.80. DAVIS labels the body, so these are **body-mask hits**, with no evidence of eye accuracy. Retain the eye confidence gate.

## Reproduce

Use the [student training inputs](AF_OPTIMIZATION.md#reproduce), PyTorch and a fresh output directory. Put the three model directories under the same root. The optional ARM runner checks the C display stage. The detector and appearance models are host experiments.

```sh
models=/data/models
weights=/data/af-appearance
for mode in bird animal vehicle; do
  python3 -m tools.af_embedding --voc "$voc" --voc12 "$voc12" --mode "$mode" \
    --output "$weights" > "$mode-training.json"
  python3 -m tools.af_identity --models "$models" --weights "$weights" --davis "$davis" \
    --voc-test "$test_set" --mode "$mode" --runner "$runner" > "$mode-replay.json"
done
python3 -m tools.af_alerts --models "$models" --voc-test "$test_set"
python3 -m tools.af_motion_compare --models "$models" --davis "$davis"
python3 -m tools.af_bird_point --model "$models/bird128/student.onnx" \
  --landmarks landmarks.pt --davis "$davis"
```

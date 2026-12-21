# GFX100S autofocus from live view to capture

This guide covers firmware 2.13, the project's installed hooks, and a separate offline experiment. A sharp picture needs three things to agree at exposure time. The camera must follow the intended subject in the frame, place the focal plane at its current distance and release the shutter at an appropriate time. A box over a bird establishes only the first of those, and even then it can cover the body while the eye is elsewhere.

Follow the experiments from [subject identity and marker placement](AF_IDENTITY.md) through [phase confidence](AF_PHASE_TRIAL.md) to [GF50 motor prediction](GF50_MOTOR.md). The [newer-body implementation audit](AF_MEASUREMENTS.md) covers Direct AF and tracking changes.

The [original GFX100S 2.13 audit](AF_NATIVE_213.md) confirms native time projection, state-dependent adjustments and tracker movement in isolated ARM tests. Measure residual error before adding lead.

## What actually runs

[features.py](../features.py) identifies the hooks. All four profiles include the core phase-detection bounds guard. Only **stills** and **full** enable the AF capture group. The group changes selected calculations within the existing tasks. The firmware still schedules the tasks, selects the AF area, decides how to combine measurements, communicates with the lens and releases the shutter. The following is a functional walkthrough. The exact order and timing of proprietary tasks are unresolved.

### 1. Choose the target and policy

The photographer selects single AF (AF-S), continuous AF (AF-C) or manual focus and a focus area. With the usual shutter AF settings, half-press acquires and holds in AF-S. AF-C repeatedly updates while active. AF-ON and shutter AF settings affect when this starts. A single point restricts the region, a zone gives the camera room to choose, and wide/tracking allows broader selection or following. Face and eye priority can change the selected detail.

[Fujifilm's AF/MF manual](https://app.fujifilm-dsc.com/en-int/manual/gfx100s/menu_shooting/af_mf_setting/) separates three AF-C decisions. Tracking sensitivity controls persistence when something crosses the subject. Speed tracking sensitivity controls the response to changing velocity. Zone switching gives priority to the front, center or automatic continuation within a zone. A bird behind a branch and a bird flying directly toward the camera exercise different controls.

### 2. Obtain fresh image and phase information

The sensor and image processor supply frame data and focus measurements. The face and tracking routines here use processed image data. The full-resolution capture rate cannot establish how often fresh AF data reach each task. See [sensor modes](IMX461_SENSOR_MODES.md). The replay assumes a frame every 40 ms. Actual cadence, readout delay and available processor time must be measured for each live-view and burst mode.

### 3. Find a face and refine the eyes

The native face path supplies face geometry and starting estimates. Our [eye kernel](../payload/src/eye_fast_neon.c) searches a local patch. [Eye5 and face hooks](../payload/src/pro_stock_cdaf_eye5_neon.c) handle candidate classification, refinement, validation and smoothing/projection. The Stage 5 picker writes two scores and two coordinate pairs. This PR reserves both entries even though the caller consumes the first.

The regular build uses a 40 × 40 primary search with retry off. The independent 36 × 36 option changes the sampling grid. The optional retry runs once if exactly one frontal eye is missing and the other is valid. It tests a broader region around the saved estimate and rejects results outside the image, too far from the estimate or too close to the other eye. Credit to [xlxsui](https://github.com/xlxsui/gfx100s-firmware) for the strategy. With both options, 2,521 of 3,042 labeled BioID eyes were within 10% of the inter-eye distance, up from 2,188. See [Eye-AF evaluation](EYE_AF.md) for all four runs and limitations.

### 4. Follow the selected detail in the image

The [CHASE hooks](../payload/src/pro_stock_af_chase_neon.c) convert a 128 × 128 crop from paired luma and chroma to RGB, pool 4 × 4 cells into 32 × 32 features, subtract the mean and apply a Hann window to soften edges. A correlation filter uses Fourier transforms to compare the template with candidate displacements. The response peak estimates movement. Training updates the filter as appearance changes. A strong response can still follow the wrong object after occlusion.

The subject menu adjusts filter regularization. Off, Auto and Bird use 1, Human + Eye and Animal use 2, and Vehicle uses 4. Vehicle also skips the human pupil search. The menu alone does not supply recognition weights. The existing face-list injection path requires an initialized six-class GSC1 model and a valid frame. The standard patch loads none. The new single-mode worker cannot write that list.

### 5. Estimate focus error in depth

The [GFX100S uses hybrid AF](https://www.fujifilm-x.com/global/products/cameras/gfx100s/). Phase detection compares views from different parts of the lens pupil. Displacement gives evidence about the direction and amount of defocus when the signal and calibration suffice. The [core guard](../payload/src/pro_pdaf_safety.c) checks alignment, counts and memory spans before a native phase-curve routine runs. No new phase predictor is installed by these changes.

Contrast detection measures how image detail varies with focus position. A single low-contrast sample alone cannot tell the motor which way to go. Our hooks initialize buffers, evaluate slopes and peaks across 117 zones and fit a local peak from five samples. Native code decides when to use each source. It would be misleading to assume that every capture runs a prescribed phase step followed by a contrast scan. The AF capture group also accelerates selected gain and defect-processing routines.

### 6. Move, measure again and release

The native controller translates focus error into lens-specific requests, with feedback from the lens and later sensor samples. Focus travel, direction, settling time and measurement quality all matter. A bird flying toward the lens can stay centered while rapidly going out of focus. Sliding a rectangle sideways cannot solve that problem.

The [separate simulated drive](AF_FOLLOW.md) requires a current observed target, a calibrated signed error with matching identity and timestamp, valid travel limits and a ready lens. It limits each move, ignores tiny errors and requires confirmation before reversing. Loss can stop a pending move. Its virtual GF63 exercise used synthetic distances. The experimental marker has no path into this controller or a physical lens.

At full press, the camera applies the AF-S or AF-C focus/release priority. Release priority permits an exposure while focus is incomplete. Focus priority can delay exposure. Even a successful focus indication can precede motion during shutter delay. Check the intended detail in the captured image and record shutter delay separately.

## What the newer bodies tell us

The [six firmware samples](AF_RELEASE_DELTAS.md) include both sides of the GFX100S II 1.10 and GFX100 II 2.30 AF changes. Both pairs already had TSK_DIRECT_AF. The [implementation audit](AF_MEASUREMENTS.md) traces an interpolation path to lens control on all six releases. Both updates also dropped a conditional rectangle adjustment in the inspected tracking region. Its effect on accuracy is unknown. The [platform comparison](GFX_AF_PORT.md) explains the sensor and processor differences. We can test timing and association ideas independently on XP4.

## Offline detector and tracker

The new C [stream](../payload/src/pro_af_stream.c) and [worker](../payload/src/pro_af_worker.c) are excluded from the camera build. The replay serializes events and simulates latency. It does not create an RTOS thread.

1. A tap selects the search point. Bind one [independently trained GSCS](AF_SPECIALISTS.md) model for Bird, Animal or Vehicle. Validate its size, mode, header and checksum. A failed bind disables inference. Keep the model, packed filters and activation scratch in RAM. Scratch space is reused, while each new input gets new features.
2. At each incoming timestamp, store a 128 × 128 luminance frame in a 12-frame ring. Request recognition on the first available frame at least 120 ms after the last request. At most one ticket is valid. A changed mode, point or manual reselection starts over. Reject duplicates, out-of-order timestamps, mismatched replies, overwritten history and results older than 80 ms.
3. On receipt, compare up to eight boxes against the original point or the predicted position at **source time**. Check scale, distance and score. Two consistent observations establish a track. A close contest on an existing track or missing match suppresses the marker. Reacquisition requires confirmation again.
4. After a lock, [estimate image motion](../payload/src/pro_af_shift.c) through each intervening frame, then update on every new frame. Compare up to five textured 8 × 8 patches by absolute pixel differences. Require two agreeing displacements, otherwise keep the prior position. Size stays fixed between detections. Discard the marker once its source is older than 180 ms. These rules cannot remove persistent false positives.
5. Example from blackswan at 40 ms per frame. The request at 0 returns at 80 and remains provisional. The 120 ms request returns at 200. Two motion updates bring its box forward to 200. At 240 and 280 its ages are 120 and 160 ms. The next result arrives at 320. The 80 ms budget includes delivery to a usable frame. A nominal 79 ms inference can miss it if preparation or scheduling adds delay.

## Accuracy and compute

The larger references keep selected class filters and all four box distributions at each scale of [NanoDet-Plus-m](https://github.com/RangiLyu/nanodet). They share the original pretrained backbone. Removing unrelated classes changes which candidates survive. We use a 0.35 score floor, 0.45 overlap suppression and a maximum of eight boxes. The compact models use independently trained weights. Bird V3 uses threshold 24. Comparisons reflect different operating points.

| Reference on 2,510 VOC 2007 validation images | Matched boxes / labels | Unmatched predictions | Images triggered without a mapped target | Convolution MACs per image |
|---|---:|---:|---:|---:|
| Bird | 142 / 305 | 45 | 11 / 2,359 | 434,596,800 |
| Animal | 795 / 997 | 166 | 49 / 1,851 | 436,228,800 |
| Vehicle | 989 / 1,360 | 258 | 61 / 1,790 | 435,208,800 |

VOC covers only five Animal categories and four Vehicle categories here. Unlabeled subjects can count against the model. The original graph costs 450,712,800 convolution multiply-accumulates (MACs). Keeping Bird alone saves just 3.6%. At 80 ms it still requires 5.43 billion convolution MACs per second during inference, before other work. Each MAC is arithmetic work, distinct from a guest instruction or clock cycle.

On the [COCO development selection](BIRD_REFERENCE.md) the Bird reference matched 87 of 233 targets with 17 unmatched boxes. The original multiclass reference achieved 84 with 17 unmatched. V3 achieved 18 with 36 unmatched. Bird still matched just 5 of 86 targets under four samples on the normalized 96-unit scale. This argues for preserving spatial detail around the selected point and reducing backbone work.

| Bird replay on four DAVIS clips | Requests | Delivered | Correct marker | Other marker | No marker |
|---|---:|---:|---:|---:|---:|
| Host reference, 80 ms delay | 95 | 91 | 213 | 21 | 46 |
| Compact V3, 80 ms delay | 95 | 91 | 3 | 33 | 244 |
| Host reference, 120 ms delay | 95 | 0 | 0 | 0 | 280 |

The first labeled center seeds the tap in each clip. Further labels only score the output. The last request in each clip ends outside the recording. At 120 ms all 91 observable replies expired. A correct marker overlaps the object 1 mask rectangle with intersection over union at least 0.5, including translated markers. The reference matched 45/50 blackswan, 75/80 flamingo, 33/70 mallard-fly and 60/80 mallard-water. The frames are correlated and these clips have been used for development.

On 500 VOC test scenes without bird labels we held each image stationary, repeated the same predictions twice and placed the AF point at center. V3 triggered on 77 images and produced 73 markers. The Bird reference triggered on five and produced three. These are host controls for systematic errors. Real video with noise, blur, motion and changing backgrounds needs a separate test.

### ARMv7 compute budget

Use the [XP4 calculator, benchmark and camera timing protocol](AF_XP4_BUDGET.md) to size a new model before training.

For the 128 and 192 pixel detector trials, see [specialist distillation and tracking](AF_OPTIMIZATION.md). Those graphs run on the host. The measurements below use the separate compact GSCS models.

The packed kernel uses 22,496 more bytes in the worker context. At load time it expands signed filter pairs and interleaves four output filters. During a 1 × 1 convolution it packs each activation vector once per position and reuses it across filters. SMLAD accumulates two signed products into a 32-bit sum. The odd five-channel output head keeps its original implementation. The frame ring and tracking state occupy another 196,736 bytes. The compact model takes 14,960 bytes and activation scratch takes 27,648 bytes. Additional memory bandwidth and cache pressure are unmeasured.

All three ARM builds target Cortex-A7 at -O3 with NEON disabled. On 126 COCO128 images per mode the output head bytes and returned detections matched host C. Binding now takes 372,721 guest instructions, up from 372,593 with pointwise packing alone. The model stays resident across frames.

| Mean guest instructions per inference | Unpacked | Pointwise packing | Optimized | Saved vs pointwise packing |
|---|---:|---:|---:|---:|
| Bird V3 | 5,069,980 | 4,386,489 | 3,550,889 | 19.05% |
| Animal | 5,003,785 | 4,311,959 | 3,513,571 | 18.52% |
| Vehicle | 4,961,707 | 4,268,515 | 3,498,080 | 18.05% |

The optimized benchmark also packs eight of nine stem taps in the existing filter buffer, reuses depthwise boundary checks across channels, unrolls the pointwise loop and uses the high product word for eligible rectified outputs. The packed ARM context remains 22,516 bytes. The normal payload excludes these changes.

At the chosen cadence Bird averages about 29.6 million detector instructions per second of stream time. Fitting one invocation inside 80 ms requires about 44.4 million per second while active, before frame preparation, queueing and handoff. In the separate reference replay the ARM stream alone consumed 29,799,496 guest instructions across 280 frames, about 106,427 per frame. That figure excludes host recognition. The compact replay executed the full C worker and stream in the ARM runner at the default simulated delay. Both produced byte-identical display outputs to their respective host runs. The runner consumes preprocessed input. Instruction counts cannot determine physical throughput.

## Reproduce

Use Python 3.10+, Clang, NumPy, Pillow, ONNX and ONNX Runtime, the [reference and DAVIS inputs](BIRD_REFERENCE.md), [COCO layout](AF_FOLLOW.md) and local GSCS weights. The ARM checks also require the project cross toolchain and FujiMod AF runner. Run from the project root. The output directory for the three ONNX files must be fresh. The commands do not download any data.

```sh
python3 -m tools.af_specialize nanodet_plus_m_320.onnx references
python3 -m tools.eval_af_specialists --models references --voc2007 /data/trainval/VOCdevkit/VOC2007 \
  --voc-test /data/test/VOCdevkit/VOC2007 --coco /data/coco --coco128 /data/coco128
runner=/path/to/gfx100s_af_bench
for mode in bird animal vehicle; do
  python3 -m tools.bench_af_stream --runner "$runner" --mode "$mode" \
    --model "models/$mode.gscs" --coco128 /data/coco128
done
for model in references/bird.onnx models/bird.gscs; do
  python3 -m tools.run_af_stream --bird "$model" --runner "$runner" \
    --davis /data/DAVIS-2017-trainval-480p.zip --voc-test /data/test/VOCdevkit/VOC2007 \
    --trace "$(basename "$model").json"
done
python3 -m unittest discover -s tests -v
```

Omit the runner for host replay. Add `--delay 40` or `--delay 120` to test other delays. Only the 80 ms GSCS run executes recognition on ARM. Other ARM runs replay boxes from the host. Static controls always run on the host.

## Physical validation still needed

1. Record synchronized timestamps in a separate observation-only build on the original body. Measure a baseline with no detector first. Keep native target selection and drive in control. Compare AF-S, AF-C, bursts and sustained live view under the same lens, scene, light and frame rate.
2. Export one contiguous run per mode with a row per source frame. Use monotonic microseconds on one clock, with wraps extended before export. Include every frame, leave the four worker fields empty when no request was made and leave missing completion fields empty. Associate later events with the source row by ticket. The deadline ends at consumption, even if the worker finished earlier.

```csv
capture_us,tracker_done_us,dispatch_us,start_us,finish_us,consume_us
```

Run `python3 -m tools.af_timing capture.csv` for frame intervals, capture-to-tracker latency, dispatch preparation, queue wait, inference, delivery and total source age. It counts incompletes separately from late replies. The parser has synthetic tests only. It cannot collect a camera trace.

3. Compare p50, p95, p99, worst case, missing frames, native AF latency and shutter delay. Inspect task stack headroom, RAM ownership and thermal behavior. Do not infer spare CPU time from sensor readout alone.
4. Test independent scenes with small birds, no birds, crossing targets, occlusion, depth changes and defocus. Score identity switches, false markers, acquisition time and sharpness of the intended detail at exposure. Record native phase reliability, lens requests, readiness, position and focus confirmation alongside the frames. The current results do not justify automatic target handoff.

# GF50mmF3.5 motor AF replay

The first test of [the predictive motor controller](../payload/src/pro_af_motor.c) reduced lag during steady motion and overshot when the target reversed. The experiment runs offline. It does not install a hook or send commands to a camera.

## What the snapshot establishes

[The snapshot checker](../tools/gf50_replay.py) validates six local body RAM regions against the manifest, checking lengths, nonzero byte counts and consistent identity fields. It compares serial fields locally without printing them. This is a consistency check, with no independent authentication.

- The identity record is 128 bytes. The model code LR110A, class FSSNW010 and name GF50mmF3.5 R LM WR agree with the first optics region. The focus-by-wire region repeats the model code.
- The file named telemetry_86b is **96 bytes**. Its six nonzero bytes are at offsets 14, 34, 42, 43, 58 and 86. There is only one observation. The data do not establish which field, if any, is position, speed, readiness or focus error.
- Four further regions each contain 8,192 bytes. Together with identity and telemetry that makes 32,992 bytes. The recorded durations describe the reads. No paired motor requests and completion timestamps were found. These memory regions cannot establish a motor travel curve.

## What the emulator contributes

We used the [FujiMod](https://github.com/justjake/fujimod) lens emulator based on de4a35717. A local test generated a synthetic lens using the GF63 template with GF50 model identity, a synthetic serial and [published GF50 optics](https://www.fujifilm-x.com/global/products/lenses/gf50mmf35-r-lm-wr/specifications/) including 50 mm, f/3.5–32 and a 55 cm minimum focusing distance. Protocol behavior and timings come from the simulator. The trial assumes travel 0–4,000, initial position 2,000, step cap 160, deadband 4 and speeds 2, 8 and 40 simulated units/ms. None of these motor numbers is a measured GF50 parameter.

The emulator test reads position feedback, calls the C controller and applies each move or stop to the virtual lens. The simulated focus plane advances 40 units per observation, reverses at frame 16 and jumps to 1,200 at frame 32. Frame 33 interrupts a move after about 1 ms. The target is absent on frames 33–34. Frame 35 is provisional. All six runs stopped on loss, waited for confirmation and reached 1,200. The controller received ideal signed error in motor units. No image measurement entered the loop.

## Prediction and failure handling

A fresh [association](AF_FOLLOW.md) and signed error must agree on timestamp and target identity. Measured plane equals measured position plus calibrated error. Two consecutive changes in the same direction permit a projection using the change across both intervals. The forecast includes sample age plus the requested horizon. Limit the extra displacement to one step and clip at the ends of travel. New target, invalid timing or a reversal clears the velocity estimate or suppresses the forecast. The existing drive logic enforces busy feedback, travel limits, a deadband and confirmation before reversing.

Each run comprises 56 updates. Error is the absolute difference between measured position and the synthetic focus plane **before** issuing the next request. All results below are mean absolute errors in simulator units. Steady segments cover frames 3–15 and 19–31. Reversal covers frames 16–18. The overall column includes initial acquisition, jump, loss and recovery.

| Speed | Forecast | Steady motion | Reversal | All frames |
|---:|---:|---:|---:|---:|
| 2 | 0 ms | 40.0 | 53.3 | 148.1 |
| 2 | 40 ms | 3.4 | 93.3 | 123.3 |
| 8 | 0 ms | 40.0 | 53.3 | 115.2 |
| 8 | 40 ms | 1.8 | 66.7 | 91.7 |
| 40 | 0 ms | 40.0 | 53.3 | 109.9 |
| 40 | 40 ms | 1.8 | 66.7 | 86.5 |

The comparison favors prediction during a constant-speed approach by design. Use the reversal result to test any future predictor. These numbers cannot estimate sharpness or real tracking accuracy.

[The fixture](../tests/fixtures/af_motor.json) contains only synthetic measurements, observed actions and goals. Host and ARM replay matched all 336 decisions. A one-way replay checks the controller against recorded feedback. The separate local emulator test closes the loop by feeding new commands to its motor.

```sh
python3 -m tools.gf50_replay /path/to/silicon_dumps
python3 -m unittest discover -s tests -p 'test_af_motor.py' -v
python3 -m tools.bench_af_motor tests/fixtures/af_motor.json /path/to/gfx100s_af_bench
```

## Adaptive lead and overshoot experiment

The optional offline entry `gfx_af_motor_adaptive` keeps the same timing, identity and travel checks. It estimates speed from the latest two intervals. Both changes must exceed the deadband, fit within one move and agree in direction. Limit the requested horizon to the latest interval and multiply by the slower speed divided by the faster speed. During deceleration, scale again by the ratio of projected next speed to current speed, dropping prediction when the trend would reverse. Limit the total projection including observation age to one interval. A fresh measurement more than one deadband behind an outstanding busy move cancels it and clears history. Existing fixed-lead callers keep their original behavior.

The [closed-loop sweep](../tools/af_motor_sweep.py) uses a separate deterministic plant to isolate the controller. All 108 trials start at 2,000 and run 96 samples, 40 ms apart. The simulated lens moves at 2, 8 or 40 units/ms. A second profile at each speed ramps up and down over up to 8 ms per side, adds a direction-change delay equivalent to 8 units of travel and remains busy for 8 ms at the endpoint. Both assume instantaneous stops. The host feeds fresh position and signed error into C, advances the lens in 1 ms increments between samples and checks each request against travel, step and busy limits. The target is already associated except during scripted loss. The ARM runner independently replayed the resulting inputs and matched all **10,368 actions and goals**. The plant runs on the host.

| Synthetic trajectory | Zero lead | Fixed 40 ms | Adaptive up to 40 ms |
|---|---:|---:|---:|
| Constant approach then hold | 16.67 | 0.83 | 0.83 |
| Abrupt reversals every 24 frames | 42.64 | 13.23 | 12.00 |
| Sinusoidal motion | 36.71 | 10.76 | 11.29 |
| Two decelerating approaches | 21.22 | 9.19 | 9.46 |
| Depth jumps and three lost frames | 116.54 | 116.54 | 114.70 |
| Stationary with seeded ±8 measurement noise | 4.94 | 6.85 | 5.12 |

Each cell is mean absolute pre-command error in simulator units across six speed/profile combinations. Adaptive lead reduces average error on the abrupt trajectory, but the first three frames after each reversal still average **75.28** against **76.31** fixed and **53.48** with zero lead. Neither predictor can anticipate an arbitrary reversal. The adaptive policy also trails fixed lead during smooth motion and braking. On the stationary trial the adaptive run issued 32 moves against 41 fixed, still enough to warrant testing better noise rejection. Keep both policies for comparison.

```sh
python3 -m tools.af_motor_sweep --runner /path/to/gfx100s_af_bench > motor-sweep.json
```

Omit `--runner` to run the host checks alone. These simulated dynamics do not establish any GF50 velocity, backlash, stop delay, distance map or settling time. The sweep assumes zero measurement age. Delayed, correlated phase noise, real lens acknowledgements and the influence of temperature, orientation, aperture and focus distance require synchronized camera traces. Measure time to best optical focus and residual overshoot separately at each condition.

## Physical validation

The 80 ms timeout is evaluated on the next heartbeat. A physical system would also need an independent watchdog, explicit motor ownership, error acknowledgement and lens-swap handling. A control adapter must never use a predicted display rectangle as depth evidence.

For a useful next capture, record monotonic timestamps during native AF at several measured distances in both directions. Include source-frame ID, region and target ID, phase confidence and signed error, commanded position, measured position before and after travel, ready/busy and completion status, cancellation, exposure time and measured sharpness. Capture repeats, reversals and stationary holds. A synchronized trace can distinguish a command echo from measured position, separate travel from settling and quantify the effect of forecast horizons. Retain the native driver until those relationships are established.

### Summarizing native moves

[The lens trace reader](../tools/af_lens_trace.py) accepts a chronological CSV of isolated native moves. Run `python3 -m tools.af_lens_trace native.csv`. Use one row per request, one camera session per run and a local lens alias. Keep the original feedback samples for review. Required header follows.

```csv
run,request,frame,subject,lens,distance_mm,temperature_c,orientation,aperture,source_us,request_us,busy_us,ready_us,settled_us,start_pos,goal_pos,measured_pos,status
```

Use a common monotonic clock. For a complete move provide busy and ready transitions and independently measured final position. Leave optical settling blank if no sharpness trace establishes it. Record every cancelled or incomplete request with status `cancelled` or `incomplete` instead of silently dropping it. Such rows break direction history. The tool groups completed moves by conditions, increasing or decreasing commanded position, and reversal status. Positive signed endpoint error means the final position passed the goal in the commanded direction. Endpoint error cannot measure peak overshoot. Report full position time series separately. Neither the schema nor the synthetic tests establish the meaning of any live telemetry field.

## Learning from native movements

The [2.13 audit](AF_NATIVE_213.md) found native time projection and state-dependent offsets. Measure remaining timing error before proposing more lead. The [offline profiler](../tools/af_lens_profile.py) accepts synchronized native requests from any lens with the required evidence. It has no camera interface. The existing GF50 snapshot cannot supply those observations.

Start with the move CSV above and append `body_fw,lens_fw,motion_us,arrival_us`. Use a stable anonymous lens identifier in `lens`, a unique run ID per uninterrupted recording and known firmware versions. Process complete runs in chronological order, once per run. Do not mix captures with different AF modes or clock scales in one cache. Use separate caches for such experiments.

- Record the first independently observed movement as `motion_us`, first verified arrival at the requested position as `arrival_us` and optical stability as `settled_us`. Use the source and request clock for all three. A busy flag cannot establish the start of travel. Ready may precede or follow optical stability.
- Hold measured distance, temperature, orientation and aperture constant within a comparison. Match command magnitude, direction, lens and both firmware versions exactly. Use repeated short sequences in both directions including same-direction and reversing moves. The first move establishes history. Missing evidence, a missed endpoint or cancellation breaks direction continuity. Overlapping moves require separate analysis.
- The cache keeps the last 31 accepted samples per group. Medians cover onset delay, average travel speed in position units/ms, settling after arrival and total request-to-optical delay. Reversal delay is the difference in onset medians between matched reversing and steady groups with at least five samples each. A changed run with a reused ID is rejected. Exact replay adds no samples.
- After five preceding matches, add source age to the median request-to-optical delay to predict time from sampling to optical stability. Decline forecasts beyond the offline motor experiment's 80 ms limit. The report compares signed timing error with a fixed 40 ms reference on the same eligible requests. These are experimental thresholds. Neither estimate is added to native AF. Inspect skipped cases and coverage alongside errors. Assess focus accuracy independently.

```sh
python3 tools/af_lens_profile.py native.csv --cache profile.json > timing.json
```

Use a fresh cache for a new trial. [Synthetic tests](../tests/test_af_native_213.py) exercise a 4 ms reversal penalty, held-out timing changes and independent cold starts. These numbers are test inputs. No GF50 timing parameter has been inferred.

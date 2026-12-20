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

## Physical validation

The 80 ms timeout is evaluated on the next heartbeat. A physical system would also need an independent watchdog, explicit motor ownership, error acknowledgement and lens-swap handling. A control adapter must never use a predicted display rectangle as depth evidence.

For a useful next capture, record monotonic timestamps during native AF at several measured distances in both directions. Include source-frame ID, region and target ID, phase confidence and signed error, commanded position, measured position before and after travel, ready/busy and completion status, cancellation, exposure time and measured sharpness. Capture repeats, reversals and stationary holds. A synchronized trace can distinguish a command echo from measured position, separate travel from settling and quantify the effect of forecast horizons. Retain the native driver until those relationships are established.

# What the original GFX100S already predicts

**GFX100S 2.13 already projects a fitted trajectory forward and uses the result in a signed focus adjustment.** It also moves a tracker center from an image correlation peak. Adding a second full lead to an already projected value could overshoot. First measure the error remaining at optical settling.

The missing task name was a poor test of capability. XP4 labels task 82 as LENSDC, 84 as FOCUS, 98 as CHASE and 100 as PHASE_AF in the switch near `0x01067048`. The [newer bodies](AF_MEASUREMENTS.md) use a separate Direct AF dispatcher with five history slots and a path to lens task 115. We have no evidence that their five-slot interpolation is identical to either XP4 calculation, that XP4 applies two corrections to the same interval, or that the newer implementation would improve this camera.

## From observations to a focus adjustment

Addresses below refer to the flat 2.13 ARM image. Field names describe observed arithmetic. They do not assign physical units.

1. Two callers at `0x023e08b0` and `0x02401810` enter `0x02554210`, which calls `0x0256005c`. One branch calls `0x0255f580` at `0x02562984`. Sample count, state and thresholds matter. This is a conditional path.
2. The code subtracts a reference coordinate from samples with 20-byte stride. Calls at `0x0255fb3c` and `0x0255fba8` request two or three terms from `0x02559bb0`. The result includes double-precision coefficients, an integer intercept and a validity byte at +0x1e.
3. After the validity test at `0x0255f958`, let d be the context field +0xa9c minus a saved reference. The code changes the polynomial's origin. For `p(t) = at² + bt + c`, the new slope is `b + 2ad` and the intercept is `p(d)` with +0.5, truncation and signed 32-bit bounds. Moving the origin alone would not prove future projection.
4. The call at `0x0255fa28` goes through `0x0255f490` to `0x0255b798`. It passes +0xa9c as a reference. At `0x0255b90c` a negative difference from +0xa58 becomes zero. The branch at `0x0255bfe4–0x0255c02c` combines that interval with other terms and a lower bound. The selected polynomial path evaluates at this further horizon, calls a conversion routine at `0x0255bb48`, subtracts +0x44 and +0xa46 with signed 16-bit bounds, then stores the increment at +0xa48.
5. The code at `0x02562a2c` recombines those three fields. A weighted path blends the result with +0xa52 and writes +0xa8e at `0x02562acc`. The caller reads +0xa8e at `0x02401820`. Another branch reads it at `0x023e09c4`, calls `0x0133088c` and adjusts the returned value using +0xaa9. We did not observe the final actuator command.

### Timing experiment

The ARM runner recovered `(0, 2, 1000)` and `(1/16, 2, 1000)` from nine generated samples at coordinates 64 down to 0 in steps of eight, for both input modes. With the quadratic, d = 64 gives a slope of 10 and intercept of 1384. Holding these constant, changing only the second timestamp produces the following results. The conversion was identity, other delays were zero and the two subtractions were 1100 and 28.

| +0xa58 minus reference | Effective additional interval | +0xa48 |
|---:|---:|---:|
| −16 | 0 | 256 |
| 0 | 0 | 256 |
| 16 | 16 | 432 |
| 32 | 32 | 640 |

This is direct evidence of additional time-dependent lead in that branch. Inputs are synthetic ticks and output units. The values are not milliseconds, motor steps or accuracy gains.

### Direction and state

A history scan at `0x02560c58–0x02560ce8` compares recent records, counts eligible states from +0xa98 and writes the selected state through +0xa55 to +0xaa9. At `0x0255b36c`, state 0 with a negative input or state 1 with a positive input selects an extra term before a magnitude conversion. One path uses configuration key `0x720344` and a multiplier divided by 64.

With d = 96 and the second interval = 32, an artificial 1000-unit offset, gain 64/64 and identity magnitude conversion add one tick on the selected path. For input −28 the adjustment is 1226 in state 0 and 1208 in state 1. For +28 it is 1152 and 1170 respectively. The separate helper at `0x0132ecec` reads the same key. With 2000 as input it returns 2000 for equal binary states, 3000 for (1, 0) and 1000 for (0, 1).

This could account for a direction-dependent delay or coordinate offset. The state might refer to a reference convention. Calling it physical backlash or a specific lens calibration requires observations of real reversals. Record both the signed input and state.

## Tracker coordinates

The call at `0x02536f48` enters `0x02544358`. After crop, features and inverse transform, the code rotates a 32×32 response grid, finds its maximum, checks a threshold, refines the displacement and clamps the updated coordinates. Stores at `0x02544a38` and `0x02544a60` update a fixed-point center. The pointer loaded at `0x02536c20` is `0x02db62f8`. The separate callback at `0x02537198` reads this same center at offsets +0x4b8 and +0x4bc from `0x02db5e40` on the tested path. It rescales the coordinates and constructs bounds using half-width and half-height. A different branch for state 2 first imports workspace coordinates.

| Start | Injected bin | Score | End in 320×240 tracker coordinates |
|---|---|---:|---|
| (160, 120) | (0, 0) | 1000 | (162.5, 122.5) |
| (160, 120) | (+3, −2) | 1000 | (174.5, 114.5) |
| (160, 120) | (+3, −2) | 100 | (160, 120), invalid at threshold |
| (300, 220) | (+15, +15) | 1000 | (303, 223), clamped |

With scale 1 and a 32×20 test rectangle, the bounds callback returned (146, 112, 178, 132) for the zero-bin control and (158, 104, 190, 124) for the displaced peak. There was no second shift or size substitution on this path. The displaced peak moves the center by (+12, −8) relative to the zero-bin control. The control itself has a 2.5-unit offset in this artificial grid. Do not infer a camera bias. This demonstrates a spatial tracker update. It does not establish temporal compensation of a phase region or the additional conditional center shift and size replacement that disappeared from the newer tracking windows.

## Reproduction and limits

Run [the audit](../tools/af_native_213.py) with a local FujiMod research fixture. It checks the exact RAM image hash and 19 direct calls. The instruction interpretations above come from disassembly. Omitting the runner performs only the static checks.

```sh
python3 tools/af_native_213.py \
  "$FUJIMOD/research/gfx100s-af/.build/gfx100s-2.13-ram.bin" \
  --runner "$FUJIMOD/target/release/examples/gfx100s_af_bench" > native-213.json
```

The runner makes temporary changes in emulator memory only. It provides synthetic configuration, timer and event stubs and identity conversions, enters the valid-fit block with prepared registers, and bypasses the tracker's input transform to supply controlled peaks. It executes the original arithmetic at each stage separately. The script checks four fits, sixteen timing cases, four sign/state cases, four state conversions and four tracking cases with corresponding bounds. No firmware data is redistributed. No live scheduling, sensor cadence, AF mode coverage, camera latency or sharpness was measured.

## What to measure next

On an observation-only build, link each source frame and AF region to the original reference, +0xa9c, +0xa58, fit validity, selected branch, actual horizon, +0xaa9, +0xa46, +0xa48, +0xa8e, request and independently measured motion and optical settling. Compare AF-S and AF-C for stationary, approaching, receding and reversing targets. Resolve clock wrap and units before comparing intervals. Keep the native driver in control.

Measure the remaining signed focus error at settling against a synchronized reference. Compare unmodified native behavior with a residual correction in offline replay only. For lateral motion, separately record tracker, display and phase-region bounds in a common coordinate system. Follow the [lens profiling protocol](GF50_MOTOR.md#learning-from-native-movements). Unknown lenses and missing observations retain native behavior.

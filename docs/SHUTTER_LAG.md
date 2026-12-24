# GFX100S 2.13 shutter release

The `shutter_lag` feature reduces CPU work during recording setup. Its four
hooks are active in the full, stills and cinema profiles. Minimal omits them.
Physical button-to-exposure latency still needs a camera measurement.

## Follow one single shot

1. The UI hook at `0x020ACB0C` forwards the half-press (S1) and full press
   (S2) to stock. The patch never chooses
   a shutter mode or takes ownership of GPIO 44.
2. `Reccf_SvRecSingle` posts message `0x1158` at `0x022BAB60`. The recording
   task dispatches it at `0x022C0784` through `0x022D5394` and `0x022D4BA8`.
   The recording planner is shared, so other callers may also use these hooks.
3. At `0x022D4EA4`, three word comparisons replace 67 bit comparisons.
   The last word is masked to three bits. A change in recording flags
   can trigger the planner at `0x022D3FF4`.
4. The planner checks primary ownership at `0x022D417C` and merges optional
   dependencies at `0x022D4214` and `0x022D46B8`. The [index generator](../packer/shutter_index.py)
   reads five primary and 36 optional groups from the verified stock image.
   The [payload](../payload/src/pro_shutter_release.c) looks up matching rule
   positions in original order, including duplicates. The stock condition
   evaluator, append routine, readiness checks and commit still run.

The earlier 5 ms waits at `0x024DBE34`, `0x024DC720` and `0x022087DC`
were traced to service and RAW averaging paths. Their use on a normal
single shot was unconfirmed. They and the related GPIO-off site at
`0x02208A44` retain their original instructions. No mod-owned rail can
stay powered after release. Two
unused pass-through entries preserve the dispatch table layout. Rail
cooldown, parallel lens and IBIS preparation, and sensor write filtering
remain offline models in `pro_shutter_lag_accel.c`.

## Replay both slots

Use a local original 2.13 DAT and its zero-based unpacked RAM image.
The replay requires a host C compiler and Unicorn 2. Supply `--include`
and `--lib` to the replay command for a non-system installation.

```sh
python3 patch.py --input "$DAT" --profile full --feature-tests --keep-build --output build/shutter-test
python3 patch.py --input "$DAT" --features core,menus,turbo,touch_exif,af_capture,hwlut,stills,cinema,audio_tc,sleep_rail,comms_diag --feature-tests --keep-build --output build/shutter-control
PYTHONPATH=. python3 tests/trace_shutter.py "$RAM" build/shutter-test
PYTHONPATH=. python3 tests/trace_shutter.py "$RAM" build/shutter-control
```

The control omits only the four planner hooks. Both builds retain the UI
observer and two timing probes supplied by `--feature-tests` with the
legacy `sleep_rail` group. Normal builds omit these measurements.

The [ARM replay](../tests/trace_shutter.c) runs the packaged UI and recording
paths with simulated input, clock and device responses. It separately runs
the stock and patched planners on 4,069 inputs per slot and compares the
job and scratch buffers byte for byte. Counts cover emulated planner
instructions only. They do not predict a percentage or millisecond
improvement in shutter lag.

## Measure on camera

Use matched boot pairs for changes to the call sites. In single drive,
check S1 and release in MS, EFCS and ES.
Verify one valid frame per full press. For diagnostic builds,
`shutter_trace` in `manifest.json` points to the `SHR1` record in RAM.
It gives UI full-press, request, dispatch entry and dispatch duration
in microseconds. Compare
only samples with one event at each point. The merge count can remain
zero when the job flags are unchanged.

For physical lag, synchronize an optical timer in the scene to the full
press. Use the same sensor row to control for rolling readout. Compare
the patched build, its control and stock with USB disconnected. Keep
lens, light, exposure and stabilization fixed. Report medians, p95,
timing resolution and failures separately for immediate and prefocused
shots. Dispatch return and card activity do not mark exposure start.

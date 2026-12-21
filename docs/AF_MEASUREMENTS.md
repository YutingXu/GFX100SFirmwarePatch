# Direct AF, rectangle handling and phase evidence

**Direct AF has a concrete link to lens control.** The two AF updates also changed a rectangle calculation in the tracking code. These are separate observations. A useful XP4 experiment is to track how often a target rectangle gets shifted between sensor sampling and lens measurement, then compare lens position at the time of exposure with the position requested.

The [original GFX100S 2.13 audit](AF_NATIVE_213.md) confirms native time projection, state-dependent adjustments and tracker movement in isolated ARM tests. Measure residual error before adding lead.

## What Direct AF does

This extends the [initial label inventory](GFX_AF_PORT.md) and [release comparison](AF_RELEASE_DELTAS.md). We inspected the first two decoded AArch64 applications in each of the same six releases. Static control flow on one path supports the following interpretation.

1. The first application's task-name switch maps 138 to `TSK_DIRECT_AF` and 115 to `TSK_LENSDC`. The second application builds a registration record with 138, the string `directaf` and an entry address. The entry receives messages under 138 and distinguishes four event codes. This links the name to an implementation across applications.
2. One event path indexes five 44-byte slots using a running count modulo five. Each stores a 32-bit clock-like value and 40 bytes copied from the event payload. A lookup walks backward through that history. Other branches handle a callback and state changes. The number of slots tells us nothing about the frame rate.
3. One path limits a signed difference using an interval and a per-record factor. A helper can interpolate signed 16-bit values over an interval, using a denominator of at least one. Another branch takes an endpoint. Its unsigned duration helper returns zero above 86,399,999, consistent with a millisecond timebase. Neither clock units nor real dispatch cadence have been measured.
4. The result crosses back into the first application. The callee subtracts a value returned by another routine, narrows the difference to a signed halfword, and includes it in a 48-byte payload. Two calls to the same message routine address task 115. This supports a role in scheduling lens movement. It does **not** establish physical motor units, whether the reference value is measured or commanded, which AF modes use the path, or any inference capability. The internal messages are not a lens wire protocol.

The [read-only audit](../tools/af_task_audit.py) resolves the task-name switch, registration, calls, duration constant, message IDs and payload size. It uses the application headers to resolve calls between components. The history and arithmetic interpretations come from inspecting the instructions at those anchors. The offsets below are file offsets within each component. No firmware ran during this comparison.

| Body | Release | Entry in second | Lens path in first | Events | Tracking window words | 32-bit conditional selects |
|---|---|---|---|---|---:|---:|
| GFX100S II | 1.01 | 0x7fa4ec | 0x4a2130 | 6175–6178 | 1,849 | 12 |
| GFX100S II | 1.10 | 0x7fb044 | 0x4a2138 | 6175–6178 | 1,821 | 3 |
| GFX100S II | 1.22 | 0x83e63c | 0x4a6edc | 6175–6178 | 1,821 | 3 |
| GFX100 II | 2.21 | 0x7ee560 | 0x4a2e18 | 6176–6179 | 1,849 | 12 |
| GFX100 II | 2.30 | 0x7f2a14 | 0x4a5e0c | 6176–6179 | 1,821 | 3 |
| GFX100 II | 2.51 | 0x83931c | 0x4afcb8 | 6189–6192 | 1,821 | 3 |

We compared 74 words at the interpolation helper and 277 words at the dispatcher. The audit masks direct call displacements, page addresses and selected immediates immediately following a page address. The helper signature matches all six times. The dispatcher matches across 1.01 → 1.10. Across 2.21 → 2.30 only two store offsets differ after masking. The signatures ignore callee changes, and global data or callers can change behavior. There is little evidence for a rewritten Direct AF loop as the common reason for these updates.

## The common tracking change

The tracking window runs from the code reference to `CHASE_POSITION_X(` up to the reference to `CHASE_INIT_TRACKER_StartTime:` in the second component. This fixed definition can span multiple routines. It measures code layout, never runtime cost.

In both earlier releases a conditional path adds X and Y offsets to the rectangle center, clamps the coordinates and recomputes the origin using half of a replacement width and height. Its four loads at structure offsets 1320, 1324, 1328 and 1332 and this sequence of clamps disappear from that window at both updates. They remain absent there in the later releases. This goes beyond the missing diagnostic text. Other coordinate corrections remain. The calculation may have moved, and no evidence ties it to a particular performance gain.

**Experiment on XP4.** Compare unshifted, once-shifted and deliberately twice-shifted coordinates in offline replay during pans, reversals, occlusion and crossings. Associate each rectangle with its source frame and record its coordinate space, crop, stabilization transform and timestamp. Score identity switches and center error at measurement time separately from display error. Keep display motion from being applied a second time to a phase region. Use the camera's native driver throughout physical measurements.

## Phase observations on the original GFX100S

[The hook list](../features.py) installs the [phase curve guard](../payload/src/pro_pdaf_safety.c) at 0x0254650C. The guard checks memory spans, alignment and count up to 729 and records rejections. Those counters give no focus confidence. The [candidate math routines](../payload/src/pro_stock_3a_pdaf_neon.c) include a first-minimum search, an average of up to eight preselected rows with a 102-word stride and an AF-C fit over up to 20 samples. Their presence in source does not install these replacements. The guard's maximum count and the candidate averaging layout are different contracts.

[The curve tool](../tools/af_curve_quality.py) examines groups of 1–8 preselected unsigned cost rows, each with 5–102 bins. It averages with integer truncation and reports the first minimum. It also reports edge and tie flags, local second difference, margin to the best bin outside the minimum's immediate neighborhood, and how many rows have a unique minimum within one bin. These are raw diagnostics. Converting a bin into signed defocus still requires mode-specific calibration.

The host tests compare the tool with the two existing C curve helpers across 80 generated groups. A synthetic pair of parabolas centered on bins 2 and 6 averages to a minimum at 4. Its second difference (2) and distant margin (4) equal those of clean rows centered on 4. **Neither input agrees with bin 4.** Log the individual regions even when the average looks decisive. This example does not supply a calibrated confidence threshold.

### Evidence for the next run

- Record monotonic timestamps and IDs for source frame, target, region, request and lens. Include raw mode, lag count, selected rows, guard outcome, native phase result, contrast result and the final native AF choice. Never assume a guard rejection is a low-confidence optical reading.
- Repeat static and moving targets under reduced light, low contrast, repeating patterns, mixed depths and deliberate occlusion. Measure sign errors on known near/far moves, wrong-subject transitions, phase-to-contrast handoff and time to sharp focus. Report missing or rejected observations separately.
- Join [timing measurements](../tools/af_timing.py) to [GF50 traces](GF50_MOTOR.md) by source and target ID. Separate request, feedback, busy/ready, optical settling and exposure. The current snapshot supplies no synchronized phase-to-drive examples. Keep predictions offline until the sign, scale, source age and actual optical error are validated.

## Reproduce

Use the first two already decoded components from each version listed above. The layout checks target this release family. A mismatch means the audit cannot establish the same relationships. No package reader, firmware, camera connection or model weights are required for the synthetic tests.

```sh
python3 -m tools.af_task_audit /data/101.DAT-0.part /data/101.DAT-1.part
python3 -m tools.af_curve_quality
python3 -m unittest discover -s tests -p 'test_af_measurements.py' -v
```

For measured rows pass a JSON file to the curve tool with one key per observation, for example `{"frame15-region3":[[8,4,1,4,8],[9,5,2,5,9]]}`. Use only prevalidated cost rows in a common lag coordinate system. The optional C parity test uses Clang.

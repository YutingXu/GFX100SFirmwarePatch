# AF changes on the same camera hardware

**The updates did not introduce the Direct AF task.** We compared the two AF releases with their immediate predecessors and a later release per body. Both pairs dropped an identical group of tracker diagnostics. This is evidence about the tracking subsystem worth investigating. It does not establish a new tracking equation or identify a specific change in lens control.

The [follow-up audit](AF_MEASUREMENTS.md) found a shared change to executable rectangle handling and traced a Direct AF message path to the lens task. See [the motion replay](AF_IDENTITY.md) for a separate test of coordinate correction.

## Package evidence

The [GFX100S II release history](https://www.fujifilm-x.com/global/support/download/firmware/cameras/gfx100s-ii/) lists a single AF revision for 1.10. The [GFX100 II history](https://www.fujifilm-x.com/global/support/download/firmware/cameras/gfx100-ii/) also lists movie features, timecode changes and a manual-focus fix in 2.30. Compare changes shared by both bodies first. The two releases could still share unrelated build changes.

| Body and release | Package bytes | Observed package SHA-256 |
|---|---:|---|
| GFX100S II 1.01 | 103,860,228 | `fab63f0ad61e8aa8d327ce1f153ea03fd97a52779635ed02067349b0afc705b1` |
| GFX100S II 1.10 | 103,860,228 | `f5ad20fbd8d39c3599605f6d7297559764c35ce3fa6f64ad1e3cc29e68f16b3e` |
| GFX100 II 2.21 | 131,267,304 | `e20c9735357a3378c4064a1ddf5cc05ecad83f87d1683bae9dfb1440d0aa5890` |
| GFX100 II 2.30 | 131,273,798 | `e945cd3dd9afe38d4175a256990c87d5dcb45dd3681498b46bbbb500f5f07421` |

Historical links came from the TousLesDrivers archive. All downloads came directly from Fujifilm. Version fields matched the requested releases. Hashes above identify the observations without independent authentication. See the [inventory](GFX_AF_PORT.md) for 1.22, 2.51 and scanner limitations. All six samples yielded four components. FujiMod's outer parser does not accept the GFX100 II type 7 wrapper, so comparison uses the component scanner and the raw version fields.

| Comparison | Change in decoded bytes by component, in scan order |
|---|---|
| 1.01 → 1.10 | 0, +4,096, 0, 0 |
| 2.21 → 2.30 | +65,536, +28,672, +24,576, +18,088 |

Only the fourth component on the S II was byte-identical across its pair. In that package pair one continuous 73,761,661-byte region also stayed identical at the same file positions. Equal lengths alone establish very little. Compression and shifted data make a count of unequal bytes a poor estimator of changed logic.

### What changed together

- Across all six releases, 17 selected AF, AI, subject, face, tracking and lens task names in the first component stayed the same. They include `TSK_DIRECT_AF`, `TSK_PHASE_AF`, `TSK_CHASE`, `TSK_SUBJHIST` and `TSK_AIPROC`. The task could have changed internally. The initial string comparison could not establish its function.
- In the second component the diagnostic region from the first `AiOutDebug` through `directaf` inclusive spans 1,343 bytes. It is byte-identical across all six files. That comparison covers diagnostic text, not detector weights or executable behavior.
- A different region between the start of `CHASE_POSITION_X(` and the start of `CHASE_INIT_TRACKER_StartTime:` was identical between the two earlier releases at 337 bytes. Both updates keep exactly the first 177 bytes, removing the same 160 bytes containing `chaseSetChaseInfoPrm`, `ChaseDate`, `ShiftData` and two pairs of center-coordinate labels. The following 9,695 bytes match within each pair. The 177-byte version persists in both later releases.
- Removing a log statement could produce this evidence even if its calculation survived unchanged. The finding motivates a test of the time between a target measurement and the displayed position. It does not prove that Fujifilm uses the method tested here.

## XP4 compute experiment

The [previous reference](BIRD_REFERENCE.md) scheduled inference without latency. We replayed the same 280 frames at simulated 40 ms intervals, using the first labeled center for selection. At each scheduled arrival we associate by **capture time**. The marker expires 180 ms after the source observation, even when the result arrives late. A missing lock clears it. The simulator evaluates cached detections and does not time the detector.

The motion variant buffers 128 × 128 luma frames and compares up to five patches inside the box between consecutive frames. It applies a translation if at least two estimates agree, otherwise retaining the prior position. It replays buffered frames after a late arrival. Both variants keep box size fixed. No estimate is passed to a motor.

| Interval | Delay | Requests | Frames displaying a marker | Fixed matches | Motion matches |
|---:|---:|---:|---:|---:|---:|
| 40 ms | 0 ms | 280 | 247 | 244 | 244 |
| 80 ms | 40 ms | 140 | 237 | 223 | 223 |
| 80 ms | 80 ms | 140 | 234 | 210 | 213 |
| 120 ms | 80 ms | 95 | 234 | 208 | 213 |
| 160 ms | 0 ms | 71 | 222 | 206 | 208 |
| 160 ms | 40 ms | 71 | 220 | 198 | 202 |
| 160 ms | 80 ms | 71 | 164 | 144 | 148 |
| 160 ms | 160 ms | 71 | 54 | 45 | 47 |

Matches require IoU ≥ 0.5 against the labeled bird and count displayed markers, including estimates between observations. These are four correlated clips, with no optical focus information. Late requests can finish after clip end. At 160/80 ms only 69 of 71 requests return in time. Of the 164 displayed markers, 16 still miss after translation. Increasing the delay induces gaps because the old observation expires before a new one arrives. A 120 ms interval with an 80 ms delay keeps the oldest displayed observation at 160 ms on this 40 ms grid when no detections are lost.

**Use 120 ms between detections and 80 ms completion as a first profiling target.** This combination matched the 80/80 ms motion result using 95 instead of 140 requests. It is a workload target for this replay. A different sensor cadence, deadline, or tolerance for stale targets changes the choice.

### What fits in the budget

The translation kernel matched the host on all 219 calls in the 160/80 ms replay. A Cortex-A7 ARM build with integer DSP instructions, unaligned normal RAM access enabled and NEON disabled took 4,775,123 guest instructions including batch overhead, about 21,804 per attempted shift. This excludes luma preparation and frame transfer. It was built separately from the camera payload.

We also counted the reference model's 399,955,200 pointwise multiply-accumulates and exercised the current XP4 SMLAD dot product at all seven input depths. For each depth we checked 128 synthetic dot products against a signed 32-bit reference and weighted the instruction count by spatial size and filter count. Padded output rows are charged to the wider variant.

| Layout for a 320 × 320 input | Estimated guest instructions for 1 × 1 dot products |
|---|---:|
| Existing INT8 layout | 990,165,988 |
| Zero-pad rows to four bytes | 864,143,588 |
| Pre-expand signed operands to 16 bits and interleave four filters | 752,662,488 |

At depth 58 the original two-filter loop cannot align both rows at once. Padding to 60 restores the DSP path. Pre-expansion trades RAM and bandwidth for fewer sign-extension instructions. The test excludes activation expansion, packing, cache misses, other layers, output scaling, detection decoding and task contention. Instruction counts cannot establish wall time. The 320 reference remains an offline accuracy target. The small V3 specialist averaged 6.23 million guest instructions for a complete inference, but missed most birds.

At 80 ms, even the pre-expanded estimate needs about 9.4 billion guest instructions per second **during inference** for the pointwise portion alone. Measure sustainable throughput in the available XP4 task window before choosing a network. Prioritize reducing operations, including repeated high-resolution pointwise layers. Keep independent subject heads. Extra memory can hold packed weights and recent frames but available RAM, bandwidth and scheduling slack have not been measured on hardware.

### Reproduce

Use the [same reference file and DAVIS archive](BIRD_REFERENCE.md). The second command additionally needs ONNX, the project ARM toolchain and FujiMod's AF runner. Interval/delay keys in the JSON use frame units.

```sh
python3 -m tools.af_cadence --reference nanodet_plus_m_320.onnx --davis DAVIS-2017-trainval-480p.zip
python3 -m tools.bench_af_pointwise --model nanodet_plus_m_320.onnx --runner /path/to/gfx100s_af_bench
```

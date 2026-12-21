# XP4 compute budget for autofocus

**Start with a 3 million MAC target for a new depthwise specialist, or 6 million for a dense motion detector.** Treat 18 million ARM instructions per request as the first screening limit. These are rounded design targets for the example below. We still need timing from the GFX100S. No inference or lens control is enabled by this experiment.

Run the [calculator](../tools/af_budget.py) from the repository root with Python 3.10 or newer. The default calculation uses the [saved counts](af-budget/kernels.json) and the standard library.

```sh
python3 -m tools.af_budget
python3 -m tools.af_budget --mhz 800 --ipc 0.75 --share 0.25 --reserve 20
python3 -m tools.af_budget --deadline 40 --period 40 --reserve 10 --json
```

## What fits in a request?

The [AF replay](AF_SYSTEM.md#armv7-compute-budget) allows 80 ms from request to the first frame where the result can be used. Requests are at least 120 ms apart. It permits one outstanding request. Those are replay settings. The 40 ms frame interval is also an example.

For planning, allow 20 ms total for preparation, queueing, tracking, decoding outside the kernel and handoff. This leaves **60 ms of wall time**. Assume one worker on one 800 MHz core, scheduled for half the window, sustaining 0.75 guest instructions per scheduled cycle. That gives 30 ms of scheduled time and 300 million instructions per second (MIPS) averaged over the window. **Clock, share, throughput and reserve are assumptions.** We have no measurement of spare XP4 cycles under live view. Change them together when comparing modes.

| One request | Logical M MACs | M instructions | Compute ms | Delivery ms | Required MIPS in 60 ms |
|---|---:|---:|---:|---:|---:|
| GSCS 96, one specialist | 0.747 | 4.216 | 14.05 | 34.05 | 70.3 |
| GSC1 96, six classes | 2.443 | 12.037 | 40.12 | 60.12 | 200.6 |
| Motion 256 × 144, width 8 | 5.732 | 16.022 | 53.41 | 73.41 | 267.0 |
| Eye 80 × 80, one crop | 9.888 | 18.773 | 62.58 | 82.58 | 312.9 |
| Motion 256 × 144, width 16 | 20.754 | 45.974 | 153.25 | 173.25 | 766.2 |
| GSCS + one eye | 10.635 | 22.989 | 76.63 | 96.63 | 383.2 |
| Motion 8 + one eye | 15.620 | 34.796 | 115.99 | 135.99 | 579.9 |
| Motion 16 + one eye | 30.642 | 64.748 | 215.83 | 235.83 | 1,079.1 |

Only instruction counts come from ARM execution. MAC counts come from tensor shapes. Times are projections. Combined rows add independent invocations and apply one shared reserve. Eye means a separate bird or animal eye network on an existing crop. It cannot acquire a subject by itself. The motion experiment needs current and previous image data. Input conversion and crop extraction are outside both kernels.

At 300 MIPS the width 8 detector has only 6.59 ms of spare wall time. At full share the width 8 plus eye path projects to 77.99 ms delivered, leaving just 2.01 ms. To keep results fresh, first try acquisition on one request and refinement on a later tracked crop. Recheck age, identity and motion on every handoff. A longer request period reduces average load but cannot rescue a stale result.

## Why the MAC ceiling varies

The project targets A32 Cortex-A7, VFPv4-D16 and integer DSP instructions. The [payload audit](../packer/build_payload.py) excludes NEON and high D registers. [Arm's ACLE specification](https://arm-software.github.io/acle/main/acle.html) defines `__smlad` as two signed 16-bit products added into one 32-bit accumulator. We count one product accumulated as one MAC. Signed INT8 values must be unpacked or pre-expanded to use the two lanes. One SMLAD **instruction** accounts for two MACs. Its issue rate in **cycles** is an independent assumption.

At an illustrative one SMLAD per cycle, a core doing only those instructions at 800 MHz would execute 1.6 billion MACs/s, or 128 million in an uninterrupted 80 ms. The example's 30 ms of scheduled time reduces that arithmetic-only figure to 48 million. This ideal discards loads, packing, addressing, saturation, loop control, stalls and every other instruction. It is a separate thought experiment from the 0.75 IPC mixed workload.

| Kernel | Scalar M instructions | Selected M instructions | SMLAD share of instructions | Logical MACs per instruction | Scalar / selected |
|---|---:|---:|---:|---:|---:|
| GSCS packed | 6.407 | 4.216 | 7.4% | 0.177 | 1.52× |
| GSC1 DSP | 17.813 | 12.037 | 7.9% | 0.203 | 1.48× |
| Motion 8 packed | 24.378 | 16.022 | 18.2% | 0.358 | 1.52× |
| Eye packed | 36.597 | 18.773 | 26.4% | 0.527 | 1.95× |
| Motion 16 packed | 80.888 | 45.974 | 22.8% | 0.451 | 1.76× |

These are instruction ratios. A speedup in milliseconds needs hardware timing. The selected paths also differ in layout, so the ratios include the packing strategy. Padding is charged in instructions and excluded from useful MACs. For example, the motion head computes eight channels and uses five. Depthwise and dense convolutions have very different costs per MAC.

**Projected ceilings in millions of useful MACs** if a new workload keeps each kernel's instruction mix, with the other assumptions held fixed.

| Scheduled share | M instructions | GSCS | GSC1 | Motion 8 | Eye | Motion 16 |
|---|---:|---:|---:|---:|---:|---:|
| 25% | 9 | 1.59 | 1.83 | 3.22 | 4.74 | 4.06 |
| 50% | 18 | 3.19 | 3.65 | 6.44 | 9.48 | 8.13 |
| 75% | 27 | 4.78 | 5.48 | 9.66 | 14.22 | 12.19 |
| 100% | 36 | 6.38 | 7.31 | 12.88 | 18.96 | 16.25 |

For a serial worker the calculator uses the following equations. Rates are in millions per second, times in ms and counts in individual instructions.

```text
window          = min(deadline, period) - reserve
scheduled cycles = MHz × 1000 × window × share
instruction cap = floor(scheduled cycles × IPC)
SMLAD cap       = floor(scheduled cycles × assumed SMLAD issue rate)
work factor     = min(instruction cap / instructions, SMLAD cap / SMLAD count)
useful MAC cap  = floor(work factor × logical MACs)
whole calls     = floor(work factor)
```

For elapsed time use the slower of the instruction and SMLAD constraints, then add the reserve once. At the default settings the mixed instruction limit binds for all five kernels. A stream also needs `instructions / period` on average. Motion 8 + eye requires 290 MIPS averaged over 120 ms and 580 MIPS during its 60 ms computation window. The first number alone would give the wrong decision. Frame phase can also consume the reserve. If the next display opportunity arrives at 120 ms, an 81 ms completion misses the deadline.

## What about the 128-pixel students?

We measured synthetic 1 × 1 dot products at all seven input depths of the [three separate NanoDet graphs](AF_OPTIMIZATION.md). For each graph we weighted those counts by the number of spatial positions and filters. Odd heads pad to two outputs in the paired implementation and four in the packed implementation. Extra lanes cost instructions. Only genuine outputs count toward logical MACs.

| Mode | Whole graph M MACs | 1 × 1 M MACs | Plain M instructions | Aligned M instructions | Packed M instructions | Packed ms at 300 MIPS |
|---|---:|---:|---:|---:|---:|---:|
| Bird | 69.54 | 61.41 | 152.89 | 132.73 | 115.84 | 386.1 |
| Animal | 69.80 | 61.68 | 153.46 | 133.30 | 116.32 | 387.7 |
| Vehicle | 69.63 | 61.51 | 153.03 | 132.87 | 115.84 | 386.1 |

These estimates cover **only the 1 × 1 dot products**. The packed trial starts with expanded operands. It excludes activation packing, other convolutions, quantization, preprocessing and postprocessing. It is specific to this kernel. Even this portion of Bird costs 6.44 times the example instruction budget. A second crop repeats the detector cost. For the next search, reduce high-resolution 1 × 1 work before adding a retry or a larger backbone.

## Reproduce the measurements

Use the repository's [Clang and LLVM toolchain](../packer/build_payload.py) with host Clang available. Install optional packages in a research environment. No firmware, photographs, trained parameters or hardware are needed.

```sh
python3 -m pip install unicorn==2.1.4 numpy
python3 -m tools.bench_af_budget > counts.json
python3 -m tools.af_budget --counts counts.json
python3 -m tools.bench_af_pointwise --student128 bird
python3 -m tools.bench_af_pointwise --student128 animal
python3 -m tools.bench_af_pointwise --student128 vehicle
python3 -m unittest discover -s tests -p 'test_af_budget.py'
```

With ONNX installed, replace `--student128 bird` with `--model path/to/student.onnx` to extract shapes from an export. Supply `--runner path/to/gfx100s_af_bench` to compare pointwise counts with the FujiMod runner. On the reference build all three synthetic presets matched their own ONNX shape runs using that runner.

The [benchmark](../tools/bench_af_budget.py) builds 12 variants and checks the disassembly. Unicorn counts A32 slots in visited basic blocks, including predicated slots, and tallies unconditional `smlad` sites by block visits. The saved report includes SHA-256 of the emulated code and read-only data. A separate Dynarmic replay of those same images agreed on all 12 instruction totals and output buffers. Emulation cannot model XP4 cache stalls, scheduling or clock changes.

- [GSC1 and GSCS](../payload/src/pro_subject_cnn.c) use synthetic signed filters and a 96 × 96 luma frame. We compare the raw head and returned detections with host C. Counts include downsampling, decode and suppression. Initialization, validation and persistent packing are excluded. Both use `-O3` for the comparison. The report also includes the size-optimized GSC1 build at 13.91 M instructions and the unpacked GSCS DSP build at 5.12 M.
- [Eye and motion](../tools/af_eye_kernel.c) compare the complete scalar and packed output buffers. The fixtures exercise data layout and arithmetic. They have no semantic accuracy. Only the synthetic parameter generator supplies weights here.
- The complete kernels use `-mno-unaligned-access` to avoid unaligned word stores in the emulator. The separate pointwise microbenchmark keeps its existing flags. Compiler versions, alignment, branch decisions and input values can change totals. The [earlier real-image GSCS means](AF_SYSTEM.md#armv7-compute-budget) around 3.5 M instructions are a separate workload. One synthetic input cannot characterize worst-case cost.

## Help measure the real budget

The most useful contribution is a matched native and **observation-only** run on the same body and scene. Keep native AF, shutter and lens decisions unchanged. This PR contains offline tools only for this benchmark. It supplies no camera timing hook. Separate idle live view, AF-S, AF-C, half-press, burst and playback transitions. Report body, firmware, lens, mode, build hash, compiler flags, timer units, scene motion and warm-up policy. Include clock evidence if available. Do not infer CPU speed from a peripheral timer.

Record each issued request in order using a single monotonic microsecond clock. Start and end bracket the same kernel as the reference count. Usable means the first frame that could consume its result. Leave missing trailing fields empty for dropped requests. This illustrative CSV contains one on-time, one late and one dropped ticket.

```csv
request_us,start_us,end_us,usable_us
0,100,70000,80000
120000,120500,180000,200001
240000,250000,,
```

```sh
python3 -m tools.af_budget --trace tickets.csv --deadline 80
```

Report ticket totals and on-time fraction alongside delivered-only p50, p95, p99 and maximum for queue, kernel, handoff and total age. Percentiles use nearest rank. Never add stage percentiles to estimate total age. Compare live-view gaps, native AF response, shutter lag and burst cadence against the control. Repeat cold and warm runs. If preemption is already included in elapsed kernel time, use that wall time directly. Applying a further share reduction would count preemption twice.

Please post aggregate results, the exact kernel variant and any reproducible code changes on the AF draft. Omit raw camera images, firmware, weights, private paths, device identifiers and personal metadata. Until those measurements exist, these budgets guide offline model selection only.

# GFX100 II and GFX100S II firmware comparison

**Port the tracking decisions to the GFX100S and retain its own focus measurement, calibration and lens driver.** Both newer bodies expose similar AF task names. Neither package established a compatible camera interface for commanding the motor. The [offline controller and replay](AF_FOLLOW.md) test this separation.

## What was inspected

| Official release | File | Bytes | Outer type | Decoded component sizes in scan order, bytes |
|---|---|---:|---:|---|
| [GFX100 II 2.51](https://www.fujifilm-x.com/global/support/download/firmware/cameras/gfx100-ii/) | GXUP0006.DAT | 163,184,655 | 7 | 28,693,740 / 22,593,536 / 15,425,536 / 7,802,464 |
| [GFX100S II 1.22](https://www.fujifilm-x.com/global/support/download/firmware/cameras/gfx100s-ii/) | GXUP0007.DAT | 103,860,300 | 6 | 28,698,352 / 22,609,920 / 15,196,160 / 7,798,848 |

SHA-256 of the official files in the same order

- `cae1d15051466b1fb1467e5910269a4056aba05ad7c0c3181668bc78530cbc59` matches the local FujiMod catalog.
- `b34993675968317ad2da9898e151ab3c1a04ff4a4b8fc769f1cb55107bf7f9a9` is the observed download digest. No independent catalog digest was available for this body.

The read-only inventory used FujiMod's firmware reader (local checkout based on de4a35717). Its outer header parser accepted type 6 and rejected type 7. Its independent component scanner found four compressed blocks in each package. This leaves other package regions unclassified. No corresponding pair of decoded blocks had identical file digests. In both packages only the first two blocks had recognized application headers, both 64-bit. The first pair used the same base with different entries. The second pair's bases differed by 4 KiB.

The original payload targets ARMv7-A Cortex-A7. FujiMod models X-Processor 5 as AArch64 Cortex-A53. The newer 64-bit applications cannot run as-is on the original CPU. Neither application was executed. The inventory cannot identify a reusable inference graph or establish that the other components contain no portable data.

## What the AF and lens labels tell us

We checked printable identifiers across all four decoded blocks per body and the original GFX100S 2.13 RAM image. The comparison covers different kinds of artifacts. Absence here means only that the literal was absent in the material checked.

- Both newer images contained the same 13 task labels matching focus, AF, lens, chase or face terms. Twelve also occurred on the original, including `TSK_CHASE`, `TSK_FOCUS`, `TSK_PHASE_AF` and both phase subtasks, `TSK_LENSCOM`, `TSK_LENSDATA` and `TSK_LENSDC`. Only the two newer sets included `TSK_DIRECT_AF`. Its name gives no evidence of its inputs, algorithm or timing.
- Both newer packages had labels for loss of a movie tracking target and for enabling and disabling lens operations. These support testing loss and cancellation explicitly. A movie UI event cannot establish how stills AF-C handles a loss.
- The GFX100 II sample alone among the two showed `UI_LENS_FOCUS_SERVO` and `UI_LENS_FOCUS_MANUAL`. Treat these as user interface differences. They tell us nothing about wire commands or which lenses implement each operation.
- The [GFX100 II release history](https://www.fujifilm-x.com/global/support/download/firmware/cameras/gfx100-ii/) describes AF changes at 2.30 and lens-dependent ring behavior at 2.20 for GF55mm and GF80mm F1.7 with corresponding lens updates. The [GFX100S II history](https://www.fujifilm-x.com/global/support/download/firmware/cameras/gfx100s-ii/) describes AF changes at 1.10. Those are historical release notes. A [subsequent comparison of both update pairs](AF_RELEASE_DELTAS.md) found an identical change in tracking diagnostics.

## Sensor evidence

Fujifilm describes a [GFX 102MP CMOS II with changes to the pixels and microlenses](https://www.fujifilm.com/dk/en/news/hq/11350) on the GFX100S II and a [GFX 102MP CMOS II HS with faster readout](https://www.fujifilm.com/se/en/news/hq/9891) on the GFX100 II. Treat the readout paths as distinct until measured.

The original [2.13 mode table](IMX461_SENSOR_MODES.md) contains 25 slots of 2,040 bytes, including 20 unique records. An exact whole-record search for every slot found zero matches in either set of four components. Neither set yielded a literal IMX followed by three digits. Different formatting alone could explain these observations. They cannot establish a die ID, different silicon, equivalent phase-pixel maps or a safe readout speed.

## What can transfer

The [GFX100 II](https://app.fujifilm-dsc.com/en-int/manual/gfx100ii/menu_shooting/af_mf_setting/) and [GFX100S II](https://app.fujifilm-dsc.com/en-int/manual/gfx100s-ii/menu_shooting/af_mf_setting/) AF controls motivate target selection near the user's AF point, manual reselection and a short wait for a lost subject. Our implementation uses independent thresholds and a constant-velocity forecast. None of the timing constants came from the donor software.

FujiMod's GFX100S profile routes a simulated GF63 through SPI0. The lens model also supports a different controller on newer platforms. This common emulator model makes a useful integration test but provides no physical command compatibility guarantee. Before any handoff, capture synchronized XP4 AF measurements, native lens requests, readiness, position and actual sharpness for each lens and firmware pair. Verify units, direction, cancellation, end stops and timeout handling on the original platform. Keep the stock path in control while comparing predictions.

## What does TSK_DIRECT_AF do?

A [subsequent implementation audit](AF_MEASUREMENTS.md) traced a timed interpolation path to the lens task. Which modes use it remains unresolved. The initial evidence below comes from labels alone. Both newer packages have a distinct task label alongside the phase AF labels. Both also contain a lower-case `directaf` string in a separate component, alongside `hist` and `gzei`. The corresponding three task names occur in the first component. That pattern is consistent with separate named services. Neither order nor proximity establishes scheduling, data flow, priority, a motor command, or a neural network. The similarly named direct focus icons already exist on the original camera.

The initial twelve-name comparison used a narrow AF and lens filter. A second pass compared complete printable identifiers, including AI and subject names. Both newer packages contain the following additional evidence absent from the original 2.13 RAM sample.

| Observation | Interpretation to test on XP4 |
|---|---|
| Separate `TSK_AIPROC`, `TSK_SUBJDC`, `TSK_SUBJSUB` and `TSK_SUBJHIST` labels alongside phase, focus and chase tasks | Separate recognition from focus measurement and lens control. The names alone do not establish the division of work. |
| AI debug labels for analysis, grouping, linking and detection output, with part, score, ID and rectangle fields | Associate parts with a subject and maintain identity across frames. |
| Chase diagnostics distinguish reselection, merging, part selection, success and waiting to switch targets | Prefer a stable subject when a competing box wins one frame. Test subject switches explicitly. |
| Before/after stabilization labels and dead zones for position and size | Measure box jitter separately from acquisition accuracy. A stable display rectangle can coexist with incorrect focus. |

These are diagnostic artifacts. We did not establish which task emits a particular diagnostic or compare executing instruction paths. In particular, assigning the AI diagnostics to `TSK_DIRECT_AF` would be speculative.

The [original GFX100S manual](https://app.fujifilm-dsc.com/en-int/manual/gfx100s/menu_shooting/af_mf_setting/) already describes speed sensitivity, switching and a wait for a lost face. Our XP4 work also identifies a correlation-filter tracker and phase-curve processing. The newer manuals extend selection and persistence to additional subject types. Both newer bodies received software-only AF revisions on unchanged hardware. That establishes an algorithmic contribution alongside sensor and processor changes. The magnitude of each contribution needs matched lens, scene, firmware, exposure and drive mode, with separate measurements of time to first correct box, time to sharp focus, switches and keeper rate. No published readout multiplier establishes an AF-loop multiplier.

The [Bird reference trial](BIRD_REFERENCE.md) isolates the effect of better detections on our own tracker. It makes no assumption about which model the newer cameras use.

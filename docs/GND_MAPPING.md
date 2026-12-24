# Live GND mapping diagnostics

Each of the five gradients on the earlier camera test build increased the
mapping failure and bypass counts by one. None processed any samples.
The three windows were clear during idle checks. Those checks could not
show ownership during compression.

## Edit before conversion on 2.13

`pro_multiframe.c` replaces the stock call at `0x02304658` inside the
ConvertToYC task. The stock caller has mapped the frame at `0x02304550`
and releases it at `0x0230471C`. The handle is at `[sp+0x64]`. The hook
checks the caller, frame layout, pool row, lease records and page table
words, edits the RAW, then tail-calls `0x0229C424`. With LIVE GND on,
every accepted photo is filtered. There is no reference shot.

Two saved pulse series show why checking the later page descriptors
alone cannot work. The display addresses below refer to the 2.13 image.

| Boundary | Lease owner | Descriptor PA | CPU allocation base | Width bytes × rows |
|---|---:|---:|---:|---:|
| Earlier correction | 10 | `0x89268F70` | `0x86000000` | 23,328 × 8,749 |
| Before conversion | 12 | `0x891995C0` | `0x86000000` | 23,328 × 8,749 |
| Input to compression | none | `0x89193980` | 0 | 23,616 × 8,754 |

The owner-12 capture has a 23,616-byte stride. The tag 1, class 1 pool
starts at PA `0x89000000` and contains 8,921 rows. Its active rectangle
starts 71 strides into the allocation, so the first CPU pixel is at
`0x861995C0`. Entry requires the measured 16-bit lossless job, sensor
row 1, geometry, flags, allocation, matching token, 13 matching lease
records and all 208 L1 entries.
Later stock code at `0x02297D4C` and `0x02296ABC` restores one top row,
four bottom rows and 144 pixels to the right. The hook preserves these
margins. The pre-compressor callback for job `0x7FB00000` only checks
the later descriptor and updates counters. It cannot apply a second
gradient or open any legacy windows.

The original mapper invokes cache synchronization at `0x012B9360`.
The processing path invalidates the aligned input rows, applies the
integer GND kernel to the first 11,664 Bayer values of each affected
row, then cleans the cache lines to the point of coherency and issues
a synchronization barrier before stock conversion. The measurement
below covers software behavior. Physical cache synchronization, capture
latency and JPEG appearance require separate on-camera validation.

The black level is the frame's own: four words at job `+0xED0`, read as stock
does at `0x02321EB0`. Stock's step 217 writes them before step 59 sends the
RAW (`tests/replay_frame_black.py`). Pixels and level are on the 16-bit scale
at every depth. Stock moves both down by two bits only while it packs a
14-bit file (`0x022983D0`, `0x02321EFC`), and it chooses 14 bits by itself in
brackets and CH. If one of the four values is outside 3900 to 4400, or the
frame has 12 bits, the photo stays ordinary.

### Camera check

1. Set RAW + JPEG and single shot. Select a LIVE GND strength in SHOOTING SETTING.
2. Take one photo. `g_pro_mf_trace` must show mode 3 and result 2 between
   equal, even sequence reads.
3. Set LIVE GND to OFF and take the same photo again. Compare.

`tests/trace_gnd_early.py` replays the saved camera state at owner 12 and
`tests/replay_multiframe.py` runs every mode with the stock pool and mapper.

## Compression and bit depth

The original trampoline passed the stock compression argument to the
processor as a bit-depth flag. This affects pixels after a successful
mapping. The five mapping failures above happened earlier in the path.

The corrected trampoline checks the compressor argument against the
compression selector at job offset `0xC87`. It reads the independent
depth byte at `0xE90` and passes 14-bit processing for values `0x15`
and `0x29`, or 16-bit processing otherwise. Stock receives its original
arguments. The [V2 job trace](LIVE_ND.md#pre-compression-observation)
records both selectors. A legacy trace alone leaves the depth unknown.

The lossless replay used all 103,367,232 samples from a 16-bit GFX100S
RAF, simulated exclusive mappings and a representative 16-bit selector.
The earlier HIL build differed from the 16-bit GND2 soft reference in
81,217,300 samples. Of those, 2,727,960 reached the old 16,383 ceiling
where the reference retained a higher value. Both corrected ARM slots
matched every sample. The comparison uses the processor's nominal
4,096-count black level. Camera mapping and capture still need validation.

Supply a local 11,808 × 8,754 lossless RAF and the two linked build
directories to repeat this comparison. The runner needs rawpy and NumPy.
It decodes a temporary plane and leaves the input file unchanged.

```sh
PYTHONPATH=. python3 tests/emulate_live_gnd.py --stock-ram "$RAM" --lossless-raf "$RAF" --reproduce-old-depth "$OLD"
PYTHONPATH=. python3 tests/emulate_live_gnd.py --stock-ram "$RAM" --lossless-raf "$RAF" "$NEW"
```

## Recording a legacy mapping attempt

Use the ELF and binary for the active slot. The address of
`g_pro_gnd_map_trace` varies by build and slot. Keep the original 96-byte
`g_pro_lnd_dgo_state` separate. The 172-byte [trace](../payload/src/pro_live_nd_dgo_hook.h)
holds 10 header words and 11 words for each of SRC, BUF0 and BUF1.

1. Save the slot, boot, current sequence and cumulative bypass, mapping
   failure and completed-frame counters before the exposure.
2. After the job completes, check that `busy` at state offset 12 is zero.
   Read the sequence, the 172-byte record, the sequence again and the busy
   flag. Accept only equal, nonzero, even sequence words from the same
   slot with both busy reads clear. A new mapping attempt normally advances
   the sequence by two. Multiple attempts can overwrite earlier ones.
3. Check the result and all three release statuses. Compare the counters
   and the actual RAW pixels with a matched control. The record covers the
   mapping stage. A descriptor rejected earlier may leave the previous
   record intact.

The matching FujiMod controller exposes the decoded record through
`hw_status` under `telemetry.gnd_map`. The trace records the buffer address
before the stock caller repurposes the descriptor. Window indices are
one-based. Zero means no occupied or mismatching word was recorded.
`UINT32_MAX` in the mismatch field means the table base changed. A zero
stock length means the stock mapper was never called for that window.
Interpret signed return codes with the stage. Never infer success from
a zero return field alone.

## Offline replay

Run from the repository root with Unicorn 2 and the local 2.13 RAM
image. Add `--include` and `--lib` for a nonstandard Unicorn installation.

```sh
PYTHONPATH=. python3 tests/emulate_live_gnd.py --stock-ram "$RAM" --baseline "$OLD"
PYTHONPATH=. python3 tests/emulate_live_gnd.py --stock-ram "$RAM" --trace-dir "$OUT" "$NEW"
```

The fixture runs the stock mapping wrapper and table constructor with
simulated lock and cache services, synthetic offsets and full-size RAW
buffers. In seven matched layouts per slot, the earlier build bypassed
all seven. The updated mapper used free prefixes of the existing windows
and produced the expected pixel values. With insufficient capacity it
left the RAW buffer untouched. Fault cases exercise late occupancy, wrong
table, stock errors, mismatch, lost ownership and failed release.
This establishes one reproducible failure mechanism. Determining which
stage failed on the body requires a new on-camera trace.

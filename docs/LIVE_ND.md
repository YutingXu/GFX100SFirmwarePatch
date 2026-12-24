# Live ND on GFX100S 2.13

> This page is about an older engine that keeps frames in memory. The menu does not use it. The LIVE ND row in the DRIVE menu takes a series and merges it from the card, see [Merging at the press](CAPTURE.md#merging-at-the-press).

The ARM payload can merge a verified sequence of 2, 4, 8, 16, 32 or 64
equally exposed RAW frames. The stock 2.13 image still lacks a verified
capture-task binding. The menu therefore never arms this engine. The emulator supplies the missing owner and job metadata.

## Check a saved Playback session

RAW TEST runs the production accumulator and resolver on nine private
integer samples at each of ND2 through ND64. It never opens a stored
RAF. Playback can extract the embedded JPEG and the RAW conversion
helpers can describe a cache, but neither supplies this test with an
ordered set of Bayer frames. The [receipt replay](../tests/replay_live_nd_receipts.py)
compares the eight RAW TEST detail rows against the actual packaged A/B
images. It checks the two previous card reads and active dispatch, the
Playback sequence change, the guard, and unchanged native ND and RAW job
records. It requires the matching 2.13 build directory with `_build`.

Collect a normal `hw_status` with `include_formats` before and after
running the whole RAW TEST group or ALL TESTS. Keep the controller replies
and verification files together. Run this command offline in the firmware
repository with `PRO` set to the directory containing `hw_mcp`.

```sh
PYTHONPATH=".:$PRO" python3 tests/replay_live_nd_receipts.py \
  --card "$CARD_DIR" --loader "$SESSION/$VERIFY-loader.json" \
  --before "$SESSION/$RUN-start-tests-reply.json" \
  --after "$SESSION/$RUN-final-reply.json"
```

Use `--include` and `--lib` for a local Unicorn build. Only pass
`--compare-previous` for an intentional comparison with a different
earlier pair. The report identifies both hashes. The [ARM control](../tests/arm_live_nd_receipts.c)
has no capture provider, RAW plane or scratch reservation. It checks that
the native menu leaves the option off and that each direct arming request
returns `no_producer`. A future producer binding requires a new positive
test with a completion receipt and saved output.

At 11,808 × 8,754 the input plane occupies 206,734,464 bytes. ND2 needs
a separate 206,734,464 bytes of exclusive scratch. ND4 through ND64 need
310,101,696 bytes. The owner 12 interval ends before
the compression descriptor is ready. It cannot serve as a persistent
RAW pin or as scratch for the next exposure.

## What stock code establishes

- The burst timer call at `0x022EE280` forwards the interval in `r6` and the
  callback at `0x022C6750`. The test stops at the timer API. It leaves
  the interval and callback unchanged.
- The selector at `0x0239BB00` returns a request ID and writes a separate
  flag. Its caller passes them to two consumers at `0x023D58A0` and
  `0x023D58B0`. With the external mode predicate set to false, the stock
  instructions and threshold table produce (21, 0), (1, 0) and (21, 1)
  for three synthetic inputs. The same request ID can have different
  flags. Neither value proves exposure membership.
- Dispatch case 22 at `0x02306F78` calls the compression task at
  `0x022F7A10`. At `0x022F7B08`, `r0` is the job, `r1` the stock lossy
  compression switch, `r2` the input descriptor at `job+0x38`, and `r3` a copy of
  the output descriptor. On return, stock copies those 48 output bytes
  over the input descriptor. This is the last verified point for matching
  an input address to a job.

### Separate compression and sample depth

The stock task reads one byte at `job+0xC87` and passes one in `r1` only
for value 2. The wrapper at `0x022984DC` forwards this argument. The
builder at `0x02297C48` uses it to choose lossless or lossy compression.
Pro budget overrides can change the final compression settings.

The builder reads a different byte at `job+0xE90` with `LDRB` at
`0x02297BA4`. Two independent stock metadata paths at `0x02322A5C` and
`0x023236E8` read the same byte and write the sample depth directly.
The mode writer at `0x021E6C40` packs mode into bits 0–1 and lossless
into bit 8 of the value intended for `0xFFFA2080`.

| Byte at job + 0xE90 | LSRAW mode at config + 2 | Sample bits | Stock lossy budget |
| --- | ---: | ---: | ---: |
| `0x15` or `0x29` | 1 | 14 | 2,688 |
| Any other value | 2 | 16 | 3,072 |

These are encoding formats. The table makes no claim about ADC precision.

## Pre-compression observation

The existing compressor trampoline takes a bounded metadata sample even
when every capture effect is off. No additional stock call is patched.
The recorder checks the return address `0x022F7B0C`, the relationship
between the job and descriptor pointers, the dimensions, the physical
range and the compression switch. It never follows the CPU or physical
addresses in the descriptor. No pixels, job pointer or file identifiers
are recorded.

Use the active slot's matching ELF to locate `g_pro_raw_job_trace_v2`.
Read its sequence, the 52-byte record and the sequence again. All three
sequence words must be identical, even and nonzero. A new slot image
starts at zero. A writer makes one attempt to claim the record and skips
if busy. Accepted jobs replace the previous record, incrementing the
sequence by two and skipping zero on wrap. Rejected inputs leave the
previous observation intact. Compare sequences before and after a job
in the same slot and boot. This record cannot count exposures.

| Byte offset | Little-endian field | Interpretation |
| ---: | --- | --- |
| 0 | sequence | Publication state |
| 4 | job_tag | Signed 32-bit extension of the signed halfword at job + 0x2C |
| 8 | descriptor_class | Low byte of descriptor + 0 |
| 12 | cpu_va | Opaque CPU address field at descriptor + 4, possibly zero |
| 16, 20 | pa_lo, pa_hi | Input PA before descriptor replacement |
| 24, 28 | pitch, width_bytes | Row stride and active width in bytes |
| 32 | height | Input row count |
| 36 | lossy_selected | Stock argument, one only when selector equals 2 |
| 40, 44 | geometry, selector | Bytes at job + 0x8D8 and job + 0xC87 |
| 48 | depth_selector | Zero-extended byte at job + 0xE90 |

Older builds expose the 48-byte `g_pro_raw_job_trace`. They omitted the
last word and labeled offset 36 `is_16b`. Interpret that word only as
the compression switch. The legacy trace alone leaves sample depth
unknown. Never read an extra word past the old symbol.

The diagnostic accepts even pitch from 2 to 24,576 bytes, even width
from 2 to pitch, and 4 to 8,921 rows. The even PA must be at least
`0x10000000`, with the complete byte span below 2^36. These bounds allow
comparison with the padded and allocation dimensions. They do not widen
the processing layouts. A zero VA, a wildcard tag or geometry 4 can
therefore appear in a valid observation.

## Producer contract

The [capture interface](../payload/src/pro_live_nd_dgo_hook.h) keeps
the existing nine-word operations table, eleven-word frame and 96-byte
shared state unchanged on ARM.

1. A verified capture task binds a persistent immutable
   `ProLiveNdProducer` with `gfx_pro_live_nd_bind`. It must own a future
   burst, its scratch allocation and a coherent CPU view of each input.
   The binding also needs a reliable cancel path for timeout, missing
   frames, card errors and capture-mode changes. Drain before changing
   slots or disposing of the producer.
2. The Live ND menu handler requests `1 << option` frames. The
   `reserve` callback returns an increasing nonzero serial and supplies
   exclusive word-aligned scratch, pitch and height. Return zero with
   no resources or setting changes outstanding on failure. The first
   capture may begin only after arming succeeds.
3. Before each compression job the task submits its independently
   measured `ProLiveNdTicket` once. Use `gfx_pro_live_nd_publish_stock`
   for the 2.13 stock mappings below and `gfx_pro_live_nd_publish`
   for separately owned CPU views outside those mappings. A failed
   publication requires cancellation. The adapter copies the ticket and
   consumes it once. It checks job and input descriptor identity, both
   physical address words, bit depth, capacity, geometry, serial, count,
   order, exposure key, unity relative gain and unchanged conversion gain.
   The caller must also rule out physical aliases and concurrent DMA.
4. Intermediate jobs reach stock unchanged. Only the last job receives
   the rounded mean. After final commitment a late cancellation allows
   the complete write and cache clean to finish. Stock still receives
   every job and may save intermediate files.
5. For every nonzero reservation the adapter calls `release` exactly once,
   including after an invalid lease, cancellation or replacement.
   The owner must restore only settings it still owns, preserve any later
   independent changes and keep the RAW plane valid for stock compression.
   Callbacks run on the caller's task and must defer blocking work.

The integration still needs a proven on-camera source for these serials,
exposure keys, RAW views and exclusive allocations. Free virtual addresses
alone do not establish physical ownership. No timer patch, fixed scratch
address or capture-setting write is installed by this adapter.

## Verifying a stock allocation

The adapter requires a `ProLiveNdStockProof` if either accessed range
intersects the 85 stock windows from `0x86000000` through `0xDAFFFFFF`.
The task must supply independent positive pool tags and descriptor classes
for the input and scratch, the scratch physical address and, in dynamic
mode, the two distinct allocation handles. These records let the adapter
compare the job and allocations with the producer's claims. The owner
still has to identify which exposures belong together.
The ordered serial, index, exposure key and measured gain remain mandatory.

The adapter checks both mappings when taking the ticket and again inside
the compressor hook. The second check also matches the received job tag
at `job+0x2C`, descriptor class at `job+0x38`, CPU address at `job+0x3C`
and the pre-compression 64-bit physical address at `job+0x40`. A changed
scratch owner or a switch to a generic ticket cancels the sequence.

| Stock evidence | Condition for processing |
| --- | --- |
| `0x02291610` reads the pool at `0x0399FBD0`, up to 512 rows of 56 bytes | Enabled checks, positive tag, matching class, exact base PA and sufficient capacity. Wildcards, an empty first row and disabled checks fail. |
| `0x02312CAC` initializes the slot VAs and `0x02310E08` repeats the mapping in each 32-byte record | The supplied VA must have the exact PA offset. Every touched slot must agree on owner, handle, base PA, count and length. |
| `0x02313798` checks PA containment and can skip mode 3 | The adapter accepts only the observed fixed mode 0 layout or dynamic mode 2. Mode 2 requires distinct nonzero handles. |
| The short-descriptor L1 table at `0x00120000` controls the actual translation | All 16 words in each touched 16 MiB block must match the full PA and required attributes. The adapter rejects any split, unmapped or mismatched block. |

The adapter reads these records without changing the stock tables. The
capture task must hold both allocations throughout the operation. A
snapshot alone cannot exclude concurrent release, physical aliases, DMA
or dirty data in another cache. Independent mapping checks complement the
producer's lifetime and cache guarantees.

### Playback and Live View observations

Three idle Playback snapshots had the same mode 0 slot records. The two
fixed extents cover 58 and 27 windows. Of the 85 L1 blocks, 62 had low
bits `0x56C12`, 22 had `0x56C16` and one at `0x9F000000` was split.
This path conservatively accepts only complete `0x56C12` blocks in the
two fixed mappings. It checks the accessed blocks individually.
In direct ARM replay the stock containment check accepted a CPU address
shifted by 64 bytes and the split block. Live ND rejected both before
touching the input.

Two Live View snapshots had mode 2 and all 85 preset VAs, with zero
allocation handles, slot lengths and L1 entries. The first four pool
rows were empty in both modes. Neither idle state supplies an active
lease. The mode 2 replay starts from these empty tables, then uses the
stock record writer and L1 constructor with simulated handles and backing
storage. The dynamic check requires the stock mapper's `0x56C16`
attributes including the upper PA bits.

### Single-exposure control

Fifty-two observations of one stock exposure captured the same first four
pool rows, 85 slot records and 1,360 L1 words. The first row had wildcard
tag −1. The next had tag 1, class 1, CPU address zero, physical address
`0x89000000`, a 23,616-byte pitch and 8,921 rows. Its 210,678,336-byte
capacity exceeds the tested 8,754-row input by 167 rows.

The stock call at `0x02313B1C` reproduced every L1 word with a bulk
identity mapping. The dynamic slot handles and lengths still read zero.
With the recorded pool rows, the stock descriptor check at `0x02291610`
accepted the original zero-VA record and a synthetic reduction to 8,754
rows. It rejected 8,922 rows and a proposal to use the physical address
as the CPU address. The Live ND adapter also refused that proposal for
all 52 observations. The allocation establishes capacity. It cannot
identify the incoming descriptor, an exclusive CPU lease or a sequence
of exposures. The 8,921-row allocation does not extend the supported
compression geometry.

### Four paired still observations

In each of four saved cases the pre-compression trace advanced by two,
the LSRAW submit count advanced by one and the returned length matched
the compressed strip inside the RAF. The earlier and Quick Boot builds
used the legacy trace. The job byte at `+0xE90` was unavailable. The
separate LSRAW configuration and file header agree on 16 bits in all
four cases.

| RAF | Selector at +0xC87 | Compression | LSRAW mode | Strip bytes |
| --- | ---: | --- | ---: | ---: |
| DSCF0001 | 1 | Lossless | 2 | 132,074,752 |
| DSCF0002 | 2 | Compact, lossy | 2 | 53,065,184 |
| DSCF0003 | 2 | Fast, lossy | 2 | 53,062,320 |
| DSCF0004 | 1 | Lossless | 2 | 132,707,024 |

Both lossy jobs used a budget of 2,304. The decoded DSCF0004 lossless
Bayer array contained 62,513 distinct codes. Of 103,367,232 samples,
4,399,137 exceeded 16,383. The maximum was 65,535 and all four low
two-bit values occurred. This establishes the saved sample range.
For comparison, the same decoder gave a maximum of 16,383 on a
14-bit lossless control and 65,535 on a 16-bit lossless control.

All four jobs reused tag 1, class 1 and physical address `0x89193980`
with a zero CPU address. The input pitch and width were both 23,616
bytes, with 8,754 rows. The later LSRAW record at `0x02A1D6A8` retains
this physical address at +56 and a pitch of 11,808 lanes at +4. Its
12,288 coded columns include padding. The separate descriptor read
after saving at `0x02A1D1E0` starts one row later at `0x891995C0`,
with a width of 23,328 bytes and 8,749 rows.

Relative to the earlier control allocation, the compression input
starts 70 rows into the pool and leaves 97 rows at the end. Stock
accepts the measured offset and also accepts a one-row shift. The
Live ND adapter requires an exact pool base for a stock ticket. These
observations come from separate captures and supply neither a matching
CPU lease nor a unique frame identity. Keep the producer unbound.

## Storage and diagnostics

At 23,616 bytes per row and 8,754 rows one input contains 103,367,232
samples and occupies 206,734,464 bytes. Process one input at a time.
Use `gfx_pro_live_nd_scratch_words` for the minimum lease size in 32-bit
words. A zero return rejects the layout or count.

| Layout | Scratch bytes | Input plus scratch |
| --- | ---: | ---: |
| ND2, previous 16-bit frame | 206,734,464 | 394.3 MiB |
| ND4 through ND64, low 16 bits plus byte carries | 310,101,696 | 492.9 MiB |
| Optional 32-bit accumulator for ND4 through ND64 | 413,468,928 | 591.5 MiB |

The compact path stores at most `63 × 65,535` per sample before the final
addition, so every carry fits into a byte. Aligned ARM groups use
`UADD16` and `SEL`. Odd sizes, unaligned words and tails have a scalar
path. Rounding occurs only after the full sum. The legacy provider still
requires one scratch word per Live ND sample.

Read the slot-local `g_pro_live_nd_trace` symbol from the corresponding
ELF. Use two matching nonzero even sequence reads around the 48-byte
record with shared `busy` clear. The twelve little-endian words are
sequence, result, burst serial, target, accepted, releases, pitch, height,
provided scratch words, minimum scratch words, ticket PA low and PA high.
The result codes are in `enum ProLiveNdResult`. Results 12 through 15
indicate a job mismatch, missing or invalid input map, missing or invalid
scratch map, or a physical overlap or shared handle. PA words come from the
ticket and may differ from stock after a failed match. The release count
is cumulative until initialization. A hidden menu can leave the trace
empty. See [Live GND diagnostics](GND_MAPPING.md) for independent mapping
traces.

## Offline verification

Run from the repository root. Supply a local unmodified 2.13 RAM image
and Unicorn 2. Optional `--include` and `--lib` arguments select a
nonstandard Unicorn installation. An optional positional build directory
reuses linked slots, trampolines and dispatch tables.

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Ipayload/src tests/test_live_nd_producer.c payload/src/pro_live_nd_dgo_hook.c \
  -o /tmp/test_live_nd_producer
/tmp/test_live_nd_producer
PYTHONPATH=. python3 tests/emulate_live_nd.py --stock-ram "$RAM" --full-frame
PYTHONPATH=. python3 tests/trace_live_nd_jobs.py --stock-ram "$RAM"
```

The second Python command independently executes the original 2.13
argument loads, input check, compression builder, both depth writers
and mode packing. It crosses selectors 1 and 2 with all 256 depth
bytes. It stops before hardware submission or register writes. It uses
the measured dimensions and a reconstructed descriptor. Supply
`--capture-snapshot "$CONTROL"` to check the earlier pool receipts and
use their common four-row prefix. With the 70-row offset, 8,851 rows
fit exactly and stock refuses 8,852. The test also rejects mismatched
tags and classes.

To replay existing idle captures, append `--stock-snapshot "$PLAYBACK"`
and `--stock-snapshot "$LIVEVIEW"` with directories containing
`manifest.json`. For each receipt set the runner checks the SHA-256,
length and address of the 2,728 bytes at `0x034E1768`, 5,440 bytes at
`0x00122180` and 224 bytes at `0x0399FBD0`. Playback-only full runs use
the fixed map. With Live View receipts the full run uses dynamic mappings.
Without receipts the runner builds synthetic tables locally.
Append `--capture-snapshot "$CONTROL"` for the separate single-exposure
fixture. It checks the three table receipts and 40 bytes of status at
`0x02A1D6A8` for each `jobNN` group. This uses existing local files.
It cannot trigger a camera exposure.

Use `--raw-trace-dir "$OUT"` with `emulate_live_nd.py` for synthetic 52-byte disarmed observations
from each slot, including empty, busy and high-PA variants. The disarmed
test checks the stock arguments, stack, return and subsequent descriptor
copy. It monitors memory accesses from the patched BL up to the hardware
compressor boundary. The runner reports instruction visits and temporary
stack use for each slot. Only stack and trace writes are allowed.
Instruction counts do not establish camera timing.

The ARM runner executes both slots by default. The small cases cover all
six counts, packed and scalar tails, halfword alignment, short scratch,
missing or duplicate tickets, wrong PA, changed exposure and DRIVE exit.
Additional fault cases withdraw ownership after the stock check, change
the job tag, shorten scratch, reuse a handle and modify the last L1 word
in the thirteenth input block and nineteenth accumulator block.
The full run checks every intermediate and final sample of ND2, ND8 and
ND64 against an independent integer reference at the measured geometry.
The synthetic tile includes zero, saturation, half-way rounding and
frame-varying values.

The runner substitutes task bookkeeping, the capture provider and the
hardware compressor. Real stock code performs the argument loads,
descriptor checks, dispatch and output descriptor copy. The generic
fixtures use an inactive pool monitor. The stock fixtures enable the
checks and use synthetic positive pool entries for the successful jobs.
These results establish software behavior only.
They cannot establish physical memory availability, sensor timing,
cache coherence, sustained capture speed or saved-file quality.

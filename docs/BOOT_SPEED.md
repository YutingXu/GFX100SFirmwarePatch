# GFX100S 2.13 cold boot

Quick boot reduces SD traffic and the CPU work added by HYB2. It is on by
default. `--no-quick-boot --no-loader-icache` gives the earlier loader. The camera
still starts from SD and loads the stock firmware from NOR. Matching stock
speed depends on where the camera spends the reported 3–4 seconds.

## Measure on one body

Compare stock, default HYB2 and quick HYB2. Keep the same lens, power mode,
battery, card contents and display settings. Use the same card with the two
boot files absent for stock. Keep each pair of files together. The length and
CRC-32 in `ffinit.bin` must match `ffboot.bin`. Power down before changing cards.

1. Film the power switch, rear lamp and LCD together at 120 or 240 fps.
   Point the camera at a moving subject so the first live frame is clear.
2. Record at least five cold starts per build, alternating builds. Exclude
   wake from sleep. Count frames from switch-on to a moving live image.
   Check time to first accepted shutter release separately under the same
   focus settings.
3. Divide frame counts by the recording frame rate. Compare the medians and
   ranges. Use the uninstrumented builds for the final comparison.

For context, [Fujifilm lists about 0.5 s](https://www.fujifilm-x.com/ja-jp/products/cameras/gfx100s/)
and [Image Engineering measured 1.8 s](https://rangefinderonline.com/gear/cameras/fujifilm-gfx-100s-test-results-a-medium-format-marvel/).
These figures have different test conditions. The same-body stock run is the
useful target.

### Find the remaining delay

Add `--boot-trace` to either HYB2 build. The rear green lamp marks the following
intervals without adding any intentional wait. A solid red fault indication
still means the loader halted.

| Interval | What runs |
|---|---|
| Switch to first green | Boot ROM and SD startup through entry into `ffinit.bin` |
| First green to first dark | Setup, DDR, file open, SD read, outer CRC and early loader entry |
| First dark to second green | HYB2 checksum and staging of metadata and both slots |
| Second green to second dark | Stock loader setup, NOR reads, decompression and core synchronization |
| Second dark to third green | Identity and old-word checks, clears, region copies, patches and cache maintenance |
| Third green to live view | Core release, kernel and camera initialization |

Very short dark intervals can disappear between video frames. The lamp
returns to normal firmware control after handoff. A long first green interval
warrants comparing the same pair of build options with `--read-mode rom`.
The default fast reader can fall back to ROM, and the lamp alone cannot
identify which reader finished. A long interval before first green or after
kernel entry is outside the two optimized stages.

### Instruction cache for our own steps

The fast SD reader turns the instruction cache off before it enters RAM and
stock's loader leaves it off. Builds turn it on for our two Core 0 stages
(`--no-loader-icache` leaves it off) and put SCTLR back before the NOR load and before the kernel. It changes
no check and no copied byte. With quick boot, the instructions that run
without the cache drop from 1,208,749 to 63 in the test twin
(`tests/bench_hyb2.c`). On one camera, measured on two starts, our own part of the start took about 0.31 seconds instead of 1.99. The whole start against the stock firmware has not been measured.

### Real times from the camera

Stock keeps its own start log, from its loader to Live View. The kernel copies
the loader's part to `0x84B24` and adds its own marks at `0x019D834C`: event,
timer 7 at 54 MHz, 10 ms ticks. The log has room for 10,880 entries and is emptied
when a photo is saved, so read it after a start and before the first photo.

The log begins after our first stage. `--start-marks` fills that gap in a test
twin: seven readings of the cycle counter and three of timer 7, in twelve unused
words of the loader's part, from `0x84BB4`. It needs `--test-twin` and excludes
`--boot-trace`. The boot ROM and `ffinit.bin` stay outside both. For them, film
the power switch and the rear lamp.

## What changed

On stock 2.13 the call at `0x678` unpacks section 5. Both HYB2 builds also
read 14.125 MiB from NOR at this point for section 6, overlays and two
resource banks. They mark those sections preloaded before entering the
kernel. This moves work earlier, so kernel entry alone is a poor benchmark
against stock. The full profile checks 68 edits in section 6 and 46 in overlays.
The kernel loads both resource banks again itself (`0x0129F1C0`, `0x0129F390`),
so an edit in a bank does not last. Deferring these loads would also require
moving their verification and application to a later point.

Both slots are still linked independently. For equal-sized slots the packer
tries staging A twice and restoring B's changed words with ordinary HYB2
region records. A gap up to 12 bytes costs no more than a new descriptor.
The full build below has 1,701 changed words in 704 runs. If this would grow
the file or exceed the 124 KiB metadata limit, the packer keeps both sources.
`verify.py` reconstructs B and checks both slot hashes against the manifest.
When inspecting these packages, use `verify.hyb2_slots(payload)` to obtain
the final slot bytes. A slice at the B source offset can contain A.

The fast SD reader turns off the instruction cache before entering RAM.
The optional ARM code enables it locally for the inner CRC, processes four
bytes per iteration, and restores the incoming control register before
returning. The lookup tables occupy the first 4 KiB of the metadata
destination until staging reuses that space. Copies and clears process 32
bytes at a time with a word tail. Both CRCs, both identity checks, every
old-word comparison, all clear ranges and the four-core handoff remain.

## With the extra room

These counts come from a test twin with a 200,768-byte room per slot (`docs/ROOM.md`)
and 484 stock edits. They are guest instructions, not time.

| Measurement | `--no-quick-boot` | Default | Reduction |
|---|---:|---:|---:|
| `ffboot.bin` bytes | 1,259,416 | 926,372 | 26.4% |
| Checksum and staging instructions | 13,760,256 | 2,649,272 | 80.7% |
| Verification and application instructions | 3,925,180 | 1,050,301 | 73.2% |

`tests/trace_card_start.py` runs `ffinit.bin` from modelled exFAT and FAT32 cards:
a missing, short, long or damaged file, a card without high speed or four data
lines, a read error and a silent SD host. It either enters a complete `ffboot.bin`
or stops. `tests/trace_room_boot.py` covers a damaged room.

## Local results before the extra room

These measurements used the full profile with 316 stock edits and two
463,536-byte slots. Builds with other payloads or toolchains can differ.

| Measurement | Default HYB2 | Quick HYB2 | Reduction |
|---|---:|---:|---:|
| `ffinit.bin` bytes | 41,568 | 41,568 | 0% |
| `ffboot.bin` bytes | 1,270,084 | 823,708 | 35.1% |
| Checksum and staging instructions | 13,607,111 | 2,234,102 | 83.6% |
| Verification and application instructions | 2,724,851 | 417,725 | 84.7% |
| Both HYB2 stages | 16,331,962 | 2,651,827 | 83.8% |
| Core 0 instructions from RAM entry to kernel | 62,878,494 | 49,171,379 | 21.8% |

The last row comes from a separate four-core XP4 emulator run with the
2.13 NOR image. All cores reached `0x57950`. RAM from `0x40000` through
`0x466bfff` matched the reference, excluding the two kernel stop words used
by the harness. Corrupting the inner CRC, either identity or the last
expected patch word halted with red in each case. The two trace builds
passed the same checks.

Guest instruction counts exclude the initial SD transfer and camera startup
after kernel entry. Polling and hardware latency prevent converting them to
wall time. At an illustrative 10 MiB/s, transferring 446,376 fewer bytes saves
about 43 ms in transfer time alone. At 2 MiB/s it saves about 213 ms.

### Reproduce the two HYB2 stage counts

Build locally with your own firmware and Unicorn 2 with ARM support. The
small benchmark supplies expected stock words between the two stages. It
checks the resulting slots, zero tails, CPU control register and optional
green LED transitions. It omits the NOR loader and secondary cores.

```sh
python3 patch.py --input /path/to/FWUP0026.DAT --profile full --keep-build --no-quick-boot --output build/default
python3 patch.py --input /path/to/FWUP0026.DAT --profile full --keep-build --output build/quick
cc -O2 -std=c11 tests/bench_hyb2.c -lunicorn -o build/bench_hyb2
for card in build/default build/quick; do
  python3 verify.py "$card" || exit 1
  build/bench_hyb2 "$card/ffboot.bin" \
    "$card/_build/gfx100s_pro_slot_a.bin" "$card/_build/gfx100s_pro_slot_b.bin"
done
```

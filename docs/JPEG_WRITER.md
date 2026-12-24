# GFX100S 2.13 JPEG save path

## Reproducing the trace

Run `python3 tests/trace_jpeg_writer.py /path/to/gfx100s-2.13-ram.bin` from the repository root with clang and Unicorn 2. For a local static library add `--include /path/to/unicorn-source/include --lib /path/to/build/libunicorn.a`. This optional trace requires the zero-based 0x466c000-byte RAM image with SHA-256 `b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48`. The test reads the image, runs stock ARM instructions in temporary guest memory and discards the guest. No firmware or card is written.

The first 21 cases cover three file kinds and four routes, one, two and sixteen fragments, A, B and combined callback errors, bad end markers and filename failure. The fixture keeps `media[0] = 0`, sets `media+4` to a pointer to a synthetic control block and clears special job flags. Stock drive parsing, submit wrappers and completion callbacks run. The test substitutes the filename service, selected memory and diagnostic services, event primitives, task ID and driver methods. The mock driver completes synchronously with event type 2. This establishes the calling convention and control flow under those conditions. It cannot prove timing, DMA visibility, ownership, allocation sizes or storage reliability.

## Still JPEG quality presets

The previous call at `0x0233C4E0` always requests class 0. The only class 0 entry in the 2.13 size table at `0x042F6490` is a 160 × 120 thumbnail. The ordinary full-size caller uses `0x0229CF8C` (stock word `EB02146D`) through `0x02322148` to reach `0x042F4DE8`. For an 11,648 × 7,768 still the lookup at `0x042F49F4` returns key 5 for class 1. The caller stores the two profile pointers at `0x02A1D628`. Stock code at `0x042F3604` forwards them into the compressor at offsets `+0x60` and `+0x64`. A saved camera snapshot of this size showed `0x03ADFF0C` and `0x03ADF3EC` in both places, with seed 31 at `+0x78`.

The stills hook calls stock once, then accepts selector 1, class 1, quality index 0 to 2 and any picture of 20 MP or more, so L and M in every shape. Both returned records must belong to the same size and quality. A smaller seed means finer tables. Stock uses 31 for SUPER FINE (about quality 98.5), 80 for FINE (about 96) and 200 for NORMAL (about 90). The row uses 41 for 98 and 20 for 99, and never makes a file coarser than stock: 98 leaves SUPER FINE alone. The older seeds 48 and 36 were coarser than SUPER FINE. The hook changes only the first word of a private 20-byte copy under the stock still lock. The secondary record, byte budgets and stock retry rules stay in force, so stock still re-encodes a file that is over its limit. `tests/replay_jpeg.py` follows the value into the tables of the full-size encoder.

Run `python3 -m unittest discover -s tests -p 'test_jpeg_profiles.py'` for the fixture-free branch, copy, rejection and ring-wrap tests. With `--build`, the trace also runs 33 lookups per slot through the packed branches. It models initialized tables in guest memory and resumes the stock rate-control callback at `0x042F37F8`. It verifies both byte limits, the private writeback and the first seed at `+0x78`, then stops before quantization hardware. The quality figures come from the stock table generator in replay. Confirm quantization tables, retries and file sizes on matched captures before drawing conclusions about image quality.

## ARM writer adapter

Add `--build "$BUILD"` to replay the linked A/B slots. The ordinary `tests/emulate_wiring.py --stock-ram "$RAM"` run includes this step for builds with the adapter. Add `--jpeg "$JPEG"` to the writer trace to substitute an optional local baseline JPEG in two additional mirrored jobs. This test only reads the supplied JPEG.

```sh
python3 tests/trace_jpeg_writer.py "$RAM" --build "$BUILD" --jpeg "$JPEG"
```

For each slot the test loads the linked permanent trampolines, dispatch tables and slot image. It checks the destination addresses against the slot ELF and runs 56 jobs. One job exercises the empty provider, which declines. The explicit provider cases pass a per-job lease through AAPCS entry 97 at `0x00898308`. The guest receives CPU views, independent 64-bit writer values, either a prepared map or a mapped Bayer input, and simulated publish and release callbacks. The trace checks both green phases, stale black levels, four routes, A and B errors individually and together, naming failure, non-primary file kinds, mismatched capture and render identifiers, aliases, invalid bounds, incomplete append descriptors and failed publication.

The optional [paired Bayer replay](HDR.md#registered-bayer-replay) runs one additional mirrored job per linked ARM slot. The guest receives the decoded sensor plane and fit. One call performs registration, gain-map encoding, packaging and the stock save. The test compares every grid sample, gain code and compressed byte with the host reference, then independently decodes the gain JPEG. Driver mapping and completion remain simulated.

In `payload/src/pro_hdr_heif_neon.h`, `gfx_pro_uhdr_save_job(job, kind, media, status, lease)` takes the four stock arguments and a fifth argument pointing to a `ProUhdrWriter`. A null lease takes the original stock path. Supply exactly one prepared `map` or `bayer` job. The Bayer job needs private linear, gray and encoded-map storage, the current exposure's black levels and identifier, an explicit reference white, and registration matching the exact render. A lease remains valid through its release callback. The provider owns cache publication and must guarantee physical non-aliasing for all CPU views.

The entry accepts only kind 0 with one complete JPEG and the ordinary media, callback and job flags seen in this trace. It checks the registered original CPU address, source words, count and non-overlap of all supplied regions before writing scratch. It packages once into private storage, calls the provider to publish it and rechecks the descriptor. It changes only those four words across the stock call and restores them before releasing the job. The stock return value and status byte pass through unchanged. A failed card never triggers a second write. A declined request takes the original stock path. The caller submits each save exactly once, including fallback and error paths.

## Producer and writer handoff

When both linked slots expose the handoff, the same test runs seven additional jobs per slot. Add `--handoff` to require these symbols and include the handoff in a [saved capture replay](HDR.md#replay-a-verified-card-transfer).

1. While it owns the mapped RAW, the producer supplies a `ProUhdrBayerJob` and a fresh, disjoint `ProUhdrMap` to `gfx_pro_uhdr_produce`. A zero return discards the result. After a successful call the producer keeps the map and compressed bytes immutable. It can release the RAW, grid and gray allocations immediately.
2. When the primary JPEG descriptor is complete, the owner registers a `ProUhdrWriter` with `gfx_pro_uhdr_writer_offer`. Set `map` to the prepared result, `bayer` to null and `status` to the exact stock status byte address. A rejected offer leaves ownership with the caller. There is room for one pending offer per slot.
3. The four-argument `gfx_pro_tramp_uhdr_save` consumes an offer once, only for the matching job, media and status pointers and kind zero. It repeats the descriptor checks at use and after publication. An unrelated call takes the stock path and leaves the offer pending. The owner must serialize the save with cancellation and must cancel any unconsumed offer via `gfx_pro_uhdr_writer_cancel` before reusing storage or switching firmware slots. Successful cancellation invokes the release callback once.

The emulator starts at the kind-zero dispatch `0x023072C4` and runs the stock caller at `0x022FA598`. A blank job skips the save. The controlled `+0x4171` branch reaches the writer but fails the offer check. With that byte clear and `+0x5E6A` set, a synthetic ordinary job reaches the same call and passes. At the call boundary the guest identifies the job in r0, the caller's media at context + 0x1C in r2 and its local status byte at FP − 0x15 in r3. The provider can register the status address only at this late stage.

The test redirects the verified instruction at `0x022FA6F4` to dispatch 91 in guest memory, clears the fifth argument and denies guest access to the producer's RAW and temporary pages. It checks cancellation, mismatches, publication and media failures, resumes the caller through return and restores the original instruction. Task transitions, clocks, diagnostics, publication and both card drivers are simulated. The firmware has no such redirect.

## Post-save evidence

Use `python3 tests/hdr_job_receipt.py "$FIELDS"` for a saved `*-jobfields.json` with matching `*-refs.json`, `*-post-trace.json`, `*-post-job.bin` and `*-post-lsraw.bin` records. Add `--refs "$FIRST_REFS"` when the first passive read was saved separately. For a contiguous series add `--files "$ADDED"` with the new card filenames and sizes. The checker compares the two field reads, slot and translation, binary digests, sequence numbers, RAW geometry, lossless result, single JPEG and naming flags. No reported address is followed.

In six 16-bit RAW+JPEG exposures the saved JPEG count matched each card file. The compression input had class 1, 23,616 bytes per row and 8,754 rows. After saving, the same slot at `0x7FB00000` held class 2, a different source, and the exact compressed strip length at +0x50. The 8,921 rows at +0x5C times pitch matched the compressor capacity of 210,678,336 bytes. Reading the job after saving cannot recover a live Bayer lease.

The post-save records have route 1, `+0x906 = 2`, `+0x959 = 1`, and word `+0x53F4 = 1`. The complete samples also had a nonzero word at +0x3FD4. **The present adapter declines this combination.** A subsequent capture showed the stem at +0x5141 and its matching .JPG at +0x4330. Add `--handoff --hdr-job "$FIELDS"` to the linked trace for a separate fallback case with these validated flags. It uses a synthetic basename, descriptor and JPEG. The stock caller copies 48 bytes from +0x5141, appends the extension and submits the unmodified JPEG exactly once to simulated drive B. Neither a live address nor the original filename is injected. These are post-save observations and cannot establish when the flags became valid.

### Next passive measurement

Correlate fixed-size records at the RAW producer, primary JPEG call and return, and the last stock completion. Use a per-capture generation in addition to the recycled job slot and a matched render identifier. Store the route, flags, descriptor sizes, mapping identities, callback status and completion order. Use an even sequence after each complete record, reject torn copies and drop an observation if its storage is busy. Record no pixels, filenames or arbitrary pointer contents. Compare the last completion with release on both successful and failed saves. Until those lifetimes and the publication mechanism are established, leave the live save path unchanged.

## Still file suffixes

The same fixture executes the 2.13 classification block starting at `0x043B4F98`, stopping before callbacks or transport services. It records `0x3801` for .JPG, `0x3812` for .HIF and zero for .HEIC. The formatter at `0x043A7900` retains the supplied filenames in these cases. A branch at `0x043A7998` can spell HEIC, but the tested ordinary .HIF name does not take it. The other .HIF references at `0x025805F4` and `0x025814F0` also compare filenames. None establishes how to start a Main10 still encoder or schedule a .HIF save.

## Export and mirror regression

Three more runs use real JPEGs generated on the host. A synthetic 32 × 24 grayscale render and registered linear luminance plane feed `gfx_ultrahdr_encode_gray_jpeg`, `gfx_pro_uhdr_prepare` and `pro_still_export` with separate SDR requested. The trace places both outputs in independent guest buffers. It runs the stock writer once per file with a separate kind 0 job, then repeats the HDR submission with a B error. The simulated filename service assigns two distinct basenames. Each drive has its own mock method that reads exactly the requested count from guest memory using the submitted source and the fixture's explicit address mapping.

| File | Captured submissions per run | Return and status |
| --- | --- | --- |
| DSCF0001.JPG, Ultra HDR | A and B each matched the 2,069-byte package | 1 and 0 |
| DSCF0002.JPG, SDR | A and B each matched the original 374-byte JPEG | 1 and 0 |
| DSCF0001.JPG, simulated B error | Both received identical Ultra HDR bytes before the callback | 1 and 2 |

The test compares every byte with the live export results and checks the two names, callback status, EOI check and wait count. Sizes in the table document one run. The test supplies the naming, memory mapping and second-job scheduling itself. It verifies submitted data, without claiming physical persistence, stock file-number allocation or successful on-camera scheduling.

## Job layout and submissions

The direct call at `0x022FA6F4` enters `0x0229951C` with `r0 = job`, `r1 = kind`, `r2 = media`, `r3 = &status_byte`. For the tested cases, kinds 0 and 1 produce .JPG and kind 2 produces .RAF. Use `base = job + 624 * kind` for these three cases.

| Address | Observed use |
| --- | --- |
| job + 0x4195 | One-byte route |
| base + 0x41A8 | 32-bit CPU address for the first JPEG fragment |
| base + 0x41B0 + 24 × i | 64-bit source value forwarded as low word r2 and high word r3 |
| base + 0x41B8 + 24 × i | Unsigned byte count forwarded as a zero-extended 64-bit stack argument |
| base + 0x4330 | Mutable path. The writer replaces its drive letter before each submission |

At `0x0229A34C..0x0229A394` the writer advances by 24 bytes, stops at 16 descriptors or a descriptor whose source **and** count are both zero. A half-empty descriptor can reach the driver. At the calls below, r9 points to the descriptor. The fixture deliberately uses a distinct CPU pointer, a nonzero source high word and an odd first count of 65,539 bytes.

| Operation | A call | B call | Wrapper | Driver slot |
| --- | --- | --- | --- | --- |
| First | 0x02299E50 | 0x02299EE4 | 0x012B3F0C | +0xD0 |
| Append | 0x0229A2C4 | 0x0229A324 | 0x012B40A8 | +0xD4 |

In both driver methods r0 points to the path and the stack starts with the byte count. The callback and context are at SP+16 and SP+20 for the first submission and SP+8 and SP+12 for appends. Preserve all other fields and flags. Routes 0 and 1 submit to A and B respectively. Route 2 sends **each fragment** to A then B and waits for mask 0x30. Route 3 sends both JPEG kinds to B and RAF to A. Single-drive waits use 0x10 for A and 0x20 for B.

Stock callbacks `0x02295B78` and `0x02295BE8` map r2 values 0, 3 and other nonzero to statuses 0, 1 and 2 at `0x02FE0DE0` and the next byte. With a status pointer, a first-fragment failure stopped subsequent appends, with A taking precedence on simultaneous errors. The function still returned 1. Filename failure returned 0 with status 2 and no submissions.

## Integration constraints

At `0x0229A094..0x0229A0CC` stock checks for FF D9 at CPU address + **first** count − 2 after submissions for both JPEG kinds. With default flags, corruption logs `RECF_EOI_MARKER_ERROR` but still returns 1 and status 0. Special flags can permit trailing padding. The independent check at `0x022DF27C` maps the 64-bit source through `0x02312F18` in 16 MiB windows and checks the mapped bytes before releasing a token through `0x02313520`. No fixed conversion between a CPU pointer and a writer source follows from this evidence.

Without a matching offer `gfx_pro_uhdr_writer_acquire` returns null. The installed save hook then runs the live path in `payload/src/pro_uhdr_live.inc` when JPEG QUALITY is ULTRA HDR. It keeps its state in a pool block owned by the shot's tag, not in an offer. `tests/replay_uhdr_live.py` replays it. The live path handles both JPEG kinds. In the camera on 22 December 2026, a photo with CLARITY +5 was saved as kind 0 (`job + 0x41B0`, block kind 0x22) and one with CLARITY 0 as kind 1 (`job + 0x4420`, block kind 0x21). The kind a photo doesn't use keeps the values of an older photo. `g_pro_uhdr_log` holds the last eight photos with a code from `pro_hdr_heif_neon.h` for why each one has a gain map or not. Behind them it holds the time at which each step of the photo was over, in stock's 10 ms ticks. Every write into the photo's memory is a short piece under stock's lock 0x79, after a look whether the memory is still the photo's. If it is not, or the lock is not free within 200 ms for one piece or 1 s for all pieces of a step, the photo stays an ordinary JPEG with a code. A memory mode change (`0x02293CF8`) empties stock's table without that lock. It is seen before each piece, but not in the middle of one. With the group `messages` the screen says so once per series: HDR: NO HIGHLIGHTS or HDR JPEG SKIPPED. Any other provider must verify capture and render registration, including the linear source and diffuse white, obtain exclusive CPU and writer mappings with no physical aliases, publish the CPU result to the writer, and prove that return ends all consumption even on failure or card removal. Never derive a writer token by casting a CPU pointer. Other modes, including `media[0] = 1`, select different callbacks and waits and need separate verification.

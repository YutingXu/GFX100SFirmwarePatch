# GFX100S 2.13 movie format checks

> **Full HD at 75p is not in 0.2,** because on a camera the 75p mode stopped Live View from restarting. What this page says about 75p is about the code and earlier tests.

2880 x 2160 records at 23.98, 24, 25 and 29.97p, 3840 x 2880 at 23.98 and
24p. `pro_gate_table.c` writes 221 stock table and code words while no movie
pool is open: the values for the selected row when standby opens, 2.13 values
when the pools close. When only the row changes, it asks the stock rule at
`0x02280D54` for one standby restart. Recording is refused with the stock movie
write warning if the loaded table does not fit the selected size and rate.
Rates a 4:3 size does not have are unavailable while it is selected. The size is kept in memory only: after switching off, the
camera starts with 4K 16:9.

A 4:3 size takes the rate the camera shows for UHD. 3840 x 2880 selects 23.98p if that is 25 or 29.97p. The rate set before
comes back when another size is chosen, or with BACK. It doesn't if the camera is switched off with 3840 x 2880 set: 4K 16:9
is then at 23.98p.

Stock keeps the rate twice, in settings bytes +0x6E and +0x6F. A clip ends at a whole second of the first, and its one-second
buffer is full by the second. Build 0.2-m7 put back only the first after 3840 x 2880. On a camera the bytes were then 29.97p and
23.98p, and the clip could not be stopped. Now both are put back. They are not compared again at REC. The fix has run on a camera, one clip at 29.97p each with builds 0.2-m8 and 0.2-m9.
`tests/replay_rate_pair.py` checks both.

Stock 2.13 doesn't take a full press of the shutter button in the moment after a size was chosen with OK, and loses some
cursor steps that follow each other in less than a second in the size list. In simulation both also happen without these
files. A pause of a second or two avoids it.

| Size | Build groups | Rates | Bit rate | Card | Camera plays it |
| --- | --- | --- | --- | --- | --- |
| 2880 x 2160 | `open_gate`, `gate_rows` | 23.98, 24, 25, 29.97p | the one set in MOVIE MODE, 400 Mb/s at most in stock | V60 for 400 Mb/s, V90 for 500 and more | yes |
| 3840 x 2880 | `open_gate`, `open_gate_full`, `gate_rows` | 23.98, 24p | the same | the same | no |

3840 x 2880: on a camera, with the test form of 0.2-m9, it was recorded three times at 23.98p, Long GOP and 100 Mb/s, for 3 to 5 seconds: twice in H.264, once in H.265.
Longer clips, 24p, ALL-Intra and the added bit rates have not been recorded at this size.

400 Mb/s is 50 MB/s, 500 is 63 MB/s, 720 is 90 MB/s, without sound. 3840 x 2880 at 24p gives the encoder as many pixels
a second as stock 4096 x 2160 at 29.97p. 25p would ask for more than stock ever does, and its picture queue would be too short.

Playback has a table of the sizes it can play. 2880 x 2160 is added to it. 3840 x 2880 is not, because one decoded picture needs
22,118,400 bytes and Playback's buffers hold 20,971,520. Stock then does what it does for any size it doesn't know: it shows the
small picture from the file and refuses PLAY. `tests/replay_play_clip.py` checks both sizes.

3840 x 2880 needs about 47.4 MB of encoder references, more than the stock 41.9 MB. We map 57.8 MB.
Its picture queue has 5 places instead of 11, and the encoder borrows the rest
of that pool, `0x4CA85000` to `0x4D9A3000`.

1920 x 1080 at 75p is not in 0.2: on a camera the 75p mode stopped Live View from restarting, and the menu no longer reacted.
Its code stays in the source as the build groups `fhd75` and `rate_75p`, which no ready-made set contains. Without them the row
is not in the menu and its 23 of the 221 words are never written. It uses the stock 59.94p sensor mode with a shorter frame. No
stock movie sensor mode is faster, so 720 at 120p stays unavailable.

MJPEG (a choice in FILE FORMAT) is 1920 x 1080 up to 29.97p. It needs the
build group `mjpeg`. On a camera an earlier version never ended the recording.
The fix has only been replayed. The camera cannot play these clips. In Full HD, 600 and 720 Mb/s need the `movie_buffers` group: one
second at those rates does not fit the stock 71.4 MB buffer.

Recorded on a camera:

* 2880 x 2160 at 23.98, 24, 25 and 29.97p, with the size set over USB. At 23.98 and 29.97p also chosen
  in the menu. With build 0.2-m7, the build before the movie-rate fix, a clip at 29.97p could not be stopped.
  With the fix, in builds 0.2-m8 and 0.2-m9, the same clip ended normally after 11 seconds.
* 3840 x 2880: three clips of 3 to 5 seconds at 23.98p, see the table above.
* Full HD at 600 and 720 Mb/s, one short clip each. Both had all 120 frames.
  They reached about 195 Mb/s on a plain scene, so the full rates are not
  proven.
* RAW 2.3K, group `movie_raw`: one clip of 5 seconds at 23.98p with all 120 frames.
  RAW 4K, RAW 3K, 25p and 29.97p ran in replay only.

The rest of the points above ran in replay only.

The rest of this page describes the late substitution used before, now removed.

The linked playback test runs the menu, movie
configuration, dimension lookups and timing code in both packaged slots.
It covers the four regular UHD cadences for both 4:3 sizes. The final
test movies use 30000/1001 and a synthetic source.

The S08 startup replay covers the entire active field
and a smaller 4:3 crop. For 1:1 UHD, see the S03 timing test
and synthetic strip through the recorder. These tests
use private layouts and modeled device completion.

## Camera observations

* **2880 × 2160** — DSCF0001.MOV decoded at the requested size. Frames 1,
  16 and 30 showed streaks at the top and a colored band from approximately
  row 1906 to the bottom. The 3840 × 2160 controls on either side were clear.
* **1920 × 1080 at 75p** — DSCF0002.MOV declared 75 samples per video chunk.
  Its single chunk had 24 sizes and 24 durations. All 24 decoded frames had
  857 nearly flat rows. The display stayed on STORING until battery removal.
  The recovered file's first 16 KiB matched the header read before recovery,
  including the inconsistent tables.
* **3840 × 2880 and 1280 × 720 at 120p** — Neither was tested on the camera
  in this trial. The checks below apply to their shared software paths.

## Sensor request and ISP geometry

The original hook changed `sensor_req[9]` at the setter `0x02509964`.
Several callers had already read that byte by then. The stock readers
return the following values for two representative movie inputs and all
three replacement IDs.
The original request IDs in the camera trials were not logged.

| Use | Request | Slot | Class | Input | Active rectangle |
| --- | ---: | ---: | ---: | ---: | ---: |
| UHD reference | 91 | 5 | 3 | 11776 × 2556 | 3868 × 2176 |
| Full HD reference | 111 | 12 | 3 | 11776 × 1262 | 3882 × 1092 |
| Both Open Gate sizes | 161 | 8 | 2 | 3968 × 2956 | 3882 × 2912 |
| 1080p75 | 140 | 16 | 2 | 3968 × 620 | 1553 × 583 |
| 720p120 | 204 | 18 | 5 | 3968 × 614 | 3882 × 582 |

The 209 request records at `0x028DE98C` index the 58-byte geometry records
at `0x0275B60C`. Among them, all 31 class-3 requests (91 through 121) have
an input width of 11776 and geometry aspect 16:9. The replay calls
`0x023991C8` for class, `0x02398E44` for input, `0x0239A17C` for active
rectangle and `0x025097C0` for the word offset in the slot table at
`0x028DFC4C`.

Request 161 has enough active pixels for either size. The late substitution
changes both class and input width, and the 4:3 encoder dimensions have no
matching movie ISP crop configured. Requests 140 and 204 also return fewer
active lines than their destinations. These conflicts justify rejecting
the substitutions. Establishing the cause of the bands still requires
the actual incoming stride, valid lines, crop origin and scaled output.

## Open Gate in stock ARM code

[`trace_open_gate.py`](../tests/trace_open_gate.py) runs the stock routines
in [an isolated Unicorn guest](../tests/trace_open_gate.c). It uses a
zero-based 2.13 image, zero-initialized working memory and synthetic EEPROM
defaults. Ten saved static camera ranges matched the stock image. These
include the five transition and ISP tables, the two recorder tables and
three allocation ranges. The last three have individual receipts in a
partial Live View session. No active recording data was sampled.

### Request ordering

The replay seeds a frame request at `0x035059E4`, the separately packed
aspect at `0x03515B5A` and the branch flag `0x03517F47 = 1`. Starting at
`0x024CEC28`, the guest takes `0x024DA910`. Routine `0x024DA66C` copies
the request to `0x03510458`, three other frame records and the image
parameters. At `0x024DAA18` the guest copies the current request into
packet byte 9 and reaches the sensor setter through `0x0250A7D8`.
The late case changes that one packet byte at the original hook boundary.

In a separate invocation, `0x024D58DC` builds the image-processing
parameters from the same guest state. The replay checks the request and
aspect passed to `0x0235E8C4`, then runs the first request update in
`0x02379BD4` through `0x02375AB4`. This sets the current image request
at `0x033CF4E8`. The processing group, selector and flags below come from
stock accessors for `0x0274BBB4 + 12 × request`. The last column is a
separate call to `0x0239A608` with those request and aspect values.

| Test starting from 91 | Slot | Transition flag / state | Image request | Group / selector / flags | Aspect crop in source coordinates |
| --- | ---: | --- | --- | --- | --- |
| Unchanged | 5 | 0 / 3 | 91, 16:9 | 1 / 15 / `0x100` | 3866 × 2174 at (11, 47) |
| Late change to 161 | 8 | 0 / 3 | 91, 16:9 | 1 / 15 / `0x100` | 3866 × 2174 at (11, 47) |
| Early 161 alone | 8 | 1 / 2 | 161, 16:9 | 7 / 22 / `0x80` | 3880 × 2182 at (11, 393) |
| Early 161 with 4:3 | 8 | 1 / 2 | 161, 4:3 | 7 / 22 / `0x80` | 3881 × 2910 at (10, 29) |

The two entry modes of `0x024F2268` provide independent checks. Its call
at `0x024F2284` reads the 23 × 23 slot transition table at `0x0283CEFC`.
Mode 1 reaches the same second check at `0x0250A914` as the frame route.
This cached flag determines whether `0x02509E0C` receives 2 or 3. Mode 2
calls `0x024FEE78`. At `0x024FEE90` the class is cached before the setter,
but the comparison at `0x024FEEAC` tests for class ≤ 1. Classes 2 and 3
both yield argument 6 at `0x024FEEB8`. That branch alone cannot account
for the borders.

The guest executes the shadow copy at `0x024FCCD8`. Both early and late
161 produce identical register 6–9 words (83, 2912) compared with
(1143, 2208) for 91. These are shadow values. The test skips the timing
and gain operations, standby, exposure setup, tracing and OS synchronization.
It does not establish which frame route the camera used, whether the
sensor changed modes, or how many valid lines reached the recorder.

### Geometry and bounds

All 209 requests pass the stock validity lookup. Of 170 marked 4:3, 62
give a relative active size of at least 2880 × 2160. IDs 1–60 and 160
need a 11776 × 8858 input with 11648 × 8736 active samples to produce
3882 × 2912 after reduction. Only 161 has 3882 × 2912 active directly.
None of the 62 is class 3. In the default branch only 18 class-0 IDs
reach the 3864 × 2898 secondary rows 23 or 24.

| Request | Descriptor pitch in bytes | Source from `0x02399E2C` | Window from `0x0239A0D0` | Active relative to source | Packed secondary result |
| --- | ---: | --- | --- | --- | --- |
| 91 | 23552 | 3888 × 2236 at (16, 318) | 3887 × 2208 at (16, 348) | 3868 × 2176 at (10, 46) | 3860 × 2170 at (12, 49) |
| 95 | 23552 | 3888 × 2236 at (16, 196) | 3887 × 2208 at (16, 226) | 3868 × 2176 at (10, 46) | 3860 × 2170 at (12, 49) |
| 161 | 7936 | 3888 × 2940 at (1174, 16) | 3887 × 2912 at (16, 44) | 3882 × 2912 at (10, 28) | 1286 × 965 at (1306, 1001) |

The pitches come from `0x0220809C` and `0x02206D3C` with the alternate
EEPROM branch off. They describe an earlier input. The recorder has
separate pitches below. The secondary result comes from `0x02367F84`.
It calls `0x02386EDC` and `0x02387074`, then aligns the horizontal fields.
For 161, geometry 30 falls outside the default class-2 range 11–28 in
`0x0236DC3C`. Row 0 at `0x0274CB34` gives 1288 × 966 and factors
3317 / 10000. The replay does not show that the encoder consumes this
secondary rectangle. Likewise `recfGetCmosMode` at `0x02296420` and the
rectangle lookup at `0x0239A484` return zero for both 161 and stock
Full HD 111, so those results alone do not rule out movie recording.

The packed secondary result depends on additional fields. Two Playback
and two Live View samples had request 127, aspect 3:2 and a zero recorder
pointer. The ISP image at `0x033CF4E8 + 0x14` and pending request at
`0x035106F0 + 4` both contained the six words
`7, 16, 8, 0, 0, 0x30002`. Replaying these values reproduces **1278 × 853
at (8, 73)**, exactly the eight bytes at `0x02D9309C`. Zeroing the five
non-aspect words gives 1286 × 858 at (4, 71). The table above uses zero
defaults for those fields. No equivalent movie sample is available.

For 91 and 95 the active height sits 16 lines inside each end of the
2208-line window. Centering a 2160-line image at 0.75 scale and adding
the scaled secondary y offset gives `270 + 49 × 0.75 = 306.75` rows.
This falls within the measured 306.59–307.45 row intercepts against
the UHD controls. The agreement suggests a testable offset. The physical
source of the offset and the damaged bottom band remain unconfirmed.

### Centered crop and resizer

The stock crop builder `0x0238B4C0` accepts axis fractions in ten-thousandths.
The test computes `ceil(10000 × destination / active)` for each axis to
account for integer truncation. With 161 and 4:3, inputs 9892 horizontally
and 9891 vertically yield exactly **3840 × 2880 at (21, 16)** relative
to the active image. This is (31, 44) relative to the source. These
fractions are derived test parameters.

Physical input bounds are unresolved. With zero position state,
`0x0239A17C` returns an absolute active origin of (1184, 44). Class 2
and the upper nibble 4 of request byte 4 activate `0x02399DD4`.
`0x0239AFF8` maps geometry 30 to default row 0 at `0x028DF358` because
only geometries 21–28 have explicit rows. The source and active x origins
then move together. The crop fits the relative source, but applying the
absolute origin directly to a 3968-wide input ends at x = 5045 exclusive.
The dynamic height helper also returns 588. Bit 11 in the request flags
at `0x0283EE98` is clear for 161, so the optional sensor-window rewrite
at `0x024FCE9C` is skipped. The helper alone cannot prove a 588-line
sensor readout. The mapping to physical input and Bayer phase needs
verification before using the crop on raw data.

The resizer test supplies a synthetic two-byte raster descriptor for
the already centered frame. Stock code `0x02515F34` builds a `0x1644`
message. The test bridges OS delivery to `0x02564654`, executes the
queue handler, `0x0238D508`, `0x01290894` and `0x0238D89C`, then
checks the descriptor before `0x01291324`. Hardware initialization is
skipped. Its requested argument is 1 for 91 and 2 for 161.

| Input | Output | Input / output pitch in bytes | Q12 steps, x and y | Block field |
| --- | --- | --- | --- | ---: |
| 3840 × 2880 | 3840 × 2880 | 7680 / 7680 | 4096, 4096 | 224 |
| 3840 × 2880 | 2880 × 2160 | 7680 / 5760 | 5461, 5461 | 168 |

Both parameter calculations return zero. No pixels are transferred.
The stock movie route uses a separate descriptor and driver.

### Stock movie buffers and frame notice

The stock allocation directory begins at `0x02734DA0`. For each mode
3–8, the guest seeds empty ring counters and runs `0x022941CC` to select
the first slot. It also checks every slot's pitch and capacity. The
captured ranges cover the six directories, the shared raw list, and the
mode 3 processing and output lists. The remaining lists come from the
stock image. The replay uses mode 3 for the frame test.

| Type | Slots | Pitch in bytes | Bytes per slot | Whole rows per slot |
| --- | ---: | ---: | ---: | ---: |
| 25, raw | 10 | 8192 | 19,783,680 | 2415 before offset |
| 27, processing | 8 | 18432 | 76,972,032 | 4176 |
| 28, output | 22 | 11008 | 23,777,280 | 2160 |

Routine `0x0232C6C8` chooses 91 or 95 from a separate flag at
`0x01B1E286`. It reads the address lists at `0x02744568` and
`0x027445B8`. In both tests the raw pointer from `0x022964C4` advances
by `0x84080` bytes, or 66 rows plus 128 bytes. This leaves **19,242,880
bytes**. At that pitch a 2912-line span exceeds the remaining space by
**4,612,224 bytes**. This bound applies even before accounting for any
additional sensor lines.

A separate decision occurs when `0x0232DF88` receives a `0x126E` frame
notice. The guest constructs one using the allocator's pointer and pitch.
Inside `0x02313D20`, accessor `0x0134C414` reads byte `+0x21` of the
record at frame-info offset `+0xBC`. With 161 here, the guest reaches
the `recfGetCmosMode` error at `0x022964B8` before selecting a usable
row. With 91 or 95, `0x02314F40` selects row 4, `0x0232E11C` reverses
the pointer offset and `0x02296F90` reapplies it while building the
3887 × 2208 descriptor at context offset `+0x38`. Its pitch is 8192.
The six-row table at `0x02736868` is independent of the encoder's width
and height lookup. Every row numbered 4–7 supplies 3868 × 2176 active.

### Recorder resize and encoder handoff

The test sets the recorder context bytes at offsets `0x8CC, 0x8D9,
0x8DA, 0xD46` to `0x2C, 8, 2, 8`. With `+0xCDA = 5` the separate
branch at `0x0229C324` sets 3840 × 2160 and advances the destination
by 24 rows plus 48 bytes. The resize case uses `+0xCDA = 1` and
format `0x80802` from `0x012D9BD4(1, 1)`. These are controlled route
inputs. Which route DSCF0001 used is unknown.

The replay enters the handlers for `0x129E`, `0x129F` and `0x12A0`.
The first passes the raw descriptor into `0x0229C424` and publishes a
3888 × 2208 YC descriptor at context offset `+0x128`. The next runs
`0x0229F468` and `0x0229E4AC` to build the crop and coefficients.
The last calls `0x0229F78C` and `0x022B7FD8` with this metadata.
The test reads the driver arguments at `0x012904F8`. For format 3
the driver fields at offsets `0x38` and `0x3C` contain twice the
descriptor pitches, 36864 and 22016.

| Source supplied to recorder | Output | Q12 steps, x and y | Output allocation result |
| --- | --- | --- | --- |
| Stock crop 3868 × 2176 | 3840 × 2160 | 4125, 4126 | Fits |
| Stock crop 3868 × 2176 | 2880 × 2160 | 5501, 4126 | Fits, unequal scale |
| Stock crop 3868 × 2176 | 3840 × 2880 | 4125, 3094 | Exceeds capacity |
| Synthetic 3840 × 2880 crop | 2880 × 2160 | 5461, 5461 | Fits |
| Synthetic 3840 × 2880 crop | 3840 × 2880 | 4096, 4096 | Exceeds capacity |

The output-only 2880 × 2160 replay changes the horizontal step while
keeping the vertical step fixed. The recorded clip instead shows about
0.75 scale on both axes relative to the UHD controls. The replay isolates
an inconsistent configuration but does not reproduce that pixel transform
or identify the origin of the damaged bands.

For the output-only cases the test changes only the guest lookup cells
read by `0x012DAED4` and `0x012DB044`. For the synthetic cases it also
supplies a 2912-line processing frame and a crop calculated from static
geometry 30. The active-relative (21, 16) would become (24, 16) relative
to the static window, using (19, 44) minus (16, 44). The range check
at `0x0229E648` uses half-pixel units, so the crop fields are (48, 32).
Using this crop on the original 2208-line processing frame reaches
`RSZ_RANGE_ERROR` at `0x0229E6BC`. The synthetic source assumes those
extra rows exist. It cannot resolve the dynamic raw origin or prove
that the sensor and ISP can produce this frame.

The output descriptor rewrites its size as pitch times height, so the
test saves the original allocation for comparison. At 2880 lines the
requested 31,703,040 bytes exceed capacity by **7,925,760 bytes**.
The replay stops there for those jobs. For jobs that fit, a simulated
completion publishes the output descriptor at `+0x128`. The `0x12AC`
handler and `0x0233D790` pass its full 64-bit address `0x1A0000000`
to `0x01202154`. This checks the address only. The guest skips OS
delivery, exposure calibration, device initialization, ISP execution
and actual resizing and encoding. No capture frame, cadence, color,
memory ownership across tasks or sustained recording is validated.
Both Open Gate sizes were guarded in that version.

### Guest frame notice with an ARM-generated processing descriptor

The additional `recorder_candidate` replay starts with a request 161
`0x126E` notice and invalidates the previous processing descriptor with
`0xA5` bytes. ARM code creates the new RAW and YC descriptors. The test
supplies a private RAW allocation and the following guest-only changes.

1. At the two calls to `recfGetCmosMode` at `0x022964F8` and
   `0x02314F40`, only the row lookup sees 91. The notice, recorder
   request fields and correction lookup still contain 161. Using row 4
   unchanged produces 2208 lines. The original request alone errors.
2. Reconstruct the row's active area, window, padded extent and crop
   from the static geometry records. This procedure reproduces the
   complete stock row byte for byte for geometry 4 and 5. Geometry 30
   supplies 3887 × 2912 with active 3882 × 2912 starting at (3, 0).
   Stock centering with the test inputs 9892 and 9891 returns 3840 ×
   2880 at (21, 16) relative to active, or (24, 16) in this window.
   The guest retains the original 64-pixel left padding and 66 lines
   above and below the window. The resulting 3044-row extent is an
   assumption. The traced instructions read the pitch and leading
   offsets but never read the extent height or trailing line count.
3. In `0x0239A33C` the branch at `0x0239A3AC` exits when the geometry
   index exceeds 6. Even with the candidate row, this gives a zero
   rectangle and recorder fields `FFEA0016 / 00000000`. A guest
   instruction hook takes the existing fallthrough only for request
   161 with geometry 30. It yields 3887 × 2912 at (16, 44) and fields
   `059A05C6 / 07970797`. The separate source helper returns
   `05C005CC / 07E80798` with the static selector below. The physical
   handoff between these two representations remains unresolved.
4. With the original selector the recorder sees active x = 1184 in
   this test. In guest memory only, clear the request 161 byte at
   `0x028DE98C + 12 × 161 + 4` from `0x40` before source setup. This
   makes source (16, 16) and active (19, 44) agree with the reported
   relative origin (3, 28). The centered crop starts at (40, 60) in
   3968 × 2956. The distinct recorder window starts at (16, 44).
   Stock `0x02297034` adds active offset (3, 0) to phase (1, 0) modulo
   two and returns (0, 0). Another (21, 16) for the crop gives parity
   (1, 0), as in the UHD control. Physical Bayer phase remains untested.
5. The guest gives each type 25 allocation 3072 rows. The 8192-byte
   comparison uses one hypothetical slot. At 7936 bytes the test uses
   the eight-slot layout in the original two banks.
   ARM code allocates successively through the selected index. Tests
   check the translated CPU address, both ends of the slot and the first
   byte beyond it. That last address must select the next slot in the
   same bank or fall outside the directory. This replay supplies the
   frame notice directly. The independent publisher test covers the
   paired address and object lists. Stock startup still requires ten.

| Tested RAW pitch | Allocation | Start offset | 2912-line span | Bytes left |
| ---: | ---: | ---: | ---: | ---: |
| 8192, stock movie | 25,165,824 | 540,800 | 23,855,104 | 769,920 |
| 7936, request 161 source helper | 24,379,392 | 523,904 | 23,109,632 | 745,856 |

The 7936 pitch comes from `0x0220809C`. It passes through the recorder
arithmetic. Four such private allocations fit arithmetically within
five original slots per bank. This does not establish movie DMA support
for that pitch. The original reservation at pitch 8192 still fails by
4,612,224 bytes and that test stops before processing.

In both private cases the `0x129E` handler publishes 3888 × 2912 at
pitch 18432. The next two handlers consume that descriptor. The test
repeats with each of the eight RAW slots, two output sizes and both
mode 3 and the observed mode 6. These 32 independent runs initialize
the allocator anew. They do not model a continuous stream.

| Output | Q12 steps | Bytes per type 28 slot | Slots within original extent | Remaining bytes |
| --- | --- | ---: | ---: | ---: |
| 2880 × 2160 | 5461, 5461 | 23,777,280 | 22 unchanged | 0 |
| 3840 × 2880 | 4096, 4096 | 31,703,040 | 16 private | 15,851,520 |

For the larger output the test first checks all 22 original descriptors
for contiguity and consistent pitch. It constructs a separate list
within the same extent, probes both ends of all 16 members with
`0x022950B8` and requires lookup failure just past the final member.
With the original allocation the negative control still overflows
by 7,925,760 bytes and stops before handoff. With the matching layouts
`0x12AC` submits the first output address `0x1A0000000` in mode 3
or `0x2E6C5000` in mode 6. After each run the test restores both
directories, the row and the selector and repeats a stock UHD control.
Output queue depth, hardware limits and encoder acceptance are open.

An independent selection error remains. `recfGetCorrectCaseFmS`
at `0x022965AC` rejects 161. After the guest logging stub returns,
the fallback is case 5. Routine `0x021DDA7C` returns 14 and the
correction path reads mirror offsets `0x25F42` and `0x25F44`. Requests
91 and 95 use cases 12 and 13, both with return value 12 and offsets
`0x25FE8` and `0x25FEA`. The stock-only test stops before the enable read
at `0x25F40`. Adding `--capture "$MOVIE_STATIC"` to the Open Gate command
verifies the playback mirror base and the 196-byte correction receipt.
The captured enable byte is 1 and both coordinate pairs are zero.
With these bytes the stock check at `0x021DDB2C` returns 0 for case 5
because zero y takes the branch at `0x021DDB60`. Cases 12 and 13 return
1. The same 196 bytes appear in the saved UHD and DCI recording
samples. A zero returns early from `0x021D3E90` at `0x021D3F2C`.
The caller overwrites the result at `0x0229C8D0`. Stock request 21
legitimately selects case 5 with the same zero. This check alone
therefore cannot establish a recording failure.
The guest bridges device completion for descriptor testing only.
No case is established as valid for request 161. Sensor pixels, RAW
phase, correction, ISP output and recording remain unverified.

### Stock UHD and DCI recording controls

The task at `0x02338674` saves `0x02A37EA0` as a fallback. It takes
the active context from message word 0 via `0x02D6A994`. Reading the
fallback's zero configuration link misses the actual recorder.
In mode 6, ARM `0x02331430` allocates a type 1 session at `0x78FC6000`
and writes its address to `0x02FA30C8`. The session link at `+0x7670`
points to `0x02F3BDF8`, eight bytes above the value at `0x02F3BDEC`.
The type 0 frame clone at `0x0233267C` initially clears three links.
Both later recording samples for each format have the configuration
link populated. Clones move through 60 slots spaced 65536 bytes apart.

Add repeated `--capture` flags for saved `cinema_control`, early and
late `cinema_uhd`, `cinema_dci` and `rest` directories to the replay.
Early DCI samples contain request 114. The later active frame contexts
for both formats contain request 91, row 4, correction case 12, rate
selectors 4/4 and output pitch 11008. The primary rate mirror supplies
406847488 bits/s. Q16 `0x001DF851` survives a stop and cannot identify
the current mode by itself.

| Format | Context +0x8DA | Secondary ISP rectangle | ARM movie crop in 3888 × 2208 | Recorded and replayed Q12 |
| --- | ---: | --- | --- | --- |
| UHD | 2 | 3852 × 2166 at (16, 51) | 3868 × 2176 at (10, 16) | 4125, 4126 |
| DCI | 7 | 3852 × 2039 at (16, 114) | 3868 × 2040 at (10, 84) | 3867, 3868 |

All 40 later RAW notices begin at the published slot base plus
`0x84080`. Their byte counts span **2204** rows at pitch 8192. The
processing descriptor starts at the same offset and spans **2208**.
This difference cannot locate the four rows. The replay uses the
observed eight-pixel width reduction as a product of 8 and 1. Its
individual mirror and multiplier values were not captured.

The context always contains 4:3 sizes at `+0x868` (3868 × 2901) and
`+0x878` (3860 × 2895), computed from widths at `0x02296978` onward.
Even `+0x838` holds 3868 × 2901 for DCI because selector 7 takes the
default branch at `0x0229689C`. The scaler computes DCI height
separately at `0x0229F6EC` as ceil(3868 × 2160 / 4096).

The movie test at `0x0229A5B0` recognizes `+0x8CC = 0x2C` and
`+0x8D9 = 8 or 9`. This bypasses the alternate 4:3 path. Forcing
`+0x8D8 = 4` alone in the UHD guest leaves the stock crop unchanged.
Clearing `+0x8CC` too makes `0x0229F6B8` select 3860 × 2895 at
(14, 19), which immediately reaches `RSZ_RANGE_ERROR` on the 2208-line
frame. The metadata supplies no additional sensor lines.

### File checks against stock recordings

Run `python3 tests/verify_cinema_controls.py "$CAPTURES"` against
the parent directory of the short 29.97p HEVC All-Intra control sessions.
This uses NumPy, FFmpeg and ffprobe offline. It verifies the card-read
receipts, QuickTime track and sample-entry sizes, time tables, chunk
offsets and reported file bounds. Each available sample is decoded with
the clip's HEVC parameter sets. The row check flags runs of 16 or more
flat or repeated rows. A uniform scene can trigger it. A clean sample
cannot validate the unseen frames, field of view or color calibration.

The four stock clips contained 30, 30, 90 and 90 indexed frames. The
first frame of each and zero-based frames 45 and 89 of both longer clips
decoded as 10-bit 4:2:0 at 4096 × 2160 or 3840 × 2160. All eight passed
the row check. Both longer clips used sensor request 91 during recording.
Stock standby used request 114, including during initial recorder startup.

## MOV timing and index counts

The private `test_gate_mux` in `trace_cinema.c` separately checks both
4:3 output sizes against the four stock UHD All-Intra rows for 23.976,
24, 25 and 29.97 fps. The guest temporarily sets only the width and
height lookup entries, supplies request 161 and runs the recorder setup
and QuickTime writers for each linked A/B slot. It checks the rate,
frame index, duration, track and `hvc1` dimensions, independent DCI
lookup and UHD restoration. All 16 combinations pass with synthetic
sample lengths. The test does not produce a coded 4:3 bitstream.

The 90 stock rows at `0x028DC99C` use rate codes 1–6. Encoder configuration
at `0x0233D554` and MOV lookup at `0x0233D6F0` both consume this table.
The normal MVE switch at `0x0233B3E0` covers 23.976 through 59.94 fps.
Other codes in the recorder helper at `0x0233CECC`, including a nominal
120, do not supply a matching normal movie row and MVE setting.

* Row `+0x28` supplies the movie and timecode clocks at `0x0233E5FC` and
  `0x0233F218`. The video clock comes from `+0x2C` at `0x0233E7F4`. The
  earlier override missed this second field.
* The timecode and video chunk writers at `0x0233FAFC` and `0x0233FE1C`
  independently pass `ctx[0x8E3]` to `0x0233CECC`. The result determines
  how many samples to index. Row `+0x34` sets the declared chunk size.
* The finalizer at `0x023401D0` compares the same nominal rate multiplied
  by 100 with row `+6`. A mismatch applies the 1001/1000 duration factor.
  At `0x02340240` it copies the indexed video count to the timing table.

The replay uses a 23.976p Full HD fixture with 60 synthetic frame
descriptors. The stock writers choose the indexed count. Each row below
represents one video chunk on each firmware slot.

| Replay | Movie / video / timecode clocks | Declared / indexed samples | Sample delta | Video duration |
| --- | --- | ---: | ---: | ---: |
| Original 75p | 75000 / 24000 / 75000 | 75 / 24 | 1000 | 75075 |
| Original 120p | 120000 / 24000 / 120000 | 120 / 24 | 1000 | 120120 |
| Isolated 75p candidate | 75000 / 75000 / 75000 | 75 / 24 | 1000 | 75075 |
| Isolated 120p candidate | 120000 / 120000 / 120000 | 120 / 24 | 1000 | 120120 |
| Guarded Full HD | 24000 / 24000 / 24000 | 24 / 24 | 1001 | 24024 |
| Guarded UHD at 29.97p | 30000 / 30000 / 30000 | 30 / 30 | 1001 | 30030 |

The first row reproduces the recovered clip's video and timecode mismatch.
The isolated test substitutes a copy prepared by `pro_format_movie_prepare_row`
inside the emulator. It corrects both clocks while leaving the independent
recorder selector untouched. The count and duration still disagree. Enabling
these rates would also require a matching sensor cadence, frame buffering,
audio timing and recorder completion sequence. This replay exercises software
setup and chunk accounting. It cannot reproduce sensor pixels, measure
capture cadence or identify the pending STORING acknowledgement.

## Bitrate selection and high-speed recording

The native bitrate menu group is `0x40B`. Codes 32 through 36 request
500, 600, 720, 50 and 75 Mbps respectively. Stock routine `0x0233D554`
reads a 24-bit rate from the mirror, applies the capture and playback
selectors, and stores the effective target at encoder offset `0xA9C`.
The high-speed hook preserves the stock target when it is higher than
the request. Previously the peak cap and the HEVC `hvcC` level still
followed the menu selection in that case.

The two rate-control sites now read back the target at `0x02A44834`,
written immediately before the relevant cap instruction. The row lookup
at `0x0233D78C` reads the encoder target via the same context used by
the stock selector. Each uses the requested tier only if the target
matches. The stock writer copies row byte `+0x3C` to the `hvcC` level
at `0x0233EA28`. The following values come from ARM replay.

| Row and request | Effective bps | Peak bits per frame | hvcC level |
| --- | ---: | ---: | ---: |
| 74, stock high speed | 203,423,744 | 13,333,333 | 123 |
| 74, 50 Mbps, before fix | 203,423,744 | 6,250,000 | 183 |
| 74, 50 or 75 Mbps, fixed | 203,423,744 | 13,333,333 | 123 |
| 89, 60/24 selectors, 500 Mbps | 508,559,360 | 13,333,333 | 153 |
| 89, 60/24 selectors, 600 Mbps | 600,000,000 | 45,000,000 | 183 |

The row 89 test sets playback selector 1 and capture selector 6. Stock
integer rate conversion uses 24 and 60. This is a controlled software test.
It establishes the values supplied to the encoder and file metadata.
It does not cover encoder output, card bandwidth or sustained recording.
On a camera, UHD clips with the 500 Mbps setting reached 502 Mbps at 24p and
504 Mbps at 29.97p. High-speed recording at these rates is untested.

## Diagnostics

`ProFmtMovieDiagnostics` occupies 72 bytes at `0x0089E0B8`. The first two
words count rejected menu commits and individual fallback hook calls.
The third packs `og | (hf << 8) | (reason << 16)`. For `og`, 1 selects
3840 × 2880 and 2 selects 2880 × 2160. For `hf`, 1 selects 75p and 2
selects 120p. [The header](../payload/src/pro_format_hooks.h) lists the
fields in memory order.
The reason bits are invalid or conflicting mode (1), request class (2),
input width or recorder layout (4), active window (8), rate (16) and aspect (32). Both Open
Gate sizes return `0x26`. Both high rates return `0x1E`. Stock returns zero.

The next eleven words record the last movie request ID, packed encoder
dimensions, fps × 100, MVE Q16 rate, row selectors, two clocks, sample
delta, video and audio samples per chunk, and recorder selector bytes
`ctx[0x8E2]` and `ctx[0x8E3]`. Reads across hooks can span different
configurations. These counters and fields do not establish frame delivery.

The last four words at `0x0089E0F0` contain a buffer failure mask and
the worst full-pitch byte shortfalls for raw, processing and output.
The mask identifies raw (1), processing (2), output (4), insufficient
source or crop dimensions (8) and unexpected layout (16). A pool can
have sufficient bytes and too few declared rows. An invalid pool has a
shortfall of `UINT32_MAX`. High-rate and invalid-mode rejections clear
these four words. The next address `0x0089E100` remains the bitrate byte.

Open Gate admission checks the stock directories for modes 3–8, all
190 distinct descriptors and rows 4–7. Directory pointers are compared
to known list addresses. No pointer read from the directory is followed.
The stock raw offset is included before comparing the full 2912-line
input to capacity. Both output sizes need a 3840 × 2880 crop.

| Output | Mask | Raw gap | Processing gap | Output gap |
| --- | ---: | ---: | ---: | ---: |
| 3840 × 2880 | `0x0D` | 4,612,224 | 0 | 7,925,760 |
| 2880 × 2160 | `0x09` | 4,612,224 | 0 | 0 |

These are bounds for the stock movie route. Sufficient storage alone
would still leave request class, crop phase, and producer handoff unresolved.

## Offline regression

Run the host checks from the project root.

```sh
clang -std=c11 -Wall -Wextra -Werror -Ipayload/src \
    tests/test_cinema_formats.c payload/src/pro_format_hooks.c -o /tmp/test_cinema_formats
/tmp/test_cinema_formats
```

For ARM replay, supply the [zero-based 2.13 RAM image](JPEG_WRITER.md),
linked build directories retained by `--keep-build`, and Unicorn 2 with
ARM support. Omit `--include` and `--lib` if Unicorn is installed on the
default compiler paths. The optional legacy run requires the earlier HIL
build with the original overrides enabled.

```sh
python3 tests/trace_open_gate.py "$RAM" --include "$INCLUDE" --lib "$LIB"
python3 tests/trace_open_gate.py "$RAM" --include "$INCLUDE" --lib "$LIB" \
    --capture "$OGPATH" --capture "$PREVNEXT" --capture "$PBUSB" --capture "$LVROUTES"
PYTHONPATH=. python3 tests/trace_cinema.py "$RAM" "$BUILD" --include "$INCLUDE" --lib "$LIB"
PYTHONPATH=. python3 tests/trace_cinema.py "$RAM" "$OLD_BUILD" --include "$INCLUDE" --lib "$LIB" --legacy
```

The first Open Gate invocation needs only the stock image and Unicorn.
The optional second invocation checks saved capture directories containing
`manifest.json` and their binary ranges. Each named range needs a matching
address, length, file name and SHA-256. Partial sessions are labelled,
and a missing relevant receipt fails verification. The cinema
runner checks the RAM hash and original hook instructions, then routes
the cinema hooks through each linked slot's dispatch table. It checks HEVC
sample entry and track dimensions, sample sizes, timing counts and durations.
The guarded run also injects each stale menu selection and checks all 90
stock row lookups. The sensor hook stops before sensor I/O. Ten injected
pool faults include one-byte deficits in the last slots of mode 8,
inflated capacity or height, invalid pitch and an unexpected directory
pointer. The bitrate replay
checks the native commit, unchanged rate mirror, target, cap, Q16 and
actual `hvcC` level on 90 stock rows and one scaled high-speed case.
Each starts at stock, traverses all five tiers and returns to stock.

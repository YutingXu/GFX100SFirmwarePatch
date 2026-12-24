# GFX100S 2.13 film and tone pipeline

The stock ARM code copies the selected table into recording and live-view
descriptors. With the corresponding stages enabled, the stock packers and
writers deliver all 4,096 nodes to the emulated register windows. The test
checks these writes for each of the three built-in Pro films in both slots.
Physical ISP interpolation, rendered JPEG colors and the camera's actual
EEPROM settings remain unmeasured.

## Where a look can take effect

The following addresses are offsets in the stock 2.13 RAM image.

| Stage | Evidence |
| --- | --- |
| Still processing | The dispatch table at `0x023078C0` routes stage 16 (ConvertToYC) to `0x02306F20`. Its call to `0x0230432C` reaches `0x0229C424` at `0x02304658`. Stage 43 uses the separate JPEG path through `0x022F9C60`. |
| Prepare | Calls at `0x0229C928` and `0x0229AE74` lead to `0x022B1FB8`. The mode selector at `0x022AD1B0` can choose 2, 3, 4 or 6. The 58-byte records at `0x028D986C` include recording LUT mask `0x20` for 2–4 and omit it for 6. |
| Enable | `0x021A3E64` tests the mask and record byte `+0x14`. The stock recording and monitor wrappers at `0x021999F0` and `0x02198F30` call `0x02199994`. The hook preserves positive stock results. For a negative result, a prepared custom table can request the stage only when the stock output switch at EEPROM index `0x22034` or `0x22035` is nonzero. The hook leaves job masks unchanged. |
| Descriptor | `0x0218E4A8` maps the enable bytes to context `+0x20` and `+0x42`. Recording descriptor preparation at `0x0218DB28` copies the enable bit, then requests a table if the byte equals 1 or context `+0x48` is nonzero. A table pointer alone does not imply the stage is enabled. |
| Lookup | `0x02199404` calls the route, count and pointer functions. A zero transform flag selects a 32 KiB copy. A nonzero flag takes a separate matrix/transform path. Recording uses `0x0290D2E0` and live view uses `0x029152E0`. The source pointer at `0x0291D2E0` is shared. Simultaneous calls were not tested. |
| Recording | `0x0229C95C` reaches `0x022B7BB4`, which calls `0x022AD244`. This path can pack via `0x022AD1F4` and `0x0218D8DC`, then program via `0x0218D994`. The stage at `0x029A1954 + slot * 0x8038` holds controls followed by 12-bit RGB in four halfwords per node. `0x011D0EA4` writes controls at `0xFFF98000` and, when context `+0x311` was zero, 8,192 words at `0xFFF90000`. The context setup at `0x021A67CC` stores zero at `0x021A6C84`. |
| Monitor | A separate mask `0x400` gates calls at `0x021F5108` and `0x021F5338`. The corresponding packer and writer use `0x02956CE4 + slot * 0x8030` and the table window at `0xFFF60000`. The test exercises these two functions directly. |

This establishes a path through still processing when the job requests
these stages. A particular RAW conversion preset can use different masks
or reuse a prepared slot. There is no end-to-end trace for every conversion
preset. The LUT path operates on ISP parameters and leaves RAF samples alone.

## Tone order and Ultra HDR

Recording mask `0x04` selects a separate tone packer at `0x011D1D10`.
The dispatchers at `0x021F4B00` and `0x021F4D24` handle tone parameters
before the LUT parameters. This establishes software configuration order
only. Neither routine supplies image pixels or establishes which operation
the ISP applies first.

The [single-shot gain map](HDR.md) needs a registered linear luminance source
and the completed SDR JPEG for the same render. Neither the LUT descriptors
nor the compressed file establish where to obtain pre-tone pixels or their
format, stride and lifetime.

## Picture options through stock parameters

These options change the values stock gives its image processor. The CPU never touches the picture. With an
option off, the parameters and the exposure request are the stock ones byte for byte.

| Option | Where it acts |
| --- | --- |
| DR800 | `0x0239BE34` returns the exposure offset per D-Range step. `0x02314EEC` tags the photo. `0x024992D4` and `0x024DD938` tell the light meter about the third stop; stock's own correction ends at two, and exposure would rise by a stop. What the result of the second one feeds is not traced. The dispatcher at `0x0218D9A8` then gets a tone lift to match. Fixed ISO 800 or higher, photos only; with ISO AUTO or a lower ISO the photo is DR400. Group `dr800`. On the camera four photos had the same exposure and brightness, and the RAW was 0.96 stops below DR400. |
| Area D-Range | Stronger local tone parameters at `0x0218D9A8`. |
| Smooth skin PRO | Stock skin detection and filter with values past STRONG. |
| Recipes | White balance, tone, contrast and colour at `0x0218D9A8`. `RECIPES/RECIPE.TXT` has `NAME = VALUE` lines. |
| Adapted lenses | `0x022D81CC` fills the stock mount-adapter correction in the photo record. `0x021D05E4` adds the distortion table. Only without lens contacts, and only while the stock adapter correction is off. Live View stays uncorrected. `LENSES/LENS1.TXT` has `DISTORTION` (±100), `LIGHT` (±5), `RED1` to `RED4` and `BLUE1` to `BLUE4` (±9). |

DR800 files keep the DR400 label in Exif 0x1403 and RAF 0x9651. A RAW editor that goes by it can show the RAF one stop too dark. Raise the exposure by one stop there. RAF 0x9650 carries the full amount.

`tests/replay_picture.py` and `tests/replay_lens.py` run the packed slots against stock code. Apart from the
brightness of DR800, how the pictures look has not been seen on a camera.

## Clarity and the next photo

CLARITY SPEED needs the `clarity_ahead` build group.

Stock develops Clarity in stages 89 to 102. It enlarges the photo from 11664 x 8749 to 12288 x 9216, works
at that size whatever the record size is, and scales the result back afterwards. The resizer, the mixer and
the DSP do the picture work, one after the other, because each job needs the one before. One photo moves about
3.0 GB in 21 jobs and 0.4 GB in the final resize. The CPU spends about 380,000 instructions, well under a
millisecond of work, so idle cores or faster copies cannot shorten it. The engines already use the
lowest clock divider setting that stock allows.

Stock has 16 workers that take photos in turn. Two photos can be in Clarity together, because every stage first
takes its engine from a pool of one. In single shooting two checks hold the next photo: free memory at
`0x022DD164` and the finished review image at `0x022EBC30`. AHEAD lets both pass once this photo's own Clarity
job is running and no other one is. So at most two jobs overlap. Three would fill the 93 memory blocks and wait
for each other for ever.

Stock has no lock on the mixer, which photos (`0x022B9034`) share with Live View (`0x0238CD98` to `0x0238D154`). Live
View uses it for every frame with PERFORMANCE on BOOST and EVF RESOLUTION PRIORITY, and with some advanced filters.
AHEAD doesn't start in these modes; stock then decides about the next photo, and `g_pro_clarity_mix` counts it.

The mode can change while photos are being worked on, so there is also a lock. It acts with CLARITY SPEED on AHEAD, and
after a change to OFF until the photos that AHEAD let start early are finished (marked where stock lists them, `0x022E0034`). Otherwise both hooks go straight to stock,
which has no lock. With the lock, Live View waits for a photo's job: the longest one is 333 ms. If the mixer never answers,
Live View goes on after 2 s with unmixed frames. A photo waits as long as turns end.
If one turn lasts 10 s, the photo stops waiting, and AHEAD stays out until the camera is restarted. If the mixer is closed,
stock's job then runs. With the row on OFF and no early photo in work it runs too, and fails as in stock. Otherwise the job is
left out, without stock's system error `0x901D`. Such a photo is saved with an unfinished picture, and the shooting view says
PHOTO UNFINISHED / RESTART THE CAMERA (`pro_message.c`), so the group needs `messages`.

- `tests/profile_clarity.py` counts the work of each stage.
- `tests/replay_clarity_mixer.py` stops photos and Live View at every instruction of a mixer job, on both slots.
- `tests/replay_clarity.py` runs the stock allocator and both checks at every pair of stages.
- `tests/replay_clarity_playback.py` checks that playback opens no earlier than in stock, because RAW conversion clears the memory a Clarity job uses.
- `tests/replay_clarity_pair.py` runs two photos at once and compares every hardware job with a photo on its own.
- `tests/clarity_timing.py` reads stock's own timing recorder after photos on the camera.

## RAW conversion preview

`0x02304968` develops the whole photo for each preview, from a RAW that stays in memory between previews.
`0x02304D5C` then only encodes that result for the file. With RAW CONV. PREVIEW on FAST and Clarity set, the preview
gets the same settings with Clarity 0, which leaves out stages 89 to 102. When the photo is saved, the job is
closed, developed again with the real settings and then encoded. The time moves from each preview to the one
save. With Clarity 0 nothing changes. USB conversion stays stock. `tests/replay_raw_preview.py` covers cancel
and failure too.

## Reproduce the optional stock test

Use a local, zero-based 2.13 RAM image and Unicorn 2 with ARM support.
Run from the project root with `RAM` set to the image path.

```sh
PYTHONPATH=. python3 tests/emulate_wiring.py --stock-ram "$RAM"
```

Omit the build directory to compile temporary test slots. To test the
linked binaries retained by `--keep-build`, pass the directory as a positional
argument. The runner checks the [RAM fingerprint](JPEG_WRITER.md), verifies
stock call instructions and redirects four entry points through the linked
permanent A/B dispatch table. A synthetic EEPROM mirror controls the
recording stage of mode 2. Register windows map to ordinary guest memory.
Tests cover both upload-suppression states, stock fallback, monitor-only
routing, baked routing and loss of the test cube. The runner also executes
the JPEG writer trace. There is no camera boot or hardware access.

The separate host test in `tests/test_hwlut_live.c` supplies simulated SD
callbacks. A rejected replacement leaves the previously selected table
intact. After another table takes over, a failed reload cannot republish
the prior cube. The default build uses embedded cubes and leaves the
experimental FileX reader disabled.

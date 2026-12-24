# Live View assists on GFX100S 2.13

Surround View, Cinema Scopes, Directors PIP, Keystone Guide, Shake Meter, the pan scale, the manual focus guide and Anamorphic View share [one source file](../payload/src/pro_live_assist.c). The coloured pictures are in [another](../payload/src/pro_live_zones.c). All are off by default. With all of them off, each hook makes the stock call and changes nothing.

## Hooks

| Address | Stock word | Stock call | Use |
|---|---|---|---|
| `0x01281408` | `0xEB03A989` | `vgClear` of the whole back buffer in the `vglib` task | Draws rectangles with the same stock call, under the stock icons |
| `0x0126961C` | `0xEBB7C65B` | Last video geometry write of an LCDC1 commit | Squeeze, tele window and coloured picture |
| `0x01281780` | `0xEB00D5D8` | Message wait of the `vglib` task | Starts a frame when data is due or the frame is missing |
| `0x01281D8C` | `0xEB000672` | Lock call at the start of every UI frame | Stock's own lock routine, except for a frame started in the wait, which already holds the lock |

## Why Surround View failed on 20 December

1. The old test needed `0x01CBFC9D == 1`. That byte holds the last accepted UI action. BACK from Setup leaves 4 and a half press leaves 5, so the frame stayed hidden until Playback reset it.
2. Stock clears and copies the whole UI buffer on every UI frame, which wiped the matte. The old hook painted it again inside the display interrupt, about 1.62 million instructions each time. Recorded display commits fell from 50–56 to about 28 a second. The link to the power-cycle warning is likely but not proven.

The matte is now part of the UI frame. It takes 8 rectangles and about 1,500 instructions, none of them in an interrupt.

## FALSE COLOR and EV ZONES

Both are choices in CINEMA SCOPES. The display shows a coloured 256 by 192 copy of the live picture, made up to 20 times a second and enlarged by the display hardware. Recording and photos are not touched. If the copy is more than 0.6 seconds old, the plain picture comes back. DIRECTORS PIP still shows the plain picture in its window.

The live picture is read only while Live View or movie is running. Before each of the 192 rows the code checks that:

- the stock UI mode at `0x01CBFC98` is 3
- the pending mode at `0x01CBFC9B` is 0. Stock sets it as it starts to leave for Playback (4), Setup (5), sleep (13) or power-off (14, 15)
- no menu is open (`0x01B08A24`) and the video layer is on
- the pass has used less than 4 ms, by stock timer 7

A pass also starts only if the display was given a new picture within the last 0.3 seconds. A pass that runs out of time goes on from the same row 40 to 50 ms later, so slow memory lowers the refresh rate and does not hold up the interface. When stock goes to sleep or powers off, the message wait is the stock one again.

**EV ZONES** shows stops above and below middle grey, one colour a stop from -6 to +6. Each zone is centred on a whole stop, so 0 runs from half a stop under to half a stop over. White means the sensor is full. Black is darker than -6, or too dark for the picture to tell.

**FALSE COLOR** goes by the level of the picture on screen, 0 to 100 percent. Plain grey means nothing to report.

| Colour | Meaning |
|---|---|
| Blue | Bottom 1 percent |
| Teal | 1 to 4 percent |
| Green | Middle grey, a quarter stop each way |
| Sand | One stop over middle grey, a quarter stop each way |
| Amber | 93 to 98.5 percent |
| Magenta | Above 98.5 percent |

The strip at the bottom left shows the same colours. For FALSE COLOR the mark and the middle number give the level of middle grey for the active picture, for example 46 for F-Log and 38 for HLG.

### Where the stops come from

The log tables get a picture that has already been toned, so a log formula alone would give wrong stops. Instead, light levels from sensor black to sensor full are run through the tables that the camera has loaded for the live picture: the gain curve, the tone curve and the 16 x 16 x 16 colour table. That gives the screen level of every sixteenth of a stop, and the zones are read back from it. Film looks, recipes, D-range, F-Log, HLG, custom tables and log tables are covered because each of them works by changing those tables. The tables are only read.

F-Log and HLG put middle grey at 45.9 and 38 percent of their own signal. For film pictures it is where the tables of the stock standard film show level 118 of 255.

The stops are approximate:

- The live picture has 8 bits. Below about -4 on film pictures several stops share one level.
- Strongly coloured subjects are read by their brightness alone.
- The section widths of the gain curve are inferred. They reproduce the published F-Log curve to about 0.15 stop.
- The zones describe the picture on screen. If exposure preview is off, that is not the exposure you will get.

If the tables fail a check, EV ZONES shows `--` and leaves the picture alone, and FALSE COLOR drops the two bands tied to middle grey.

### Memory

The coloured copy and its tables take 100,992 bytes. They are borrowed from `uiMPL001`, the 768,000 byte heap in which stock's interface keeps its mailboxes, only while one of the two options is on.

- Stock takes memory there in one place, `0x012B6910`, when it makes a mailbox. All 73 places that make a mailbox with a fixed number have already run in Live View. The other 10 ask for about 5 KB each.
- 329,116 bytes were free in the emulated camera in Live View, the menu, the Q menu and Playback, and stock had never written there. Movie mode was not run. At least 131,072 always stay with stock. If that is not possible, the legend shows `--` and the picture stays as it is.
- The request never waits. It is made only in Live View, never while stock is leaving it.
- With the option off, the memory goes back at the next interface frame in Live View, once the display has left the copy for 50 ms. In menus, Playback, sleep and at power-off nothing is read or written there and nothing is given back: no change of mode takes this heap away.

The tables are built in the message wait, not in a frame that holds the drawing lock. Before every step, at most about 4,400 instructions, the code asks whether stock is leaving Live View.

## Viewfinder

Sizes are written for the 1024 x 768 rear screen and grow by 5/4 on the 1280 x 960 viewfinder. The tele window and the squeeze follow the size of the video picture. The film label looks for the stock icons beside it at each place they can be, and is not drawn if it finds none.

## Starlight

With STARLIGHT MODE on, marks, numbers, focus boxes, the horizon line, the level display and the timecode turn red. Plain text and marks take the red of the stock icons, read from the stock palette. The brightest red means locked or level. The coloured pictures and their strips keep their colours, because the colours are the information.

## Live inputs

| Input | Source |
|---|---|
| Picture | Displayed YUV 4:2:2 buffer from the LCDC1 shadow registers, byte order Y0 Y1 Cb Cr |
| Live picture settings | `0x02D6CD18`: film, F-Log or HLG |
| Live picture tables | `0x02D6E544`, the monitor part of the stock output block, and the colour table at `0x029152E0` |
| Level | Stock level task at `0x018798D0` |
| Focus | Newest finished row of the stock history at `0x02AB3994` |
| Focal length | Lens name at `0x0552803A`. Zooms give no single value, so pan, keystone and focal length frames stay hidden |

Movement and pan come from matching small strips of the picture. The gyro does not reach the main processor on any path traced so far.

## Test

`PYTHONPATH=. python3 tests/trace_live_assist.py RAM BUILD/_build` checks every overlay and the display writes on both slots.

`python3 tests/replay_zones.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN` lets the stock builder make the tables for 47 picture settings and checks that every whole stop lands in its own zone.

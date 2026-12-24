# GFX100S 2.13 menu text trace

The menu catalog and renderer share the rules below. A trace checks the rows the packer actually links. The comparison covers language records and rendered custom icons. Confirm final placement, line breaks and clipping on the camera.

## Reproduce the comparison

Run from the repository root with the same Python and LLVM tools as the patcher.

```sh
python3 -m tools.trace_menu_text /path/to/FWUP0026.DAT
python3 -m unittest tests.test_menu_text tests.test_wiring
```

Open the printed `index.html` path locally. Use `--output` to keep the files in a private folder outside the source tree. Select a profile and stock language, then choose a menu or search for a string, icon or message ID. The left column preserves stock order. The right column uses the generated indices, including moved rows. Open the film lettering panel to compare the actual compiled masks. `trace.json` contains the same data including raw private glyphs and trailing spaces. Both reports contain text from the supplied firmware. Keep them out of public releases. `--features` with a list of build groups adds the full profile with them. The template `tools/menu_text.html` also accepts a generated JSON file.

The [tracer](../tools/trace_menu_text.py) verifies the DAT, builds the payload in a temporary directory, reads its descriptors and walks [the packer's output](../packer/menu_builder.py). It follows every custom child and includes the stock rows from every redirected parent plus selected comparable stock popups (`PEERS`). It does not build a card or run the camera. The optional look variants model the packer's presence flags. Embedded and SD CUBE share the same menu layout.

| Default profile | Redirected parents | Added rows | Edited stock rows | Only moved | Distinct custom strings |
|---|---:|---:|---:|---:|---:|
| minimal | 0 | 0 | 0 | 0 | 0 |
| stills | 48 | 125 | 11 | 111 | 267 |
| cinema | 33 | 87 | 1 | 62 | 197 |
| full | 54 | 148 | 11 | 115 | 338 |
| full with CUBE and FLOG | 54 | 157 | 11 | 115 | 341 |
| full with every group that adds choices, CUBE and FLOG | 66 | 177 | 11 | 129 | 371 |

Repeated routes count separately, including My Menu twins. The last column counts distinct ASCII strings on added or edited rows and their children. Full redirects 54 of 61 parents. The other 7 retain stock pointers. The pool also contains unused strings. The trace includes linked rows that the runtime disables, including both 4:3 sizes. The 75P and 120P choices are not in 0.2: on a camera the 75p mode stopped Live View from restarting, and the menu no longer reacted.

## Order, shared rows and greyed rows

`k_pro_order` in [the native descriptors](../payload/src/pro_native_menus.c) sets the order on screen. The index in `k_pro_menus` is the saved setting number and must never change.

- A choice numbered `0x10 + v` stores value `v` in a second setting that shares the row.
- A setting that cannot work with one that is on is greyed, with its choices. OFF stays open. `blocked_by` holds the pairs.
- The greyed row shows the other setting as its value, for example `ND ON`. A custom look and a log profile replace each other. Neither is greyed. The one that is off shows `LOG ON` or `LOOK`. That text is an entry numbered `0x40 +` the other setting. The menu answers 3 (hidden) for it, so it is never listed.
- The log profiles need the camera's own F-Log. Without it the row keeps the choice and shows `NO F-LOG` (`NEEDS F-LOG` in the list), and only HLG can be chosen. HLG is a table on a film picture: with F-Log on it rests and the row shows `F-LOG`. With the camera's own HLG on, the whole row is greyed and shows `HLG ON`. What rests changes nothing, so the clip is what stock makes. Custom films rest on F-Log and HLG pictures too, as stock films do. A LUT chosen in the LUT row still applies. `tests/replay_stock_log.py` and `tests/replay_real_log.py` check this in both slots
- COLOUR PIPELINE stands directly under FILM SIMULATION. While NATURAL or NATURAL REPRO is on, FILM SIMULATION is greyed and passed over (answer 2, as stock does with DYNAMIC RANGE) and shows the look as its value. MONOCHROMATIC COLOR is greyed by stock itself, because the film in use is the standard one. The film lists keep an entry for each of the two looks, answered 3, so that the greyed row has a name to show.
- Each row of ours stands after the stock row that [pro_menu_places.h](../payload/src/pro_menu_places.h) names. The autofocus options have theirs in `AF_OPTION_PLACES` in the packer. A stock row that is missing stops the build.
- Some settings have no row. [pro_menu_fold.h](../payload/src/pro_menu_fold.h) puts their choices into a stock list and into its twins on the button, in MY MENU, on Fn and in Q. A choice there is numbered `0x60 +` its saved value. Fujifilm's choices keep their numbers and go to stock untouched. Ours are stored in our own setting. Choosing one of Fujifilm's turns ours off. BACK cancels as in the other lists.
- The settings with choices in stock lists are HDR MERGE (BKT), STAR TRAILS (MULTI EXPOSURE), ES SHORT LAG (SHUTTER TYPE), and MJPEG and RAW (FILE FORMAT). CONNECTION MODE cannot take one: stock stores a choice there with OK, in code that knows only its own five.
- DRIVE holds LIVE ND as a row of its own. LIVE GND works together with CH, CL and the brackets, so it is no Drive mode and stands in the SHOOTING menu. Stock draws at most ten Drive rows and seven symbols on a bar. With more, the whole list or bar stays empty. DRIVE has nine now and MULTI EXPOSURE seven, so STAR TRAILS offers 4, 8 and 16 photos.
- A choice that needs a file waits for it (`LOADING`). If the file is not on the card, the row says `NO FILE` and what was on when the list was opened stays on.
- As in stock, a Drive mode has no OFF: another one is chosen. Below ours, stock is set to STILL IMAGE, or to AE BKT for HDR MERGE.
- LIVE GND can use neither 12-bit RAW nor stock's pre-shoot drive. It is greyed with `ES FAST` or `PRE` while ES FAST / PRESHOT has that effect: 12 BIT with the electronic shutter in every drive but single, PRE with the electronic shutter in CH. While LIVE GND is on, the same choices of ES FAST / PRESHOT are greyed, and in CH the whole row, with `GND ON`. In a drive mode that LIVE GND does not take, its row is greyed with `DRIVE`. A setting that is already on is never greyed. If the drive changes later, a photo without its gradient shows LIVE GND SKIPPED, once per series.
- A choice that needs a stock setting says so in brackets, for example `ON (FOCUS BKT)`.

`python3 -m tools.print_menu_tree` prints the whole menu from two emulator memory dumps, one in stills and one in movie mode.

## Design rules for new entries

| Component | Rule | Example |
|---|---|---|
| Row and header | Use the camera’s vocabulary and case. Allow 400 units for single-line custom text. Distinguish movie and still when replacing a stock heading. | `Fn1 SHORTCUT`, `FOCUS POINT DISP.`, `SUB MONITOR DISP.`, `MOVIE SUBJECT AF` |
| Selector | Use the compact value in w1 and the expanded value in w2, including Setup. Allow 120 and 340 units respectively. RAW uses 120 for both. Describe consequences that matter at selection time. | `LTC R` expands to `LTC REPLACES R CH`. RAW uses `SMALL` and `FAST`. |
| Stock choice | Supply separate compact and popup IDs with `STOCK_PAIR` when the meaning and field sizes match. Never substitute a message by English spelling alone. | I.Q. OFF uses `0x427` and `0x429`. Screen OFF uses `0xab0` and `0xaae`. |
| Live GND | Name the filter, edge and exposure change. Use the short code on the horizon. | `GND4 SOFT (2 EV)`, `GND4S` |
| Film card | Use a capitalized name and a sentence-case description. Keep w7–w11 clear because the stock guide switch has no custom cases. Use a 150 × 42 rail and 36 × 36 small badges. | `REALA ACE` and `True-to-life color` |
| Q menu | Preserve row zero’s localized category and leading glyphs in w0. Give each value a separate 80 × 48 tile in w4. | Still film `0x82e`, movie film `0xb08`, resolution `0xd21`, frame rate `0xd24`, bit rate `0xd3f` |
| Movie mode | Use a 150 × 42 rail with the format, a small badge and a plain detail. Retain the existing 81 × 28 pixel-mode badge and use 66 × 32 for frame rate. | `3840 x 2880` |
| Bit rate | Keep the stock unit spelling. The asterisk identifies the additional rate override in both the selector and the Q tile. | `50Mbps` at `0x03` clears the override. `50Mbps*` at `0x23` selects the [custom tier](../payload/src/pro_format_hooks.c). Actual rates depend on recording mode. |
| Live displays | Center the focus and subject labels in their available areas. Keep the same mode names and short film marks on each display. | `HUMAN / EYE` and `W+` |

[Shared style constants](../payload/src/pro_ui_style.h) define the measurement grid and names used by multiple renderers. The [badge renderer](../payload/src/pro_ui_font_icons.c) takes its foreground from the draw request, uses 16 coverage levels, centers scaled canisters without stretching them, and fits wide names horizontally at a common cap height. The top LCD and live overlays have their own small fonts.

### Icon allocation and tests

The first 30 descriptors retain the existing aliases at `0xff000cd9–0xff000cf6`. The original stock slots are populated, so these aliases can affect other users of those IDs. The 23 new resources use `0xff000f85–0xff000f9b`. Ten 2.13 UI classifier checks accept that range when menus are enabled. The stock table and its special last entry still end at `0xff000f84`. The [payload builder](../packer/build_payload.py) checks descriptor order and identical A/B contents. The [host preview](../tools/menu_icons.c) calls the same getters and rasterizer for the report.

The tracer checks compact and expanded widths, single-line text, film captions and badge dimensions, unique Q tiles, category preservation, duplicate rates and live subject labels. Host tests cover the glyph mapping, measurement limits, tint, distinct icons and buffer boundaries. The ARM system suite uses the shared descriptor pointers to exercise both linked slots. Stock and custom menu captures remain the acceptance test for spacing, color, alignment and legibility.

## Where each string comes from

[Native descriptors](../payload/src/pro_native_menus.c) supply `k_pro_menus`, `k_pro_opts` and the folded option arrays. [patch.py](../patch.py) calls `build_menu_arena` for the selected groups. Both the packer and C runtime installer use the same linked descriptors for subject titles, touch, film and movie choices. Check both paths when changing the record format. Each property record has 12 words. Blank words, stock message IDs, icon IDs and pointers into `g_menu_str_pool` have different meanings.

| Route | Custom rows and child display groups | Where the text lives |
|---|---|---|
| Drive and alternate Drive | LIVE ND `7d5` as row `0x20` of `608`. HDR MERGE `7de` in BKT `609`, STAR TRAILS `7e9` in MULTI EXPOSURE `5e0` | Row w1 icon, w3 name. Bar w1 icon, w3 name, w4 number of photos. |
| Image Quality | COLOUR PIPELINE `80c`, JPEG QUALITY `7d7`, CUSTOM 3D LUT `7d9`, CUSTOM RECIPES `7da`, ADAPTED LENSES `7eb` | Tab w0 header, w1 row. Child w1 compact and w2 expanded. Without CUBE the LUT choices retain values 0 and 3. |
| Shooting | ES FAST / PRESHOT `7e6`, BULB TIMER `7e5` (with EXTENDED SHUTTER `7e4`), PIXEL SHIFT WAIT `7e7`, DUAL GAIN `7e3`, LIVE GND `7d6`, RELEASE WHEN LEVEL `7ea` | Same tab and child fields. ES SHORT LAG `7ec` is a choice of SHUTTER TYPE `5e1` and needs `es_short`. FOCUS STACK `7e8` needs `series_focus`, CLARITY SPEED `7dd` needs `clarity_ahead`. |
| AF/MF | MF 3-ARROW GUIDE `7e1`, SNAP FOCUS `7e2` | Same tab and child fields. |
| Movie, Audio, Time Code, Playback | MJPEG and RAW `7ed` as choices of FILE FORMAT `40d`, OPENLOG / HLG `7f0`, SHUTTER ANGLE `7f1`, SYNCHRO SCAN `7f2`, ANAMORPHIC VIEW `7f3`, AUDIO FILTER `7f4`, LTC RECORDING `7f6`, RAW CONV. PREVIEW `808` | Same tab and child fields. USER .FLOG adds value 7. RAW CONV. HDR HIF `7f7` appears only with the `hdr_heif` group. |
| Screen | DARK MENU `7f8` (with STARLIGHT `7f9`), LCD REFRESH (Hz), DISPLAY PROFILE, SUB MONITOR DISP., FOCUS POINT DISP. `7f5`, LEVEL / STATUS, SURROUND VIEW, CINEMA SCOPES, DIRECTORS PIP, KEYSTONE GUIDE, SHAKE METER `7f8`, `7f9`, `7fb–802` | Setup w0 header and w2 row. Child w1 compact and w2 expanded. |
| Button/Dial, Touch Screen, Connection, User Setting | Fn1 SHORTCUT `804`, TOUCH IN MENUS `803`, USB-C MODE `806`, SENSOR CLEAN 2X `809` | Same setup fields. Touch is inside the existing touch parent `571`. |
| Film Simulation | Still `451` and movie `454` in Settings, My Menu, Fn and Q. Movie Optimized Control also uses `454`. | w2 name and w3 caption, with w1 rail on Settings/My Menu. Q uses w0 title and w4 tile. |
| Subject detection | `3fa/3fb` across still and movie Settings, My Menu and Fn | w0 header and w2 row. Settings/My Menu link to icon children `828–82b` with w1 icon and w2 label. Fn adds w1 short text, including `VEH.`. |
| MF Assist and RAW | `55a/55b` still/movie and My Menu, `5e5` RAW | w0 stock header, w1 compact and w2 expanded. Movie MF retains its own localized header. |
| Movie mode and Q | Resolution `406`, frame rate `408`, bit rate `40b` | Settings w0 stock header, w1–w3 values or icons. Q uses w0 title and w4 tile. |

### Film Simulation

The camera uses separate I.Q. pickers for stills (`0x0153A8C8`, title `0x2be`) and movies (`0x0153A888`, title `0xb07`). Each keeps its own 13 stock rows and monochrome submenus. Q retains 19 stock choices. The hardware LUT feature adds three looks to every route and a fourth with `--cube` or `--sd-cube`. NATURAL and NATURAL REPRO are chosen in COLOUR PIPELINE and in the RAW CONVERSION list. Settings shares its entries with My Menu within each group. Movie Optimized Control shares the movie Fn entries.

The latest color selection controls one shared LUT stage. Choosing a stock film or monochrome filter clears the custom look and Open Log. Movie filters use groups `456` and `457`, while stills use `452` and `453`. The [ARM tests](../tests/arm_movie_films.h) exercise both selection orders and the return to stock. With `--stock-ram`, the [table checks](../tests/check_movie_films.py) verify original rows, shared pointers and restore data on both slots. The stock movie output settings still determine whether the I.Q. picker is available.

### Measurement and localization

The stock language banks start at flash offset `0x1e80000` after the DAT prefix. Each spans `0x40000` bytes and uses pointers relative to the runtime base `0x008a0000`. The 8-byte directory entries point to 12-byte line records with UTF-16LE text, scales and an attribute word. The report resolves 463 referenced IDs in 35 banks. Use `--language ja` to limit the output to English and Japanese. Private-use symbols are shown as bracketed codes. The JSON preserves the original code points.

Firmware routines `0x03fcbd94` and `0x03fcbdfc` map byte-range characters to U+E100 plus the character. Those glyphs are a fixed-pitch face, 20 units each. Stock message text uses the plain code points, a proportional face. [One hook](../features.py) on `0x03fcbd94` keeps custom labels at their plain code points, so they match the stock rows beside them. Every other string converts as before. Stock measurement at `0x03fd1b00` takes the maximum measured line width and accumulates the line step from `0x001e0000 + 10 × id + 8`. A resource's stored width differs from the measured ink width. [Custom measurement](../payload/src/pro_ui_font_icons.c) adds up letter widths that [the patcher reads from your firmware file](../packer/font_widths.py), and uses 48 per line, over at most 64 bytes. A label wider than 400 units is drawn narrower to fit, through the line scale at `0x03fd18fc`. The report checks the same widths: 180 units for a value, 150 in a compact field and 500 for a row, which is drawn at 80 percent. Film caption height has a separate 48-unit minimum before 20 units of padding. The longest linked ASCII label is 19 bytes. A successful conversion does not prove that a label fits.

For direct reuse, match equivalent meanings and field roles. For example, I.Q. ON/OFF uses `0x426/0x427` for compact values and `0x428/0x429` for expanded rows. Screen uses `0xaaf/0xab0` and `0xaad/0xaae` in its large-indicator popup. Touch uses `0xb78/0xb79` and `0xb7a/0xb7b`. These IDs carry different dimensions even when their English strings are identical. Custom ASCII stays fixed when the camera language changes.

## Text outside the menu tables

| Surface | Live text and source |
|---|---|
| Film | [Picker artwork](../payload/src/pro_ui_font_icons.c) and [REC and INFO masks](../payload/src/pro_osd_abgr_hook.c) use RA, FC, W+, 3D, NA, NR. The latter are packed 4-bit masks, independent of the C strings. |
| Live subject badge | [kAiLabels](../payload/src/pro_osd_abgr_hook.c) uses HUMAN / EYE, BIRD, ANIMAL, VEHICLE. FILE MISSING means that no usable file is on the cards. In HUMAN / EYE it appears only with PEOPLE FINDER on, and stock then works alone. NOT RUNNING, also only there, means that our detector is not working for another reason: the camera makes no face passes, a card call failed, or it has waited more than 5 seconds. SECOND LOOK in AF/MF SETTING does not change the badge. It works with ANIMAL and VEHICLE files that hold the numbers for two looks. The setting rows add EXPERIMENTAL to BIRD, ANIMAL and VEHICLE. Each needs its model file on a card, otherwise the badge shows FILE MISSING. Mode zero clears the badge. Use item value minus `0x20` because picker order differs. |
| Focus and playback | [Live focus](../payload/src/pro_osd_abgr_hook.c) draws `IN FOCUS`, `FOCUSING` or `MF ASSIST`. [Playback](../payload/src/pro_playback_fs_accel.c) draws EYE, MF, ZONE or AF. Both use [one text routine](../payload/src/pro_overlay_text.h) and the roles in [DESIGN_SYSTEM.md](DESIGN_SYSTEM.md). |
| Drive and framing | [Horizon](../payload/src/pro_osd_abgr_hook.c) uses GND2S, GND4S, GND8S, GND4H, GND8H. [Surround View](../payload/src/pro_surround_crop.c) draws guides without a second caption. |
| Recording | [Timecode](../payload/src/pro_timecode_sync.c) supplies HH:MM:SS:FF, with a semicolon before drop-frame digits. The live overlay labels it TC or LTC. The top LCD shows TC and uses colons. |
| Rear telemetry | [Level HUD](../payload/src/pro_telemetry_level_hud.c) formats battery percentage, PD, AC, PWB and BAT temperatures, R and P angles. The live hook excludes the yaw arc. |
| Top LCD | [Display code](../payload/src/pro_toplcd_hud.c) mixes ROM glyphs for supported larger text and a 5 × 7 fallback. It draws battery percentage, AC or charge indication, PWB, BAT, COLOR, LVL or R/P and the movie TC. Our films show RA, FC, W+, 3D, NA and NR. The name of a stock film is read from stock's own lists at run time, up to 6 letters. A black and white filter adds +R, +Y or +G. Four films without a short name there show PRO ST, PRO HI, C NEG and N NEG. Monitor and log modes also use MON, CUBE, ACES, LOG14, LOG15, HLG, LOG12, PARAM, USER. |
| Fn1 | [fn1_handle](../payload/src/pro_fn_bulb_snap.c) invokes the screenshot action or changes theme, starlight or surround settings. It does not draw the generic dispatcher’s legacy toast strings. The host top LCD example screens and diagnostic fault displays are also outside the menu inventory. |

For visual acceptance, compare the selected and unselected row, the open popup and the committed right column against the same stock screen. Repeat for still/movie, Fn, My Menu, Q, REC, INFO, playback and the top LCD where applicable. Check a second language, the red theme and both LCD and EVF sizes. This trace establishes data and code paths. Actual font rasterization, clipping, camera-state visibility and refresh still need screen captures.

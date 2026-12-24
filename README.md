# GFX100SFirmwarePatch

Experimental extra features for the Fujifilm GFX100S with firmware 2.13. The camera starts them from an SD card. You build the two card files on your own computer from your own copy of the official firmware.

> **0.2 is a test release for people who want to try things and report bugs.** Do not use it for pictures you cannot repeat. Most features have only been tested in simulation, not on a camera.

**The public build of 0.2 has never started on a camera.** It was published on 24 December 2026, before that first start, on purpose and not by oversight. A test build made from exactly the same source, with extra diagnostics, ran on one GFX100S on 23 December 2026. The features below still need testing.

## Before you try it

**The new features are off when the camera starts.** You switch them on one at a time in the menus. Some speed-ups to the camera's own code are always active. So is one change to power saving: while a computer is connected by USB, the camera's screen power saving is skipped. This comes from reading the code. The new BACK in the menus is always active too. Only some of the lists have been tried on a camera. So is the photo behind STORING when you press PLAY right after a single photo with Clarity on. So are two fixes in Playback, for a clip that doesn't open and for clips that the camera can't play. Only tested in simulation, not yet tried on a camera.

**Choices in the new menus are not saved.** Every start loads the starting values from the card again, so your choices are gone after you switch off or take the battery out. The camera's own settings are kept, except where you choose one of our rows in a Fujifilm list. The camera then stores a setting of its own in place of the one you had: one of two standard films, named in the next paragraph, for REALA ACE, FORTE CHROME, WARM NEG+ or USER .CUBE outside C1 to C6, DR400 for DR800, D RANGE PRIORITY OFF for AREA OPTIMAL, SMOOTH SKIN EFFECT STRONG for PRO, and 16:9 for a 4:3 movie size. If you choose 3840 x 2880 while 25p or faster is set, the frame rate changes to 23.98p. The old rate comes back when you choose another size, but not if you switch the camera off first. LIVE ND and STAR TRAILS set the drive mode to STILL IMAGE, and HDR MERGE sets it to AE BKT. These stay after you go back to Fujifilm's firmware, so check them. This comes from the code and from simulation. It has not been checked on a camera.

**Added films outside C1 to C6 change a setting of the camera.** With the mode dial on P, S, A or M, the camera stores one film of its own for photos and one for movies. Choosing REALA ACE, FORTE CHROME, WARM NEG+ or a LUT of your own under FILM SIMULATION replaces the film stored there with PROVIA or ASTIA; to get your film back, choose it again. After you switch off and on, the camera uses that film. COLOUR PIPELINE does not change the stored film. In C1 to C6 the stored film stays as it is. Each position remembers its added film until you switch the camera off. Seen in simulation. Not yet tried on a camera.

**Nothing is written to the camera's internal flash.** The changes live in memory. The build stops if any change would write to flash or to the camera's saved settings area. The camera still saves its own normal settings as usual.

**What can go wrong**

- The camera can freeze, stay dark or keep showing STORING. This has happened. Taking the battery out cleared it.
- A picture or movie can be damaged or missing. Files already on the card are at risk too, so use an empty card and keep backups.
- The temperature warning can come on. On our camera it came once after about 50 minutes, mostly idle, and once after about 15 minutes, because the camera had only been off for 5. On 23 December 2026 the yellow temperature icon came on right after a clip at 3840 x 2880, and the red one about half an hour later, after hours of tests. The cause is not known, see [Known issues](#known-issues). When the red one comes on, switch the camera off and let it cool, for at least 20 minutes.
- Simulation cannot check heat, sensor timing, real card speed or how a picture looks.

### Going back to the normal camera

1. Switch the camera off. If it does not react, take the battery out.
2. Delete both `ffinit.bin` and `ffboot.bin` from the card in slot 1, or use another card. Never leave only one of them: the camera can then stay dark.
3. Take the battery out for ten seconds, put it back and switch on.

If the screen stays dark, or a red lamp stays on, take the battery out, delete both files and start again.

This brings back Fujifilm's firmware, but not the settings that our choices replaced. Those stay replaced until you change them.

Check your film simulation, dynamic range, D range priority, smooth skin effect, drive mode, shutter type, movie size and frame rate. Our added choices can replace some of them with ordinary Fujifilm settings. In C1 to C6 your film simulation stays, but check the others there too. NATURAL and NATURAL REPRO never change your film simulation. If you switched on F-LOG for one of our log profiles, it stays on. Switch it off in the movie menu if you don't want it. This comes from the code and from simulation.

4:3 clips stay on the card but show READ ERROR in the camera. The camera can't play RAW and MJPEG clips either, and nobody has tried what it does with them, so take that card out. Copy them to a computer to play them.

## Build it

You need:

- A Mac or Linux computer with **Python 3.10 or newer**. There are no Python packages to install.
- **clang, ld.lld (or rust-lld), llvm-objcopy and llvm-objdump**. If they are not found, add `--toolchain-dir /path/to/llvm/bin`.
- Your own unchanged **`FWUP0026.DAT`** for the GFX100S, firmware 2.13, from Fujifilm's website. SHA-256 `ea997915ac5accc79699392b47909bb29506f66ec8d571e5804dd1fb0408fd12`. No other camera or version works.
- An internet connection the first time.

```bash
# 1. Check your firmware file and get the loader files
python3 patch.py --check /path/to/FWUP0026.DAT

# 2. Build
python3 patch.py --input /path/to/FWUP0026.DAT --profile full --output build/full

# 3. Check the result with a separate program
python3 verify.py build/full
```

Step 1 downloads six small files (10,530 bytes) that we use but do not include. They come from [justjake/fujimod](https://github.com/justjake/fujimod) at a fixed commit. If that address fails, the project's second address, [openfugaku/openfugaku-tools](https://github.com/openfugaku/openfugaku-tools), is tried. Each file must match its expected size and SHA-256, or nothing is saved and the build stops. Already have them? Use `--loader-dir FOLDER`. `--offline` never uses the network. If fujimod ever removes these files, new builds will need a copy that somebody already has.

| Profile | Contents | Leaves out |
|---|---|---|
| `full` | All features of 0.2 | |
| `stills` | Photo features, film looks, screen and menu options | Everything under [Movies](#movies), the audio filter and timecode, the Wi-Fi and USB-C options, DR800, ES SHORT LAG, CLARITY SPEED, PEOPLE FINDER and SECOND LOOK |
| `cinema` | Movie features, film looks, screen and menu options | The 4:3 sizes and RAW movies, the [photo features](#photos) except film looks, the autofocus and subject detection additions, and the Wi-Fi and USB-C options |
| `minimal` | Start from the card, crash protection and core changes | Everything else, including all new menu entries |

`full` is the tested profile, and the only one with the 4:3 sizes and RAW movies. The simulated tests ran only on `full` and on a diagnostic build made from it. `stills`, `cinema` and `minimal` were built and checked with `verify.py`. None of these three has run on a camera.

Then copy `ffinit.bin` and `ffboot.bin` to the top folder of an empty FAT32 or exFAT card, put it in **slot 1**, use a **full battery**, and switch on. Always copy both files from the same build.

Useful options: `--no-quick-boot` to build without the smaller files, `--list-features`, `--features` and `--without` to choose groups, `--cube my.cube` to build your own LUT in (not tried on a camera) and `--flog my.flog` to add your own curve (made with `tools/gen_log_preset.py`, see [Movie profiles](#movie-profiles)). You can also [load a LUT from the card](#luts-and-curves-from-the-card) without building again.

## What has been tested

- **Camera:** it worked on one GFX100S, on an earlier test build with the same feature. 0.2 is a newer build.
- **Partly:** some of it worked on the camera. The rest has only passed simulation.
- **Simulation:** experimental, and off until you choose it. It passes offline tests that run camera code on a computer. It has not been shown to work on a camera.
- **Retest:** experimental, and off until you choose it. It failed on a camera before. It was changed since and passes simulation, but it has not been tried on a camera again.

So far there are only a few test photos and clips, all from one camera. Another camera, lens or card may behave differently.

Please [report what you find](../../issues/new/choose), including things that work.

### Photos

| Feature | Menu | Status |
|---|---|---|
| Normal RAW and JPEG photos with the patch running | | Camera |
| Smaller RAW files (SMALL, FAST) | RAW RECORDING | Partly. FAST files at 14 and 16 bits opened correctly on a computer. |
| Film looks: REALA ACE, FORTE CHROME, WARM NEG+ | FILM SIMULATION | Partly. They changed Live View and movies. Saved JPEGs are not confirmed. |
| Looks: NATURAL, NATURAL REPRO | COLOUR PIPELINE | Simulation. Not yet tried on a camera. For photos only. See [NATURAL and NATURAL REPRO](#natural-and-natural-repro). |
| Your own LUT | CUSTOM 3D LUT, FILM SIMULATION | From the card, as USER .CUBE in FILM SIMULATION: Simulation. Not yet tried on a camera. See [LUTs and curves from the card](#luts-and-curves-from-the-card). Built in with `--cube`: simulation. |
| Pixel Shift with a longer wait | PIXEL SHIFT WAIT | Partly. The 150, 300 and 500 ms waits were measured. GYRO is new in 0.2: all 16 photos were saved, but the camera stood still, so waiting for a moving camera is untested. |
| Low or high gain | DUAL GAIN | Partly. Pictures were saved, but the gain itself was not measured. |
| Finer JPEG, Q99 | JPEG QUALITY | Camera. One photo was saved with a finer quality table than SUPER FINE. |
| Finer JPEG, Q98 | JPEG QUALITY | Simulation. It only improves FINE and NORMAL. |
| DR800 | DYNAMIC RANGE, choice DR800 | Camera. On a camera, in one scene, the DR800 photo was as bright as the DR100 photo, and its RAW file was 0.96 stops darker than with DR400. That is the extra room for highlights. Works with a fixed ISO of 800 or higher, for photos only. See [Known issues](#known-issues). |
| Shorter shutter lag for single photos with the electronic shutter | SHUTTER TYPE, choice ES SHORT LAG | Partly, experimental. On a camera, with the electronic shutter in 16 bit, the time from full press to the end of the shot fell from 385 to 45 milliseconds, two photos each. We have not finished checking those photos for faults, and 14 bit has not been tried. See [Known issues](#known-issues). |
| Ultra HDR JPEG | JPEG QUALITY, choice ULTRA HDR JPEG | Partly. On a camera, with the test form of 0.2-m9, one photo had its brightness map in the JPEG, and with JPEG QUALITY back on OFF the next photo was an ordinary JPEG. An earlier version saved an ordinary JPEG with CLARITY 0. The CLARITY setting of the new photo was not noted, so the fix for that is only proven in simulation. See [Known issues](#known-issues). |
| HLG or PQ .HIF from a RAW, in Playback | RAW CONV. HDR HIF | Retest, experimental. The new version is only tested in simulation, not yet tried on a camera. An earlier version saved no file. See [Known issues](#known-issues). |
| Long exposure from many frames | DRIVE, choice LIVE ND | Partly. On a camera, with build 0.2-m7, the build before the movie-rate fix, LIVE ND 2 in mode M took three photos with one press and merged them in 30 to 35 seconds, in all three tries. In the one series whose RAW files were compared, the third RAW was the average of the first two. LIVE ND 8 was only stopped on purpose, so no finished LIVE ND 8 exists yet. LIVE ND 4 and 16 have only been tested in simulation. One press takes the series and merges it. See [Merging at the press](#merging-at-the-press). |
| Star trails | MULTI EXPOSURE, choice STAR TRAILS | Simulation. Not yet tried on a camera. One press takes the series and merges it. See [Merging at the press](#merging-at-the-press). |
| Two-shot dynamic range merge | BKT, choice HDR MERGE | Partly. On a camera, with build 0.2-m7, the build before the movie-rate fix, one press with HDR MERGE took a bracket of three photos, and the camera reported it as merged, in all three tries. Whether the merged picture is right has not been checked yet. One press takes the bracket and merges it. See [Merging at the press](#merging-at-the-press). |
| Next photo while Clarity is still working | CLARITY SPEED, choice AHEAD | Simulation. Not yet tried on a camera. Clarity itself takes as long as before. See [Known issues](#known-issues). |
| Graduated filter | LIVE GND | Partly. On a camera, single photos had a smooth gradient and clean colors, even at the strongest setting. In an earlier version, photos in series were damaged. 0.2 has a fix for series. With the test form of 0.2-m9 the filter ran on a camera, but the pictures could not be judged. So it is not proven to work in 0.2, and not proven broken. See [Known issues](#known-issues). |
| Shadow lift, skin smoothing, recipes, adapted lenses | IMAGE QUALITY menu | Simulation |
| Faster preview when converting a RAW | RAW CONV. PREVIEW | Simulation. Time saved is not measured. |
| Snap focus, 12-bit burst, pre-shot | SHOOTING and AF/MF menus | Simulation |
| Bulb timer | BULB TIMER | Simulation. See [Known issues](#known-issues). |
| Long bulb, release when level | BULB TIMER, RELEASE WHEN LEVEL | Simulation, incomplete |

With Live GND or HDR JPEG on, wait until the camera has finished saving before you change to movie mode.

### Movies

| Feature | Menu | Status |
|---|---|---|
| Log profiles on top of the camera's F-LOG | OPENLOG / HLG | Simulation. Not yet tried on a camera. Only the earlier flat profiles were recorded on a camera. See [Movie profiles](#movie-profiles). |
| 50 and 75 Mb/s | MOVIE MODE | Camera, short takes |
| 500 Mb/s in UHD, 24p and 29.97p | MOVIE MODE | Camera. A clip of 60 seconds at 29.97p had all of its 1,800 frames. Short clips reached 499 to 503 Mb/s. Needs a very fast card. |
| 500 Mb/s in other sizes and rates, 600 and 720 Mb/s outside Full HD | MOVIE MODE | Simulation. High-speed movie keeps the camera's own bitrates. Needs a very fast card. |
| 600 and 720 Mb/s in Full HD | MOVIE MODE | Partly, experimental. Upper targets, not proven: two short clips reached about 195 Mb/s. Uses a larger buffer than the camera does. |
| 4:3 at 2880 x 2160, 23.98, 24, 25 and 29.97p | MOVIE MODE | Partly. On a camera, an earlier build recorded 2880 x 2160 chosen in the menu, 11 seconds each at 23.98p and 29.97p, with all 264 and 330 frames. With build 0.2-m7, the build before the movie-rate fix, 10 seconds at 23.98p had all 240 frames, but a recording at 29.97p could not be stopped, and the clip was lost. With the fix, in build 0.2-m8, 11 seconds each at 23.98p and 29.97p ended normally, with all 264 and 330 frames. So did 10 seconds at 23.98p and 11 seconds at 29.97p with build 0.2-m9, with all 240 and 330 frames, and three clips of 10 seconds at 24p, with all 240 frames each. 25p was only recorded with the size loaded over USB. Playing these clips in the camera has a row of its own below. See [Known issues](#known-issues). |
| 4:3 at 3840 x 2880, 23.98 and 24p | MOVIE MODE | Partly. On a camera, with the test form of 0.2-m9, three short clips were recorded, all at 23.98p, Long GOP and 100 Mb/s: two in H.264, 3 and 4 seconds, and one in H.265, 5 seconds. The two H.264 clips were decoded completely on a computer, all 72 and 96 pictures, with no fault seen in the lower quarter. The H.265 clip has all 120 pictures by its header. The first 67 were decoded, with no fault seen, and the other 53 have not been checked. 24p has only been tested in simulation. The camera can't play these files. |
| MJPEG in Full HD, up to 29.97p | FILE FORMAT, choice MJPEG | Retest, experimental. The new version is only tested in simulation, not yet tried on a camera. The camera can't play these clips. See [Known issues](#known-issues). |
| RAW 2.3K movies, 2304 x 1296 from the middle of the picture, 23.98 to 29.97p | FILE FORMAT, choice RAW 2.3K | Partly, experimental. On a camera, one clip of 5 seconds at 23.98p was recorded at about 37 MB/s, and all 120 frames are in the file. By the numbers they match a RAW photo of the same scene. Converted frames were looked at as pictures on 23 December 2026: a natural picture, no faults seen at 200 percent. Nobody has tried them in an editing program. 24, 25 and 29.97p, RAW 3K and RAW 4K have only been tested in simulation. See [RAW movies](#raw-movies). |
| RAW 3K movies, 3072 x 1728 from the middle, 23.98 to 29.97p | FILE FORMAT, choice RAW 3K | Simulation, experimental. See [RAW movies](#raw-movies). |
| RAW 4K movies, 3840 x 2166, 23.98, 24 and 25p | FILE FORMAT, choice RAW 4K | Simulation, experimental. See [RAW movies](#raw-movies). |
| Playing 2880 x 2160 clips in the camera | | Partly. It worked with a temporary change loaded over USB. The version in 0.2 is tested in simulation only. |
| Timecode | LTC RECORDING | Partly. The modes switch on and off on a camera. The recorded sound has not been checked. |
| Shutter angle, synchro scan, audio filter | MOVIE and AUDIO menus | Simulation |

### Focus, screen and connection

| Feature | Menu | Status |
|---|---|---|
| New menu entries and icons | | Partly. They open and close. With the test forms of 0.2-m7, 0.2-m8 and 0.2-m9, a camera held all added rows at their places, read over USB. Nobody has judged how they look. |
| Bird detection | SUBJECT DETECTION | Simulation, experimental. See [Bird detection](#bird-detection). |
| Animal and vehicle detection | SUBJECT DETECTION | Simulation, experimental. See [Animal and vehicle detection](#animal-and-vehicle-detection). |
| A second, closer look for ANIMAL and VEHICLE | SECOND LOOK | Simulation, experimental. See [Animal and vehicle detection](#animal-and-vehicle-detection). |
| Faces that the camera does not find | PEOPLE FINDER | Simulation, experimental. Not yet tried on a camera. See [PEOPLE FINDER](#people-finder). |
| Eye search retry, eye choice, focus sweep options | AF/MF | Partly. They ran on a camera without a fault, but nobody has shown yet that focus gets better. A shorter sweep was not clearly faster. |
| Frame guides | SURROUND VIEW | Retest. The earlier version disappeared after SET UP. |
| Scopes, zoom window, desqueeze, keystone, camera shake and level guides | SCREEN SET-UP, MOVIE and AF/MF menus | Simulation |
| False color and exposure zones on the screen | CINEMA SCOPES | Partly, approximate. They ran without a fault, the colors were not judged. |
| Arrows and focus confirmation for manual focus | MF 3-ARROW GUIDE and MF ASSIST menus | Simulation |
| Focus point shown in Playback | FOCUS POINT DISP. | Simulation |
| Battery, temperature and level on the screen or the top display | LEVEL / STATUS, SUB MONITOR DISP. | Simulation, incomplete |
| Dark and night colours for the menus | DARK MENU, choice STARLIGHT MODE | Simulation |
| Colour profiles for the screen | DISPLAY PROFILE | Simulation. See [Known issues](#known-issues). |
| Screen at 60 or 59.94 Hz in Live View, for photos only | LCD REFRESH (Hz) | Partly. It ran without a fault, the picture was not judged. See [Known issues](#known-issues). |
| Screenshot, theme or frame guides on Fn1 | Fn1 SHORTCUT | Simulation. See [Known issues](#known-issues). |
| Touch in the menus | TOUCH IN MENUS, in the touch screen setting menu. Off by default | Partly, experimental. On a camera, an earlier version was slow and ignored taps on values. The faster version in 0.2 is not yet tried on a camera. See [Touch in the menus](#touch-in-the-menus). |
| Sensor cleaning that runs twice | SENSOR CLEAN 2X | Simulation |
| Faster USB copy | USB-C MODE | Simulation. An earlier version brought no gain. |

### Not in 0.2

Recording to a USB-C drive, 120p, pre-capture at 30 pictures a second and flash with the electronic shutter.

Focus Stack is not in 0.2. In a test on a computer it refused a real series of photos.

Full HD at 75p is not in 0.2. On 23 December 2026, on a camera with a test build, moving the cursor onto 75P in the list of frame rates for Full HD restarted Live View with our sensor settings for 75p. That restart never finished, and the menu no longer took any key. In simulation the restart always finishes, so no test had shown it. The row stays out until the right settings are found.

**Coming from 0.1.0:** Full HD at 75p is gone from the menus. A setting made there reads as off. SOFT SLEEP and AUTO AI SUBJECT are gone too. If you had set REAR LCD REFRESH to 60 or 59.94 Hz, take the battery out for a moment before the first start of 0.2. SMOKED SLATE THEME is now called DARK MENU. IBIS STABILITY is now called SHAKE METER. TOUCH IN MENUS now starts as OFF and has new code. In tests of the 0.1.0 code, a quick second tap could reach Live View, a tap could act on the list behind the FORMAT question, a flick to the left counted as OK, and some taps hit the row beside.

### Reading the new menu rows

- **Greyed rows:** a new setting that can't work with another one that is on is greyed, and its row names the other one. For example, SYNCHRO SCAN shows ANGLE while SHUTTER ANGLE is on. Switch that one off first.
- **CUSTOM 3D LUT and OPENLOG / HLG replace each other.** Neither is greyed. The one that is off shows LOG ON or LOOK.
- **Shared rows:** the long exposures of 20, 40 and 60 minutes are in BULB TIMER.

### NATURAL and NATURAL REPRO

These are complete looks of their own, always based on the camera's standard film simulation. They are for photos only. **Not yet tried on a camera.** This is what simulation and the code show.

- **Where:** COLOUR PIPELINE, right below FILM SIMULATION in the image quality menu. Choose STOCK, NATURAL or NATURAL REPRO. They are no longer in the list of film simulations. While one is on, FILM SIMULATION is greyed and shows its name. STOCK brings back the film you had.
- **Film simulation bracketing:** while either look is on, all three photos come out the same, in that look. Set COLOUR PIPELINE to STOCK before bracketing.
- **RAW conversion in the camera:** the film you choose for the conversion always counts. Both looks are in that list too.
- **Custom settings:** each of the positions C1 to C6 remembers its own added look until you switch the camera off. The film stored in the position stays as it is.
- **File information:** photos taken with either look carry the name of the standard film simulation.

### Merging at the press

Experimental. On a camera, with build 0.2-m7, the build before the movie-rate fix, LIVE ND 2 in mode M took three photos with one press and merged them in 30 to 35 seconds, in all three tries. In the one series whose RAW files were compared, the third RAW was the average of the first two. LIVE ND 8 was only stopped on purpose, so no finished LIVE ND 8 exists yet. LIVE ND 4 and 16 have only been tested in simulation. One press with HDR MERGE took a bracket of three photos, and the camera reported it as merged, in all three tries. Whether the HDR MERGE picture is right has not been checked yet. STAR TRAILS has only been tested in simulation.

One press takes a series of photos. The camera then reads them back from the card and merges them into the last photo, as RAF and JPEG.

| Mode | Menu | Photos on the card | What the last photo holds |
|---|---|---|---|
| LIVE ND 2, 4, 8, 16 | DRIVE, after MULTI EXPOSURE | that number and one more | The average, like one long exposure |
| STAR TRAILS 4, 8, 16 | DRIVE, MULTI EXPOSURE | that number and one more | The brightest value of each point |
| HDR MERGE | DRIVE, BKT | 3, the bracket | The first two photos merged. The third exposure itself is lost |

1. Set RAW RECORDING to UNCOMPRESSED and put the camera on a tripod. Each RAW takes up to about 207 MB.
2. For LIVE ND and STAR TRAILS choose the electronic shutter, mode M and a fixed ISO. For HDR MERGE set AE BKT SETTING to 3 frames and CONTINUOUS. If you open Playback or a card door between the half and the full press, HDR MERGE is off for that press and you get an ordinary bracket.
3. Choose the mode, close the menu and press the shutter button once. The camera takes the rest by itself.
4. Wait until the screen says that the photos are merged and the card light is off.

- **Same exposure:** LIVE ND and STAR TRAILS merge only when every photo has the same shutter speed, aperture and ISO. Use mode M with a fixed ISO. In P, S or A, or with AUTO ISO, the camera may change the exposure between photos. It then says PHOTOS DO NOT MATCH and makes no merged picture. This happened on a camera in mode A, where the shutter speed changed from 1/45 to 1/42 second. The photos already taken stay on the card. We plan a later version that keeps the exposure the same for the whole series.
- **Bracket setting:** HDR MERGE works only with AE BKT SETTING on 3 frames and CONTINUOUS. With one photo per press, the camera shows HDR MERGE NOT READY, and each press takes one ordinary bracket photo that is not merged. This is a known fault: the press should be refused. A fix is planned for after 0.2.
- **Live View shows no effect.** The viewfinder and screen look as without the mode.
- **To stop,** press the shutter button halfway or press PLAY. A photo that has already begun is still finished and saved. The power switch, the card door, a low battery or heat stop it too. The last photo then stays an ordinary one. On a camera, PLAY ended LIVE ND 8 at its third photo, and a half press ended a merge. A full press, held down, stops the series too. The half press during the photos and the full press were each tried once on a camera, on 23 December 2026 with the test form of 0.2-m9 and button presses sent over USB, both at the fourth photo of LIVE ND 8: no further photo was taken and nothing was merged.
- **Your other photos** are only read, never changed. The last photo is the one that is rewritten. If writing fails in the middle, that one is partly overwritten.
- **Time:** a whole merge has no time limit. On a camera, merging LIVE ND 2 took 30 to 35 seconds. More photos take longer. LIVE ND 16 reads about 3.3 GB back from the card, and nobody has measured how long that takes.
- **HDR MERGE looks dark:** the result keeps the brightness of the darker photo. Raise it in a RAW editor. Merging refuses if the light or the scene changed between the two photos. In tests on a computer, colors could be slightly off in the darkest areas.
- **STAR TRAILS** keeps the brightest noise too, so dark areas get brighter, above all at high ISO.
- **What you may see:** pauses between the photos show up as gaps in moving lights or as steps in moving water. The photos are not aligned.
- **The mode dial:** leave it alone during a series. The camera does not check it. If the exposure changes between two photos, it does not merge them, and your photos stay as they were taken. The mode itself stays on, also in C1 to C6 and after movie mode.
- **With slow autofocus,** the first photo can come up to 15 seconds late, even after you let go of the button.
- **To turn it off,** choose another drive mode. There is no OFF. In simulation our mode is off after a restart, but the camera's own drive mode stays where our mode put it: STILL IMAGE after LIVE ND and STAR TRAILS, AE BKT after HDR MERGE. After HDR MERGE the next press then takes a bracket that is not merged. Nobody has tried on a camera whether a mode is still on after sleep or auto power off, so check DRIVE.
- **If nothing was merged,** a complete series without a result can still be merged in Playback: open its first photo and start RAW CONVERSION. This only works for the last series.

### RAW movies

Experimental. RAW 2.3K was recorded once on a camera, for 5 seconds at 23.98p, with an earlier build. RAW 3K, RAW 4K and the other rates were tested in simulation only.

| Choice in FILE FORMAT | Picture | Rates | Card by calculation | One minute as DNG at 24p |
|---|---|---|---|---|
| RAW 4K | 3840 x 2166, almost the full width | 23.98, 24, 25p | V90 | 24 GB |
| RAW 3K | 3072 x 1728 from the middle | 23.98 to 29.97p | V60 | 15 GB |
| RAW 2.3K | 2304 x 1296 from the middle | 23.98 to 29.97p | V60 | 8.6 GB |

- **What it is:** an ordinary .MOV file whose picture track holds one Fujifilm compressed RAW picture for each frame, with 24-bit, 48 kHz sound. The compression loses some detail. It is not one of the common RAW movie formats, and no player or editor opens it.
- **To use it:** `python3 tools/movie_raw.py CLIP.MOV FOLDER` writes one DNG file for each frame and the sound as WAV. It needs the Python packages rawpy and NumPy. The files were read back with LibRaw and macOS only. Frames of the one RAW 2.3K clip were converted and looked at as pictures on 23 December 2026: a natural picture, no faults seen at 200 percent. Nobody has tried them in an editing program.
- **Not in the file:** white balance, ISO and shutter speed. Film simulation, noise reduction and sharpening have no effect on it.
- **Exposure:** RAW 4K and RAW 3K lose more in deep shadows than RAW 2.3K. Expose as bright as the highlights allow.

More in [docs/MOVIE_RAW.md](docs/MOVIE_RAW.md).

### Movie profiles

The profiles in OPENLOG / HLG are experimental. ACEScct, OpenLog-12, OpenLog-14, OpenLog-15, Parametric CineLog and USER .FLOG now work on top of the camera's own F-LOG. For the best quality, use the camera's own F-Log and convert it on a computer.

- **How they work:** they need the camera's own F-LOG. Until it is on, the row says NO F-LOG and they do nothing. They replace F-Log's curve, and its color matrix where the profile has one of its own. They hold no more dynamic range than F-Log. The only gain is that the clip already has the curve you want. The flat look that these profiles gave with a film simulation in 0.1.0 is gone.
- **HLG is different:** it works with a film simulation, not with F-LOG, and is not real HLG. For real HLG use the camera's own.
- **What the camera tests show:** short clips with an earlier version of these profiles were recorded and decoded without errors. This version is different. Only tested in simulation, not yet tried on a camera.
- **HLG clips carry an HLG tag.** Players and editing programs treat them as real HLG, so they will look wrong there.
- **Labels in an editor:** Clips made with ACEScct, OpenLog-12, OpenLog-14, OpenLog-15, Parametric CineLog or USER .FLOG carry the camera's own F-Log label, not one of their own. Choose the profile's curve by hand in your editor. The colors are F-Log's, which means Rec.2020, or the profile's own. The Rec.709 primaries in the label are wrong for them, the Rec.601 matrix is right. The color label of clips from our HLG profile doesn't match the picture. If your editor allows it, override the clip to Rec.709 primaries and gamma with the Rec.601 matrix. If it has only one setting for all, choose Rec.709. This comes from the firmware code and one test clip, and has not been checked in an editor.
- **USER .FLOG** is your own curve from the card. See [LUTs and curves from the card](#luts-and-curves-from-the-card).
- **Highlights:** The numbers in the names OpenLog-12, -14 and -15 are only names. They do not say how much dynamic range a clip holds.

### LUTs and curves from the card

**Only tested in simulation, not yet tried on a camera.** So far only simulated card files were loaded.

- **LUT:** put `USER.CUB` or `USER.CUBE` in a folder named `LUTS`, with 16 to 65 points a side and at most 8 MiB. Then choose USER .CUBE in FILM SIMULATION.
- **Log curve:** make a `.flog` formula file with `tools/gen_log_preset.py`, put it in a folder named `LOG`, turn on the camera's F-LOG and choose USER .FLOG in OPENLOG / HLG.
- The menu shows LOADING while the file is read. The old look stays until the new one is complete. If a file can't be used, the row says why, for example NO FILE, BAD FILE or BUSY.
- Reading stops when you switch off, open Playback, record a clip or take out the card.
- BUSY that doesn't go away means that the card gave no answer. Switch the camera off and on.

### Touch in the menus

Experimental. On a camera, an earlier version was slow and ignored taps on values. The faster version in 0.2 is not yet tried on a camera. TOUCH IN MENUS is in SET UP, BUTTON/DIAL SETTING, TOUCH SCREEN SETTING. Choices: OFF, TAP + SCROLL and TAP ONLY.

- **Tap a row** to mark it. Tap the marked row to open it. Two quick taps do both.
- **Tap a value** in an open list to set it. The list closes, as with OK.
- **Tap beside the list** to leave it, like BACK. The old value stays. With TAP + SCROLL, a swipe to the right does the same.
- **Drag** up or down to move the mark, or flick for the next page. With TAP ONLY this does nothing.
- **Tap a tab** to open it. If SET UP lies between, it stops there and needs a second tap, also to and from MY MENU.
- **MY MENU:** a tap on a value or a film sets it and returns to MY MENU. A tap beside the list is BACK. Grey rows and empty places do nothing.
- **Keys only:** number and slider lists such as volumes, ZEBRA LEVEL and INTERVAL, LANGUAGE, DATE/TIME, the filter wheels of the black-and-white films, FORMAT, RESET, every question before something is removed or saved, and the playback lists that act on pictures, such as ERASE, PROTECT and RESIZE. The Q menu keeps Fujifilm's own touch.
- **Not tried:** EDIT/CHECK of the custom settings for movies, two lists in EDIT/CHECK for photos, and one row that is on the third photo page and the first movie page have not been tried by touch, not even in simulation. Never tried anywhere: taking out a card, opening the card door, switching off or sleep while a list opened by touch is on the screen.
- Nobody has measured how fast the menu follows on the screen.

### Bird detection

Experimental. **Not yet tried on a camera.**

Get `BIRD.GSC` from the files of this [release](../../releases) and copy it to a folder named `MODELS` on the card. Then open SUBJECT DETECTION in AF/MF SETTING, choose FACE DETECTION ON, and then BIRD. HUMAN, ANIMAL, BIRD and VEHICLE are grey until FACE DETECTION is ON. If the badge says FILE MISSING and you then put in a card with the model file, choose the subject again, because the camera does not search again by itself. If FACE DETECTION ON/OFF is on a function button, each press moves one step through ON, HUMAN / EYE, ANIMAL, BIRD, VEHICLE and OFF, so turning detection off from ON takes five presses, and turning it on from OFF takes one.

Expect many misses, above all in Live View. In computer tests it found about 4 in 10 birds in photos: 38 percent of 1,494 species photos and 40 percent of 1,672 Open Images photos with birds. It gave a false signal on 1.5 percent of 1,500 photos labelled as having no bird. In four short bird videos (280 frames) it found none. Neither the detection nor autofocus on the subject has been tested on a camera. Autofocus only gets a target after two detections in a row agree. BIRD can still lock focus onto something that is not a bird, so check your pictures.

Hold the shutter button halfway for at least a second. A short press ends before the detection can answer.

### PEOPLE FINDER

Experimental, and off after every start. **Only tested in simulation, not yet tried on a camera.**

When the camera finds no face, two small networks of our own can look for faces and eyes.

1. Copy `PEOPLE.GSC` and `EYE.GSC` from this [release](../../releases) to a folder named `MODELS` on the card.
2. Unplug the USB cable. The files are not read while a computer is connected.
3. In AF/MF SETTING, choose HUMAN / EYE in SUBJECT DETECTION and switch PEOPLE FINDER on.

Our networks only help after the camera has found no face for 0.7 seconds, and autofocus gets a target after two detections in a row agree. As soon as the camera finds a face, its own choice takes over.

In a single look at our public test photos, on a computer, they found 29 percent of 2,208 marked faces, many of them tiny, and 59 percent of the large ones, at least a quarter of the picture wide. They saw a face that isn't there in 5 of 1,100 photos without people. So expect many misses, above all with heads turned to the side. We have never compared them with the camera's own face detection. A false face can still pull the focus, so check your pictures. The networks do not recognise anyone.

- **FILE MISSING:** a file is missing, damaged or could not be read. Both files are needed. The camera's own face detection keeps working. If you changed the card, switch PEOPLE FINDER off, go back to Live View for a moment, and switch it on again.
- **NOT RUNNING:** our networks are not working for another reason, for example because a computer was connected or the card was busy before the files were loaded. The camera's own face detection keeps working. Unplug the cable and wait a moment. If it stays, restart the camera and switch PEOPLE FINDER on again.

### Animal and vehicle detection

Experimental. **Only tested in simulation, not yet tried on a camera.** Copy `ANIMAL.GSC` and `VEHICLE.GSC` from the same [release](../../releases) to the folder `MODELS`, and choose ANIMAL or VEHICLE in SUBJECT DETECTION. ANIMAL and VEHICLE are off by default. In our test photos, ANIMAL found about four in ten animals in a single look. VEHICLE found about six in ten vehicles: cars about eight in ten, aircraft about three in ten, bicycles and motorcycles about two in ten. Fewer than one in a hundred photos without the subject gave a false detection. Subjects that fill less than 3% of the picture are practically never found, so get close or zoom in. Both models were trained only on Open Images V7.

**SECOND LOOK**, in AF/MF SETTING, is off after every start. When ANIMAL or VEHICLE finds nothing at first, the camera looks once more at a part of the picture around the AF box. On the photos we used for tuning, on a computer, ANIMAL then found 41.5 instead of 32.7 percent, with 22 instead of 14 false signals in 1,467 photos. VEHICLE found 63.0 instead of 58.3 percent, with 33 instead of 21 in 2,161. These are not the final test photos of the numbers above. Tested in simulation only, not on a camera.

## Known issues

- **Added films outside C1 to C6** replace the film that the camera has stored. See [Before you try it](#before-you-try-it).
- **Photos right after choosing a film look:** a photo taken within a moment of choosing a film look, or a custom setting that uses one, can have wrong colours in the JPEG. The RAW is not affected. Found by reading the code, not seen on a camera or in a replay.
- **OK and BACK:** a choice takes effect while you scroll, not only when you press OK. If you leave a list with BACK, your old choice comes back. This works in our own lists and in DYNAMIC RANGE, D RANGE PRIORITY, SMOOTH SKIN EFFECT, RAW RECORDING, SUBJECT DETECTION, MF ASSIST and MOVIE MODE, when you open them from the menu. In DYNAMIC RANGE, D RANGE PRIORITY, SMOOTH SKIN EFFECT and SUBJECT DETECTION it also works when you open the list with a function button. In the lists of the Q menu it works too. Only BACK does this. OK, LEFT, RIGHT, PLAY and a half-press of the shutter button keep the new choice, and so does closing the menu. In lists with several columns, BACK only takes back the column you are in. If you turn the mode dial while the list is open, or another of our settings changes in the meantime, the new choice stays. If a recipe or LUT file on the card has changed and you scroll past CARD, BACK brings back the choice, but not the old contents of the file. On a camera, BACK worked in DYNAMIC RANGE, D RANGE PRIORITY, SMOOTH SKIN EFFECT, SHUTTER TYPE, SUBJECT DETECTION, MF ASSIST, JPEG QUALITY, LEVEL / STATUS and DRIVE, and with an earlier version in Fn1 SHORTCUT, SURROUND VIEW, SNAP FOCUS and DUAL GAIN. The other lists, the Q menu and the lists on function buttons are not yet tried on a camera.
- **OK on a grey choice:** some of our lists have free and grey choices side by side, such as OPENLOG / HLG with F-LOG off, or FILE FORMAT when RAW is grey. If the cursor passes a free choice and you press OK on a grey one, the free choice that you passed stays on, not the one you had before. BACK brings the old choice back. Look at the row before you record. Found in simulation, not fixed in 0.2.
- **FILM SIMULATION and BACK:** the list keeps the highlighted film, as the original firmware does. Look at the setting before you take pictures.
- **SUBJECT DETECTION:** RIGHT on FACE ON opens the list for the eyes and already chooses FACE ON. BACK after that doesn't bring back BIRD or another subject. Found in simulation.
- **Film simulations, log profiles and CUSTOM 3D LUT turn each other off,** even if you only scroll past them. If you leave the list of log profiles or CUSTOM 3D LUT with BACK, the old state comes back. In FILM SIMULATION it does not. Check the rows before you record.
- **Live GND:** let the camera finish saving before you open Playback or change mode. If the memory changes while the filter is running, the filter stops, and the photo can show a visible edge. With LIVE GND on, wait until your photos are saved and the card light is off before you switch the camera off or take out the battery. The filter works in single shooting, in continuous shooting, in exposure brackets and in focus brackets, with 16-bit and 14-bit RAW. In film simulation brackets and other brackets, and with 12 BIT or PRE 12 when the electronic shutter takes a series, photos are saved without it. Interval shooting has not been checked. Saving a series takes longer with the filter. On a camera, single photos had a smooth gradient and clean colors, even at the strongest setting. In an earlier version, photos taken in series were damaged: black at the top and green in the middle. 0.2 has a fix. With the test form of 0.2-m9 the filter ran on a camera on one single photo and on all three photos of a bracket, but the pictures could not be judged, because about three quarters of the scene were blown-out white. The photos that were compared showed 0.2 to 0.3 stops from top to bottom, where about 3 were expected. One photo of the bracket showed 1.2 stops and was neither ordinary nor a clean gradient. So LIVE GND is not proven to work in 0.2, and not proven broken. The smooth single photos are from an earlier build, on 22 December 2026. Take a short test series first. If a photo misses the filter, LIVE GND SKIPPED or LIVE GND INCOMPLETE can appear in Live View. The filter is saved in the RAF file for good, in series and brackets too. You can't take it out later. Check the photo before you move on if the filter matters.
- **Scopes and overlays:** Turn them off before you switch the camera off if you can. In simulation, switching off in a very rare moment while an overlay is being drawn can leave the camera hanging. The camera's own firmware showed a similar hang in the same simulation. If the camera stays on, wait a minute, then take the battery out. This has not been seen on a camera.
- **Bulb Timer:** If you switch the camera off during a Bulb Timer exposure, it may stay on until the timer ends. Not yet tried on a camera. To stop an exposure early, press the shutter button fully again. Try a short time before you set a long one. The camera's bulb clock counts down the time that is left. This comes from reading the code.
- **DR800** needs a fixed ISO of 800 or higher. With ISO AUTO or a lower ISO, the photo is taken with DR400. Flash, brackets and bursts have not been tried on a camera. After turning the mode dial to C1 to C6, choose DR800 again.
- **DR800 in a RAW editor:** the RAW files carry the camera's DR400 label. An editor that goes by it can show the photo one stop too dark. Raise the exposure by one stop there.
- **ES SHORT LAG** only works for single photos with the electronic shutter, from 1/60 to 1/3200 s, and only once the lens has set its aperture. Otherwise the camera takes the photo with its usual delay. Check your photos before you rely on it.
- **When you get an ordinary JPEG:** Ultra HDR JPEG needs 14-bit or 16-bit RAW. With 12-bit photos, with DR800 and in scenes without bright highlights you get an ordinary JPEG. It can also happen to single photos of a fast series. The screen can then say HDR: NO HIGHLIGHTS or HDR JPEG SKIPPED. An earlier version did it with CLARITY 0 on a camera. 0.2 has a fix for that, which is only proven in simulation.
- **HDR JPEG in very long bursts:** late in a very long burst, a change to movie mode during the save could leave movie mode set up incompletely until the next mode change. Found in simulation, not seen on a camera.
- **RAW CONV. HDR HIF:** Experimental. The new version is only tested in simulation, not yet tried on a camera. An earlier version saved no file in a camera test. 0.2 has a fix. Set RAW CONV. HDR HIF to HLG or PQ, choose TIFF 16bit as FILE TYPE in the RAW conversion and save. You then get a 10-bit .HIF in place of the TIFF, and with +J a half-size JPEG too. The HIF is saved without CLARITY. Your CLARITY setting and the RAF stay as they are. The conversion is slow, and nobody has measured how long it takes. It can't be stopped with BACK, PLAY or the shutter button, so do not take out the card or battery while the camera is busy. If it fails, you get a TIFF with normal tones, or no file. Two rare faults are known from reading the code. If the video unit refuses the conversion, recording and playing movies can fail until you switch the camera off and on. If the video unit does not stop after a conversion, the .HIF can be damaged although it was saved. So check the file, and restart the camera after a failed conversion.
- **LIVE ND, STAR TRAILS and HDR MERGE:** RAW must be on and UNCOMPRESSED. LIVE ND and STAR TRAILS need the electronic shutter. LIVE ND and STAR TRAILS merge only when every photo has the same shutter speed, aperture and ISO. Use mode M with a fixed ISO. In P, S or A, or with AUTO ISO, the camera may change the exposure between photos. It then says PHOTOS DO NOT MATCH and makes no merged picture. This happened on a camera in mode A, where the shutter speed changed from 1/45 to 1/42 second. The photos already taken stay on the card. We plan a later version that keeps the exposure the same for the whole series. HDR MERGE works only with AE BKT SETTING on 3 frames and CONTINUOUS. With one photo per press, the camera shows HDR MERGE NOT READY, and each press takes one ordinary bracket photo that is not merged. This is a known fault: the press should be refused. A fix is planned for after 0.2. There is no time limit for a whole merge. On a camera, merging LIVE ND 2 took 30 to 35 seconds. More photos take longer. LIVE ND 16 reads about 3.3 GB back from the card, and nobody has measured how long that takes. If writing fails in the middle, the last photo is partly overwritten. The other photos stay as they were taken. To stop a series, use a half press or PLAY. A turn of the mode dial between two photos is not checked. If the exposure changes, nothing is merged and your photos stay as they were taken. The mode stays on until you choose another drive mode. In simulation it is off after a restart. After HDR MERGE the camera then starts in AE BKT, and the next press takes a bracket that is not merged. Check DRIVE, also after sleep or auto power off. See [Merging at the press](#merging-at-the-press) for what a camera has shown.
- **CLARITY SPEED:** AHEAD only helps with the next photo. Clarity takes as long as before, and Playback still waits until it has finished. At most two photos overlap. AHEAD does nothing while PERFORMANCE is on BOOST with EVF RESOLUTION PRIORITY, and with some advanced filters. If the screen says PHOTO UNFINISHED, that photo is not complete. Restart the camera then. In simulation, an earlier version could damage a photo or freeze the screen. 0.2 has a fix. Only tested in simulation, not yet tried on a camera. Measured on a camera with an earlier test build: PLAY right after a photo opened Playback after 7.8 seconds with Clarity +5, and after about 4 seconds with Clarity 0.
- **A recording that could not be stopped:** the camera keeps the movie rate in two places. Build 0.2-m7, the build before the movie-rate fix, put back only one of them after the cursor had passed 3840 x 2880 in the size list. On a camera, a 2880 x 2160 clip at 29.97p then could not be stopped. Only cutting the power ended it, and the clip was lost. By the code, an ordinary 4K clip could be hit too. 0.2 puts both rates back. It does not check them again when you start a recording. On 23 December 2026, with the test forms of 0.2-m8 and 0.2-m9, which have this fix, the same clip ended normally after 11 seconds, once with each build. If you ran an unpublished test build of 0.2, choose another movie rate with OK, then the one you want with OK, before you record. If a recording can't be stopped, take the battery out. That clip is then lost.
- **4:3 sizes, the cursor alone restarts Live View:** Moving the cursor onto 3840 x 2880 or 2880 x 2160 restarts Live View with our sensor settings, before you press OK. At Full HD 75p, which 0.2 leaves out, this hung the menu.
  On a camera, 2880 x 2160 was chosen and recorded this way.
  3840 x 2880 was chosen with OK and recorded three times. The menu did not hang.
  If the menu no longer takes a key there, take the battery out.
- **4:3 movies and heat:** Watch the temperature icon at the 4:3 sizes. They are not tested for long clips: nothing longer than 5 seconds has been recorded at 3840 x 2880, and nothing longer than 11 seconds at 2880 x 2160 chosen in the menu. On 23 December 2026 the camera showed the yellow temperature icon right after the H.265 clip at 3840 x 2880. About half an hour later, after one more 4K clip of 5 seconds and about ten minutes of copying over USB, it showed the red one. The camera had been on for hours by then, driven over USB. We don't know whether our files, the 4:3 sizes or just the hours of Live View caused it. We made no comparison with the original firmware.
- **4:3 movie sizes:** at 3840 x 2880 only three short clips were recorded on a camera, never with ALL-Intra, with our own bit rates or for longer than 5 seconds. A 4K 16:9 clip of 5 seconds, recorded after these clips, has all its pictures by its header, and Full HD kept its rate. In simulation it was recorded in H.264 only. H.265 could not be simulated at any size, because the simulated camera can't record it, not even with the original firmware. Both sizes use the bit rate set in MOVIE MODE. Record a short clip first, on a V60 card or faster, and check it on a computer. A damaged lower part, an error message or a STORING that doesn't end are possible. In simulation, the camera shows only a small picture of a 3840 x 2880 clip and refuses PLAY. With a 4:3 size, the top line of the screen still says 4K.
- **4:3 and switching off:** after you switch the camera off, the size is back at 4K 16:9. If 3840 x 2880 was set and the rate before it was 25, 29.97, 50 or 59.94p, the movie rate is then 23.98p. Choose another size before you switch off, or set the rate again. This comes from reading the code.
- **Keys in the size list:** wait about 1.5 seconds between two steps in the list and before you start recording. The camera's own firmware loses faster presses there too.
- **MJPEG movies:** on a camera, an earlier version never ended the recording, and the battery had to come out. 0.2 has a fix. The new version is only tested in simulation, not yet tried on a camera. Try a short clip first, on a card with nothing on it that you need. The camera can't play these clips. Copy them to a computer.
- **RAW movies, recording:** choose 4K 16:9 first, not a 4:3 size. With any other setting, or if the first frame fails, the camera records a normal clip and says CLIP IS NOT RAW. If the card is too slow, RAW 4K and RAW 3K are compressed harder, and in the end the clip stops. By calculation RAW 4K needs about 82 MB/s. The fastest card measured in this camera held 62.6 MB/s. At the end up to about 600 MB can still be waiting: wait until the card light is off. On a card of 32 GB or less a clip ends at 4 GB. Heat and battery use are not known.
- **RAW movies, playing:** don't open Playback with a RAW or MJPEG clip on a card in the camera. With earlier builds the camera got stuck on such clips. In simulation 0.2 refuses them and goes on, but nobody has tried that on a camera. Copy the clips to a computer and take the card out first. If the camera freezes, wait until the card light is off, take out the battery, and take out that card before the next start.
- **Quick boot:** 0.2 packs its files smaller, so the camera has less to read when it starts from the card. Measured on two starts of one camera, our own part of the start took about 0.31 seconds instead of 1.99. If the camera stays dark or the lamp stays red, switch off, take the battery out for a moment and start without the card. Then copy both files again from the same download.
- **Service, backup and firmware update:** Go back to Fujifilm's own firmware first: switch off, delete both `ffinit.bin` and `ffboot.bin`, take the battery out for ten seconds and start the camera once without them. Only then send it in, use a service function, back up or restore with FUJIFILM X Acquire, or update the firmware. Never update with our files on the card. After an update to another version, do not put them back: they only fit version 2.13.
- **Fn1 SHORTCUT, SAVE SCREENSHOT:** The camera says SCREENSHOT SAVED or SCREENSHOT NOT SAVED. Save a screenshot only when the card light is off. The camera does not react for about 3 seconds, or longer if photos are still being saved. Wait until it has finished before you switch the camera off, and do not remove the battery or card during this time. Screenshots are not available during recording. This comes from reading the code. Not yet tried on a camera.
- **Recipes, lens profiles and LUTs from the card:** if a file can't be used, the row says why. While something else is on, it shows the reason for about 20 seconds, and then again what is on. Only tested in simulation, not yet tried on a camera.
- **Card problems:** If a recipe, lens profile, LUT, detection model or screenshot doesn't work although the file or card is there, wait until the card light is off and try again. If it still doesn't work, or if the camera reports a card error, switch the camera off and on before you take more photos. If the card gives no answer, or an error when a file is closed, that file can stay open on it. These features then stop using the card until you restart, to leave room for your photos. This comes from reading the code and from simulation.
- **Pixel Shift wait time:** GYRO waits 150 ms longer than STOCK, and then until the reported sensor position is still, up to 1.5 seconds in all. On a camera, all 16 photos were saved and every wait ended steady. The camera did not move at all in that test, so we don't know yet whether GYRO really waits for a moving camera. How much movement counts as still is a guess so far.
- **ES FAST / PRESHOT:** After you change ES FAST / PRESHOT, or turn the mode dial while PRESHOT is on, the camera may update its shooting settings once just before auto power off, or while it is already switching off. We expect no noticeable delay, but this is not yet tried on a camera.
- **Remaining recording time:** for the added movie bit rates, the menu and the shooting screens now work it out from the added rate. One more place in the camera's code still uses the old value. We don't know where it is shown. Found by reading the code and in simulation. Not yet tried on a camera.
- **LCD REFRESH:** a new rate starts the next time Live View opens, not at once in the menu. Movies, the viewfinder and HDMI keep the camera's own rate. 60 and 59.94 Hz ran on a camera without a fault. With 60 the camera chose its own 60 Hz mode. Nobody has judged the picture, and the real rate of the screen has not been measured.
- **Log profiles and exposure:** Live View uses the profile's curve too, so F-LOG VIEW ASSIST can show the wrong brightness. By calculation, middle grey is right with OpenLog-12 and too dark with the others: ACEScct by 0.5 stop, Parametric CineLog 0.6, OpenLog-14 0.7 and OpenLog-15 1.3. Set the exposure before you choose the profile. Only tested in simulation, not yet tried on a camera.
- **USER .FLOG** uses the first formula file in the `LOG` folder of the card. You can't choose between several files. Files made as a table of 1024 values are refused with BAD SIZE. Only tested in simulation, not yet tried on a camera.
- **Opening Playback on a clip:** with an earlier test build, the camera got stuck once while Playback opened a 4096 x 2160 H.265 clip, and the battery had to come out. 0.2 has a fix. Only tested in simulation, not yet tried on a camera.
- **Last photo while the camera stores it:** with Clarity on, PLAY right after a single photo shows that photo behind STORING, without the Clarity effect. Playback itself doesn't open sooner. STORING stays black after bursts and brackets, with Clarity 0 and in the 35 mm format. This ran once on a camera. Nobody has judged the colors.
- **600 and 720 Mb/s in Full HD, experimental:** on a camera, one short clip at each setting had all of its 120 frames, but only about 195 Mb/s. The scene was plain and probably needed no more. So 600 and 720 are upper targets, not proven rates. The camera's own buffer is too small for them, so 0.2 gives Full HD a larger one. The recording can stop by itself or the clip can be damaged. Try a short clip first, and use 500 Mb/s or less for anything you need.
- **FALSE COLOR and EV ZONES** in CINEMA SCOPES are approximate. They only color the screen, not your photos or clips. On a camera both ran without a fault, but nobody has judged whether the colors are right. Turn them off if the screen misbehaves.
- **D RANGE PRIORITY:** The camera itself locks this menu row at L50, at ISO 100 to 160 and at the three H settings, so AREA OPTIMAL and AREA OPTIMAL STRONG can't be chosen there. The row is available from ISO 200 to 12800 and with ISO AUTO. Found in simulation. Not yet tried on a camera.
- After switching off, the camera can keep showing STORING or need the battery removed. The cause is not fully known.
- **Version 0.1.0 only:** Full HD at 600 and 720 Mb/s does not work: the recording is expected to stop by itself within the first second, because one second of video does not fit the camera's Full HD buffer. The same is expected for high-speed movie at 500, 600 and 720 Mb/s. In Full HD use 500 Mb/s or less, and in high-speed movie use the camera's own bitrates. In rare cases up to about 0.6 MB can be written past the end of a buffer. By the camera's memory tables this lands in the movie's own next buffer or in memory not used in movie mode, so at worst the clip is damaged. Worked out from the code, not recorded on a camera. In 0.2, Full HD has a larger buffer for these rates. High-speed movie keeps the camera's own bitrates.
- 0.1.0 listed several features as "Verified on Hardware" without a record to show it. The tables above replace that list.

See the [changelog](CHANGELOG.md).

## Tests

```bash
python3 -m unittest discover -s tests -v
```

These tests need no camera. Get the loader files first (step 1 above). The replay programs in `tests/` also need [Unicorn 2](https://www.unicorn-engine.org) and, for most of them, a memory image that you make from your own firmware. [docs/FEATURE_COVERAGE.md](docs/FEATURE_COVERAGE.md) shows which test covers which menu entry.

With plain Python, 26 of the 169 tests are skipped. They need NumPy, Pillow, rawpy, a libheif decoder, or photos and saved card transfers of your own.

## Licence and credits

GPL-2.0-only. The bird, animal and vehicle models were trained on Open Images V7. Important parts are adapted from [fujimod](https://github.com/justjake/fujimod) and [xlxsui/gfx100s-firmware](https://github.com/xlxsui/gfx100s-firmware). [NOTICE.md](NOTICE.md) says exactly which. Thanks also to FujiHack for its early research and documentation.

This project has no connection with Fujifilm. Film look names belong to Fujifilm, and our looks are only inspired by them.

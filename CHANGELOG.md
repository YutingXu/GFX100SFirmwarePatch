# Changelog

## 0.2

A test release for bug reports. Most new features have only passed simulation. The [README](README.md#what-has-been-tested) says which ones have worked on a camera.

### Licence and credits

- The licence is now GPL-2.0-only. The GPL-3.0 label on 0.1.0 was wrong.
- Credits now name the code adapted from fujimod and xlxsui/gfx100s-firmware. Earlier statements that no upstream code was used, and descriptions of parts of this project as clean-room, were wrong.
- The six fujimod loader files are no longer in this repository. `patch.py` downloads and checks them.
- The film label in 0.1.0 contained a piece of a picture of the camera's own screen. It is gone. `tools/gen_artwork.py` now draws the film labels and the other icons and letters that it lists. [NOTICE](NOTICE.md#icons-and-letters) names two small letter tables of unknown origin.

### Changed

- The added settings now stand beside the Fujifilm rows they belong to, or are choices inside Fujifilm's lists. MJPEG and RAW are in FILE FORMAT, ES SHORT LAG is in SHUTTER TYPE, STARLIGHT MODE is in DARK MENU.
- The focus calculation for contrast AF refused some peaks that the camera's own code accepts. It now gives the same answers as the camera's own code in our tests. Tested in simulation only, not on a camera.

### Fixed

- The README of 0.1.0 said that starting without the SD card restores the stock firmware completely. That was wrong. Fujifilm's firmware comes back, but settings that our choices replaced stay replaced. See [Going back to the normal camera](README.md#going-back-to-the-normal-camera).
- Quick boot is on: the files for the card are packed smaller. On one camera, our own part of the start took about 0.31 seconds instead of 1.99.
- Full HD has a larger buffer for 600 and 720 Mb/s, experimental. On a camera, short clips had all their frames, but only about 195 Mb/s on a plain scene. The rates are upper targets, not proven. High-speed movie keeps the camera's own bitrates. In 0.1.0, one second of video at the higher rates does not fit the camera's buffer, so the recording is expected to stop by itself within the first second. For 0.1.0 this is worked out from the code, not recorded on a camera.
- Q98 and Q99 JPEG had no effect in 0.1.0. On a camera, a photo with Q99 now has a finer quality table than SUPER FINE. Q98 is not yet tried on a camera.
- SURROUND VIEW was changed after failing on a camera. It needs a new camera test.
- LIVE GND has new code. On a camera, single photos had a smooth gradient and clean colors. In an earlier version, photos in series were damaged. 0.2 has a fix for series. With the test form of 0.2-m9 the filter ran on a camera, but the pictures could not be judged. So it is not proven to work in 0.2, and not proven broken.
- BACK in a list now brings back the setting you had. The [known issues](README.md#known-issues) name the lists where it doesn't. On a camera, BACK worked in DYNAMIC RANGE, D RANGE PRIORITY, SMOOTH SKIN EFFECT, SHUTTER TYPE, SUBJECT DETECTION, MF ASSIST, JPEG QUALITY, LEVEL / STATUS and DRIVE, and with an earlier version in Fn1 SHORTCUT, SURROUND VIEW, SNAP FOCUS, DUAL GAIN and the list of movie sizes. The other lists, the Q menu and the lists on function buttons are not yet tried on a camera.
- Playback no longer waits for ever for a clip that doesn't open. Clips that the camera can't play no longer cause a system error. Only tested in simulation, not yet tried on a camera.
- TOUCH IN MENUS is new code and off by default. It opens pages, rows and tabs, and sets values with one tap. Number lists, LANGUAGE, DATE/TIME, FORMAT and RESET react to the keys only. On a camera, an earlier version was slow and ignored taps on values. The faster version in 0.2 is not yet tried on a camera. In 0.1.0, tests of the code showed that a quick second tap could reach Live View, that a tap could act on the list behind the FORMAT question, that a flick to the left counted as OK, and that some taps hit the row beside.

### Known limits

- HLG in OPENLOG / HLG is not real HLG, although its clips carry an HLG tag. In 0.1.0 none of the profiles was true log. See [Movie profiles](README.md#movie-profiles).

### Added

- Movies: shutter angle and synchro scan. The 500 Mb/s that 0.1.0 already had is now recorded on a camera too, in UHD at 24p and 29.97p. The rest: not yet tried on a camera.
- DR800 in DYNAMIC RANGE has new code. In a camera test, photos from an earlier version were about one stop too bright. On a camera, in one scene, the DR800 photo was as bright as the DR100 photo, and its RAW file was 0.96 stops darker than with DR400. That is the extra room for highlights.
- ES SHORT LAG for single photos with the electronic shutter, experimental. On a camera, with the electronic shutter in 16 bit, the time from full press to the end of the shot fell from 385 to 45 milliseconds, two photos each. We have not finished checking those photos for faults, and 14 bit has not been tried.
- Ultra HDR JPEG. On a camera, with the test form of 0.2-m9, one photo had its brightness map in the JPEG, and with JPEG QUALITY back on OFF the next photo was an ordinary JPEG. An earlier version saved an ordinary JPEG with CLARITY 0. The CLARITY setting of the new photo was not noted, so the fix for that is only proven in simulation.
- RAW CONV. HDR HIF in the playback menu. In a camera test, an earlier version saved no file. 0.2 has a fix. The new version is only tested in simulation, not yet tried on a camera.
- LIVE ND: On a camera, with build 0.2-m7, the build before the movie-rate fix, LIVE ND 2 in mode M took three photos with one press and merged them in 30 to 35 seconds, in all three tries. In the one series whose RAW files were compared, the third RAW was the average of the first two. LIVE ND 8 was only stopped on purpose, so no finished LIVE ND 8 exists yet. LIVE ND 4 and 16 have only been tested in simulation.
- STAR TRAILS: Only tested in simulation, not yet tried on a camera.
- HDR MERGE in BKT: On a camera, with build 0.2-m7, the build before the movie-rate fix, one press with HDR MERGE took a bracket of three photos, and the camera reported it as merged, in all three tries. Whether the merged picture is right has not been checked yet.
- LIVE ND, STAR TRAILS and HDR MERGE take and merge a series with one press. LIVE ND and STAR TRAILS need the same exposure for every photo: use mode M with a fixed ISO. HDR MERGE needs AE BKT SETTING on 3 frames and CONTINUOUS.
- CLARITY SPEED with the choice AHEAD: the next photo while Clarity is still working. Only tested in simulation, not yet tried on a camera.
- Movies in 4:3 at 2880 x 2160 and 3840 x 2880. 2880 x 2160: On a camera, an earlier build recorded 2880 x 2160 chosen in the menu, 11 seconds each at 23.98p and 29.97p, with all 264 and 330 frames. With build 0.2-m7, the build before the movie-rate fix, 10 seconds at 23.98p had all 240 frames, but a recording at 29.97p could not be stopped, and the clip was lost. With the fix, in build 0.2-m8, 11 seconds each at 23.98p and 29.97p ended normally, with all 264 and 330 frames. So did 10 seconds at 23.98p and 11 seconds at 29.97p with build 0.2-m9, with all 240 and 330 frames, and three clips of 10 seconds at 24p, with all 240 frames each. 25p was only recorded with the size loaded over USB. 3840 x 2880: On a camera, with the test form of 0.2-m9, three short clips were recorded, all at 23.98p, Long GOP and 100 Mb/s: two in H.264, 3 and 4 seconds, and one in H.265, 5 seconds. The two H.264 clips were decoded completely on a computer, all 72 and 96 pictures, with no fault seen in the lower quarter. The H.265 clip has all 120 pictures by its header. The first 67 were decoded, with no fault seen, and the other 53 have not been checked. 24p has only been tested in simulation.
- MJPEG movies in Full HD up to 29.97p, experimental. In a camera test, an earlier version never ended the recording. The new version is only tested in simulation, not yet tried on a camera.
- RAW movies as RAW 2.3K, RAW 3K and RAW 4K, experimental, and a script that turns them into DNG files. On a camera, one clip of 5 seconds at 23.98p was recorded at about 37 MB/s, and all 120 frames are in the file. By the numbers they match a RAW photo of the same scene. Converted frames were looked at as pictures on 23 December 2026: a natural picture, no faults seen at 200 percent. Nobody has tried them in an editing program. 24, 25 and 29.97p, RAW 3K and RAW 4K have only been tested in simulation.
- With Clarity on, PLAY shows the last photo while the camera is still storing it. This ran once on a camera. Nobody has judged the colors.
- Log profiles on top of the camera's F-LOG. Only tested in simulation, not yet tried on a camera.
- Photos: NATURAL and NATURAL REPRO looks in the new COLOUR PIPELINE menu, snap focus, bulb timer, pre-shot, recipes and adapted lens corrections. Not yet tried on a camera.
- PIXEL SHIFT WAIT: GYRO has new code. It waits until the reported sensor position is still, up to 1.5 seconds.
- Screen: scopes, zoom window, desqueeze, framing guides and screenshots on Fn1. Not yet tried on a camera.
- Screen: false color, exposure zones and Live View at 60 or 59.94 Hz. They ran on a camera without a fault; the picture was not judged.
- Card: a LUT or a log curve of your own, loaded from the card while the menu stays usable. Only tested in simulation, not yet tried on a camera.
- PEOPLE FINDER, off after every start: two small networks of our own look for faces and eyes while the camera finds none. The files are on the release page. Only tested in simulation, not yet tried on a camera.
- Focus: subject hold, eye retry and eye choice. They ran on a camera without a fault, but nobody has shown yet that focus gets better. An experimental bird model is a separate file on the release page. Not yet tried on a camera. So are the first models for animals and vehicles. Only tested in simulation, not yet tried on a camera. SECOND LOOK takes a closer look for ANIMAL and VEHICLE. Only tested in simulation, not yet tried on a camera.

### Removed

- Focus Stack is not in 0.2. In a test on a computer it refused a real series of photos.
- Full HD at 75p is not in 0.2. On 23 December 2026, on a camera with a test build, moving the cursor onto 75P in the list of frame rates for Full HD restarted Live View with our sensor settings for 75p. That restart never finished, and the menu no longer took any key. In simulation the restart always finishes, so no test had shown it. The row stays out until the right settings are found.
- **Coming from 0.1.0:** Full HD at 75p is gone from the menus. A setting made there reads as off. SOFT SLEEP and AUTO AI SUBJECT are gone too. If you had set REAR LCD REFRESH to 60 or 59.94 Hz, take the battery out for a moment before the first start of 0.2. SMOKED SLATE THEME is now called DARK MENU. IBIS STABILITY is now called SHAKE METER. TOUCH IN MENUS now starts as OFF and has new code. In tests of the 0.1.0 code, a quick second tap could reach Live View, a tap could act on the list behind the FORMAT question, a flick to the left counted as OK, and some taps hit the row beside.
- The old subject detection code and its training script. The new model file format replaces them.
- The eye ranking code that was never switched on.

## 0.1.0

19 December 2026. First public release: a builder that makes a card image for firmware 2.13 from the user's own firmware file, with extra menus, film looks, log curves, bitrates and speed-ups.

# Clips that Playback can't play

Firmware 2.13. Group `core`, always on. Code: `payload/src/pro_play_clip.c`.

The camera's video unit plays H.264 and H.265. It can't play our MJPEG and RAW clips, whose picture track is named `jpeg` or
`gfrw`. Stock's clip reader (`0x011ADD58`) knows only `hvc1` and `avc1`. For any other name it raises system error `0x901D`,
and again for the sound and the timecode track. Without the error, the player would take the clip for H.264.

## What the two changes do

| Place | What it does |
|---|---|
| `0x011AD18C`, the call that raises the error | For `jpeg` and `gfrw`: no error, and the reader goes on as after `hvc1`. For every other name the error stays |
| `0x044E4B8C`, Playback's jump to the reader | For these two names the width is changed in memory, 3840 to 3842. No clip that stock can play has such a width |

The rest is stock's own handling of a clip whose size it doesn't know. It shows the small picture from the file or its own
message, and refuses PLAY. The file on the card isn't changed.

USB and the phone read clips with the same reader. They get no error either, and the true size.

The mark for "one of our clips" is one word of memory. If USB or the phone read another clip at the same moment as Playback, the
mark could be lost and Playback would keep the true size. Stock's reader keeps its own state in one place too, so two reads
at once would already mix that up. This is from reading the code, not from a test.

The group is `core`, so a build without MJPEG and RAW can also open a card with such clips.

## Checks

`tests/replay_play_clip.py` runs stock's reader, the choice of what is shown, PLAY, the small picture and the USB answer on both
slots. For our clips the measure is stock with an H.265 clip of an unknown size. All other clips must give the same answer,
error and memory as stock. One difference is allowed: for a clip that is cut off in its header, our names can leave the answer
at -1 (can't be read) where stock answers 1 for `hvc1`. Playback plays neither.

Not checked there:

- which file is chosen, the card, the menus, and what the screen looks like
- the picture itself: the test sees that the JPEG unit gets the job, with the same length as in stock, but not always the right
  address, because it loads the file at once and the camera in the background
- a whole `avc1` clip: stock doesn't finish one within the test's limit

None of it has run on a camera.

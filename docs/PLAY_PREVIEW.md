# The photo while PLAY waits

With Clarity on, stock opens Playback only when the photo is finished, more than 5 s after a single shot. Until then it shows
STORING. Now the photo is on screen behind STORING, without its Clarity effect. Stock still decides when Playback opens. There is no menu row.

- Clarity's first step (89) leaves a small copy of the developed photo: 1536 by 1152, 8 bit 4:2:2, film look included. Our call at
  `0x02305A54` runs at the end of that step, before stock reuses the memory. It makes a 1024 by 768 copy. That is about 1.8 s after the shot.
- The copy lies in one 16 MB block of memory group 0 under the photo's tag ([Large memory](MEMORY.md)). Clarity's own store is not
  touched. Stock frees the block with the photo. When a third of the group is in use, no copy is made.
- The display commit (`0x0126961C`) points the video layer at the copy while PLAY waits (`0x01CBFC9B` is 4), for the newest photo
  only, and only while stock's table still lists the block. The next commit restores stock's own values.
- Shapes other than 4:3 get black bars. The picture is not turned. Photos in portrait format appear as they were taken.

STORING stays as it was without Clarity, for bursts, for the 35 mm format, for RAW conversion in Playback, and when memory is short.
In a burst the last photo's first small picture comes about when Playback opens anyway.

`g_pro_play_preview` counts copies, refusals and display updates, and holds the time of the last copy.
`tests/replay_play_preview.py` runs all of this on both slots. The byte order of stock's small copy (Y0 Y1 Cb Cr) is taken from the
display and preview formats. A wrong order would show wrong colours here and nowhere else.

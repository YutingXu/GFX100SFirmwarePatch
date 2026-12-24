# Large memory

## For one photo

`payload/src/pro_memory.c` borrows one 16 MB block from stock's memory for still photos, for Ultra HDR JPEG.

- The photo worker takes it, for the photo it is working on, and gives it back before the card write. The block carries the photo's
  own tag. When our save step is not reached, stock frees it with the photo, or at the next start of recording mode.
- Nothing is reserved ahead. Choosing something in the menu takes no memory.
- No key, power, battery, heat or sleep event leads to this file, and it has no variables. `tests/replay_power_events.py` and
  `tests/replay_power_memory.py` watch over the event path. Don't relax them.
- When stock has no room, the photo stays an ordinary JPEG. Nothing retries.
- Before the block goes back, all changed cache lines are written out. Nothing of ours is open or left to do when stock writes the file.

The [photo shown while PLAY waits](PLAY_PREVIEW.md) takes a second kind of block, in memory group 0, for a photo with Clarity.
The display reads it until stock frees the photo.

## A photo in memory group 0

Stock uses four memory groups in turn, so one photo in four has its RAW in group 0, below `0x80000000`. Such a RAW has no window that
shows when stock takes its place away. `pro_mem_row_there` asks stock's records instead.

- Ask before every row. If the place is gone, stop. The photo then stays an ordinary JPEG.
- These records alone are enough for reading only. Playback uses addresses there too, and not all of its uses can be seen in them.
- LIVE GND writes, so it also asks before every row whether stock still counts a photo as being taken or saved: bit `0x2000` (single photo)
  or bit 8 (series) at `0x01CBF4D8`. Stock tests the same two bits (`0x020DE224`) and gives Playback only its small layout while one is set.
  That layout, `0x2A69C000` to `0x49310FFF`, touches none of the three RAW places.
- Question and row are not one step. The most that can still be written after a change is one row, 23,328 bytes, in its own place.

## Fixed addresses

The build stops when our code or a patch word holds a page-aligned address in frame memory (`0x04680000` to `0xDB000000`) that
`packer/memory_areas.py` doesn't list. Use borrowed memory instead. If the address is right, add it to `REGISTERED` and say whose
memory it is. If the number is no address, add it to `NOT_AN_ADDRESS`.
The check sees constants, not addresses that the code calculates.

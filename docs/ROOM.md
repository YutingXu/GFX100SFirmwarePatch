# Extra room for mod code and data

The A/B slots are capped at 512 KiB each. Two unused holes in low RAM hold more.

| Range | Use |
|---|---|
| `0x00DA0000..0x00DDFFFF` | Room A: code, constants, data and bss linked with slot A |
| `0x00DE0000..0x00E1FFFF` | Room B: the same for slot B |
| `0x00F00000..0x00F1FFFF` | Work buffers, one copy for both slots |

## Which area to use

New files go in the **slot**: add the name to the normal source tuple in `features.py`, and nothing else. The slots have
the most space left, and a live slot reload replaces them. Use the room for large work buffers.

| Area | For |
|---|---|
| Slot | Code, constants, small state |
| Room | Large work buffers, and the files in `ROOM_SOURCES`. Work buffers there take no space on the card |
| Shared work buffers | One copy for both slots, for files loaded from the card |
| Menu tables, shared state, fixed code, call table | See `packer/space.py` |

Every build prints what each area has left and writes it to `manifest.json` as `space`. `LOW` marks an area that is
nearly full. A full area stops the build and says how to make space. Large picture buffers fit in none of these.

## Adding a file to the room

Add its name to the normal source tuple and to `ROOM_SOURCES` in `features.py`. Calls and data references
work both ways by name, and the dispatch tables can point into the room. `payload/src/pro_room.h` has
attributes that move single objects. Empty `ROOM_SOURCES` gives the same card bytes as a build without room support.

## Why these ranges are free on 2.13

- Slots, rooms and work buffers are mapped as normal, cached, shareable, read/write and executable memory.
  The slots already run from it. The low 16 MiB is not one mapping: `0x00D00000..0x00DFFFFF` has its own table
  of small pages, and `0x00D08000..0x00D40FFF` in it is read-only and not executable. Never put code or data there.
  This is the page table (`0x00120000`) of an emulated stock start. No camera reading of these entries is saved.
- The stock flash resource loader at `0x012A0CC8` copies 8 blocks of 128 KiB to `0x00CA0000..0x00D9FFFF`.
  The next stock user is SD module 3 at `0x00E20000`. Slot A uses `0x00E80000..0x00EFFFFF` and SD module 4
  starts at `0x00F20000`.
- Movie code uses pairs of small line buffers at `0x00CA0000/0x00D08000` and `0x00CD9000/0x00D41000`,
  0x68000 apart. They stay below `0x00DA0000`.
- No stock instruction or literal forms an address in either hole (move pairs, rotated constants and
  literal loads over the whole image).
- In an emulated stock camera both holes stay zero through boot, buttons, dials and a started and stopped
  movie. Filling them with a pattern leaves the pattern intact and changes no other memory.

On a camera both holes hold power-on noise, not zero. The noise repeats every 64 KiB with about 3% of the bits
different, which shows whether anything wrote there. After UHD and Open Gate movies up to 169 s, AF, menus,
Playback and USB card reads, no 64-byte block had been written. Photos, HDMI and sleep were not covered.

The boot helper therefore copies or clears every byte of both rooms and of the shared area before the stock
kernel starts. Without a room in the build the areas are left alone and must not be used.

## Loading

`ffboot.bin` carries room A and the words in which room B differs. The payload CRC-32 covers them.
Header words `+0x50..+0x5C` hold a copy list and a check list.

1. After both slots are staged, the boot helper copies the rooms.
2. The stock loader unpacks the firmware.
3. After the identity and old-word checks, the helper sums both rooms in place. On any difference it drops
   every patch and region and clears slots and rooms, so that the camera starts as plain stock.
4. Working memory is cleared, the D-cache is cleaned over the rooms, and every core drops its I-cache.

A damaged `ffboot.bin` still stops in the first stage, as before. Nothing is written to flash.

`tests/trace_room_boot.py` runs these steps with a sound and a damaged room, starting from zero, 0xA5, 0xFF and,
with `--noise`, memory read from a camera. `verify.py` replays them.

A live slot reload replaces only the slot. It must not be used with a different build of the room.

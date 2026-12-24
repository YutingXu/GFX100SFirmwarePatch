# A clip that Playback can't open

Firmware 2.13. Group `core`, always on. Code: `payload/src/pro_play_decoder.c`.

## The fault

On 22 December 2026 a camera with a test build stuck on the way into Playback. The rear screen stayed grey, and the power
switch did nothing. Only taking the battery out helped. Shortly before, a 10 s clip had been played in the camera.

Playback was opening the first picture of a clip. It had handed the clip's header to the video unit and waited for the
answer at `0x0434FCC4`, without a limit. The memory that the unit shares with stock's driver showed that the unit had taken
none of its messages. Its program in memory was the same as stock's, byte for byte.

Why the unit did not start is not known. One suspect is stock's way of closing it: `0x01207640` looks 1,200 times
whether the job has ended, without a pause, and then the clock is switched off in any case.

## What the two hooks do

Both run in the task of stock's driver (`0x012042BC`), and only for a decoder. The recorder uses the same unit and the same
task. Its requests go straight to stock's functions.

| Hook | What it does |
|---|---|
| `0x0120409C` | The unit has not ended its job when stock stops looking: wait up to about 100 ms more, then reset the unit. Stock switches the clock off after that |
| `0x012043E8` | Not all answers to a clip's header within a second: end the job, start the unit once more with the same settings. No answer within another second: reset the unit, throw away a late answer, and send the player stock's error answer |

The player ignores the difference between the two answers and asks for the picture. That never comes, and stock's own timer
of 600 ms then ends the attempt. A unit that answers never sees any of this.

## What is still open

- Why the unit did not start.
- The unit going quiet later, while a movie plays, is not covered. For a still picture stock's own timer is.
- Stock stops for good at `0x01202250` if the unit's clock can't be switched on. That is in the player's own task, before the
  driver is asked. The clock was on in the fault above.

## Reading it over USB

`g_pro_play_decoder`, six words: `PLDC`, closed late, reset at the close, no answer, answered after the second start, given up.
All zero after the first word is the normal case.

`tests/replay_play_decoder.py` runs stock's driver task with a model of the unit, on both slots.

# Design rules for native screens

A custom screen should look like the stock screen next to it. Where stock already does something, copy its behaviour. Fujifilm's artwork, fonts and text are used from the camera at run time and never stored here.

Sizes are pixels on the 1024 x 768 rear screen. A menu unit is 1.28 px. The viewfinder is 1280 x 960, so multiply by 1.25, except for our own letters (see below). The top LCD is 304 x 230, one bit per pixel.

## Choose the surface

1. **Another value of a stock setting:** extend the stock row.
2. **Something new:** add a row to the tab that holds the closest stock setting, after the stock rows.
3. **Two of our settings that answer the same question and exclude each other:** one row.
4. **Information needed while shooting:** an overlay, off by default.

Stock rows never move, change name or change meaning. A saved number never changes, only its order on screen. Avoid a page with one or two rows.

If a setting can't run, grey it and name the setting that blocks it. If a choice needs a stock setting, add that setting in brackets: `ON (FOCUS BKT)`.

## Menu text

| Part | Rule |
|---|---|
| Typeface | The camera's proportional face at plain code points. Never the fixed-pitch one at U+E100. |
| Row label | Capitals. Aim for 400 units. Wider text is drawn narrower, and 500 units is the limit. |
| Value beside a row | 180 units |
| Compact value (RAW, MF ASSIST, Fn lists) | 150 units |
| Film name and caption | Name in capitals. Caption in sentence case, one line, no full stop. |
| Q tile | 80 x 48, one per value. Row 0 keeps the stock title. |
| Rail icon | 150 x 42. Film badge 36 x 36, frame rate 66 x 32, movie size 81 x 28. |

Widths come from the font in the user's own firmware file, so no width table is stored here.

## Wording

- Use the camera's own words: BKT, BURST, SHUTTER, DISP., SET-UP.
- Say what the photographer gets, not how it works. No internal names.
- Don't promise speed, quality or a function that hasn't been measured.
- A value must make sense beside its row name. OFF comes first.
- Use the same name everywhere: menu, Q, Fn, overlay, top LCD and guide.
- When a stock message has the same meaning and field size, use its number. It is then translated. Our own text is English in every language, so keep it short.

## Colour

Overlay code uses a role, never a number. The values are the ones stock uses.

| Role | Normal | Use |
|---|---|---|
| TEXT | 255,255,255 | Words, numbers, marks |
| QUIET | 195,195,195 | Frames and scales that wait |
| ACTIVE | 140,200,255 | The value being changed or followed |
| LOCKED | 0,255,0 | Focus found, level reached |
| WARN | 232,168,0 | Needs attention soon |
| ALERT | 255,0,0 | Failed or at a limit |
| BACK | 0,0,0 | Backing behind text, 33 percent under large text, 80 percent under small text |

Every role passes through `pro_live_tint()`, the only place that knows about Starlight. In Starlight, text takes the white of the stock red palette. Include the theme in the redraw test, or the old colour stays on screen.

Colour never carries meaning alone. Starlight leaves only brightness, so add a word or a shape. False colour, scope traces and film badges are pictures, not interface, and keep their own colours.

Menus take their colours from the stock theme. Never set one there.

## Live view, playback and viewfinder

- Stock numbers are 36 px tall and icons about 50 px. Text that must be read while shooting is at least 14 px tall. 7 px letters are only for test panels.
- Keep clear of stock's places: exposure scale at the left (x 6 to 60), icon column at the right (from x 960), information bar (y 698 to 745), and the card and count row at the top.
- Our letters come from `pro_overlay_text.h` and nowhere else. A dot of the 5 x 7 font is 2 px on the rear screen (14 px tall) and 3 px in the viewfinder (21 px), because 2.5 px gives uneven strokes. Give the sizes of a box in dots, with `pro_text_dot()`, so that it grows with its text.
- The viewfinder has its own stock layout. Measured on the movie screen: top row y 8 to 48, codec y 64 to 104 from x 108, exposure scale x 28 to 74, AF-S y 872 to 902 up to x 280, information bar y 912 to 952. In manual focus the distance scale fills y 852 to 900, x 340 to 940 (rear screen y 634 to 685, x 192 to 832). On the rear movie screen the codec is at y 22 to 62 from x 80, the MIC meters at x 100 to 150, y 370 to 610.
- Our places: subject badge below the codec (y 88, or 110 in the viewfinder), timecode at H - 164 in the middle, LIVE GND on the middle row, focus label under the focus frame.
- Stock's focus frame is a 2 px line with a soft edge. Don't draw a second frame where stock has one.
- Draw nothing while a menu is open. Clear exactly what was drawn.
- Check both sizes. An overlay that only fits 1024 x 768 is missing in the viewfinder.
- Draw new overlays in the interface task, under the stock icons. Drawing in the display interrupt slows the screen.

## Top LCD

- Digits come from the camera's own top LCD font, 16 or 32 px. Letters use our 5 x 7 font, doubled for anything important.
- Show a value only if it is known. Leave an unknown value out, never fill in a default.
- Inverted text means a warning or the selected item, nothing else.

## Icons

- Use the camera's icon by its number when one has the meaning.
- Otherwise draw a new shape. Don't trace, resize or copy a stock one.
- One colour, taken from the drawing request, so the theme applies.

## Checks

`packer/ui_rules.py` runs in every build and stops it when:

- a menu text is wider than its field, or has characters the font lacks
- overlay code contains a colour that is not a role
- a source file brings a new letter table of its own

Exceptions are listed in that file with a reason. Spacing, legibility and theme changes still need a look at the camera.

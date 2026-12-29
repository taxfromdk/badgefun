# Measuring the brightness steps with a camera

These are the scripts that produced `src/gray_cal.h`, kept as they were used:
rough, with the camera device, the image regions of the panel and the file
names written into them. They need a webcam with manual exposure pointed at
the badge in a dark room, the badge on USB, Python with numpy, scipy and
OpenCV, and `v4l2-ctl`.

The firmware has two USB serial commands for this (see `gray_cal()` and
`gray_fill()` in `src/life.c`): `gcal` lights a number of LEDs per double
column with exact on-times, `gpix` shows a brightness the way an effect does.

In order:

1. `scale.py`, then `ana3.py`: the camera's own response, from 1 to 8
   identical pulses (which give exactly 1 to 8 times the light).
2. `scale2.py`: the light of one LED against how many are lit with it
   (`scale2.json`; `scale_fit.json` holds the result).
3. `ladder.py` (uses `match.py`): for some of those numbers, the on-times at
   which one period gives the same camera reading as all shorter ones
   together (`ladder.json`).
4. `gen.py`: writes the table, filling in the numbers in between.
5. `sweep.py`: shows all 256 steps and looks for steps that go down.

Known to be unfinished: with the whole panel lit, the sweep still finds
steps that go down by a few percent of the light (worst at 128, 160, 192).

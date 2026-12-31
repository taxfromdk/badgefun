# badgefun

Real-time graphics on an 11 × 44 LED name badge.

![The reel, as the badge sends it out: one round of 84 seconds](docs/reel.gif)

Nothing in it is a recording that the badge plays back: every frame is worked
out on the badge as it is shown, by a 60 MHz chip with 32 KB of RAM, and
parts of it are drawn by chance, so no two rounds are alike. The fireworks,
the particles in the fluid, the turns of the ship and the cells of Life come
out differently every time. (The picture above is one round, as the badge
sent its frames to a PC.)

## Steven Spielberg coded

This project was directed, not typed. I have not touched the code directly:
every line of the scenes, the tools, the build and flash scripts and this
README was written by an AI agent ([Claude Code](https://claude.com/claude-code)),
which also built the firmware, flashed the badge, measured the LEDs'
brightness with a webcam and recorded the picture above. My part was the
director's: saying what I wanted to see, looking at the badge, and saying
what to change ("make the roll faster", "the fragments should glimmer",
"cut two seconds from Life"), a few hundred times over. The commit history
shows it: each of this project's own commits (those after FOSSASIA's) is
co-authored by the agent.

So take it as an example of what can be made that way, and read the code
with that in mind.

The badge is the cheap Bluetooth "LED name badge" built around a WCH CH582M
chip, the one [FOSSASIA's Badge Magic](https://github.com/fossasia/badgemagic-firmware)
firmware runs on. This is a fork of that firmware. Everything it could do is
still there (app messages over Bluetooth and USB, clock, menu, the original
games); on top of it the badge now draws 3D scenes, fractals and a small
shooter by itself, in grey levels, and plays them as a reel when it is
switched on.

It can also send every frame to a PC over USB, where a small server shows
them live in a web browser together with the badge's own performance
figures (frames per second, where the time goes, memory): see
[Watching the badge from a PC](#watching-the-badge-from-a-pc). And it can
be reflashed over USB without touching the button.

> **Warning.** Flashing replaces the badge's factory firmware, and a build
> for the wrong board can leave the display dark. Read
> [README.upstream.md](README.upstream.md) first: it explains how to tell
> the boards apart, how to save the factory firmware and how to get into the
> bootloader the first time. You do this at your own risk.

## What it shows

| Name | What you see |
|---|---|
| Fluid | A name ("TAX", or [your own](#your-own-name-for-fluid)) written in ink on a sheet of water (Jos Stam's fluid solver). One to three bright particles fly in like fighter jets and stir it away; when the first one hits, the camera floats up and rolls a little. At the end the name grows back and the camera comes down. The letters are in the font of FOSSASIA's Badge Magic app, widened (`tools/badgefun/font.json`, Apache 2.0, by way of [xecaz/badge.magic.xecaz](https://github.com/xecaz/badge.magic.xecaz)). |
| Life | Conway's Game of Life on a 128 × 64 grid. Opens flat, one cell per LED, then the camera tilts and flies out into an orbit. |
| Teapot | The Utah teapot in lines, spinning, with the camera leaning to and fro. Also a solid, raymarched teapot and a cube. (Called March before; the code still is.) |
| Road | A fast ride down a corridor with text on both walls. |
| Picture | A picture of your own: the view travels from its bottom up to the eyes, then goes in on one point until that fills the panel. (Called Roto before; the code still is.) |
| Swarm | A small formation shooter seen from above with a drifting camera. Plays itself until you take over. |
| Gasket | Sierpinski triangles covering a plane, with a roaming camera. |
| Sponge | A flight through the tunnels of an endless Menger sponge, raymarched, lit by one light flying ahead. |
| Ship | The same sponge from a ship that weaves, rolls and fires pairs of lights that bounce off the walls. |
| Skim | A flight low over a single Menger cube. Shots fall toward it and bounce. |
| Bulb | The same over a ball cut from a Menger sponge that slowly warps. |
| Rocket | Fireworks over a ground of grid lines, seen by a hand-held camera under a few stars: one rocket (sometimes two or three) has its fuse glow, climbs leaning some way leaving glows in the air, and bursts into parts that may burst again, up to four times; every burst lights up the whole picture. Each round is drawn anew: how many parts, how long they burn, which glimmer, which are duds. |
| Mandel | Dives into two places of the Mandelbrot set, spinning. |
| Julia | Julia sets, turning slowly: from the plain disc of c = 0 the parameter glides to two well known values (Douady's rabbit, then strings of swirls that fill the panel's width) and back, in twelve seconds. |
| Link | The address of this repository rolling by, right to left. |
| Show | The reel: all of the above except Road, Sponge, Skim, Bulb and Julia, each for a fixed time, in this order: Fluid 8 seconds (the name and the stirring), Picture 9 (its tour once), Rocket 4 to 12 (one round of fireworks), Life 9, Teapot 6, Swarm 8, Gasket 6, Mandel 12 (6 at each of its two places), Ship 9, Link 11 (one pass): some 86 seconds in all. After switching on it opens, once, with three seconds of White (every LED lit) and three of Black. Each fades out and the next in. All but Fluid, Picture, Rocket and Link pick up where they left off. |
| Cal | Three test screens for judging the grey levels. |

The badge starts in **Show**. All of it is fixed-point arithmetic on a
60 MHz RISC-V core with 32 KB of RAM; frame rates run from about 12 (Bulb)
to 45 (Swarm, Mandel) pictures a second.

## Buttons

The board this was made on has two buttons. KEY1 is the one farthest from
the USB socket, KEY2 the one next to it.

A tap on KEY1 does something in most scenes. It works in the reel too, on
whichever scene is playing:

| Scene | KEY1 tap |
|---|---|
| Life | new random colony |
| Teapot | stop / continue the spinning |
| Road | change speed (fast, faster, slow) |
| Picture | switch between the tour and the picture tiled without end, turning and zooming |
| Swarm | take over the ship: it glides sideways and each tap turns it round |
| Gasket | stop / continue |
| Sponge | stop / continue |
| Ship | shoot a light |
| Skim | fire a pair of shots |
| Bulb | fire a pair of shots |
| Mandel | on to the next place |
| Julia | from the disc again |
| Fluid | write the name afresh |
| Link | from the start again |

The other presses:

| Press | What it does |
|---|---|
| KEY1 hold | In the reel: **off**. The panel goes dark and the badge switches off when you let go; KEY1 wakes it. In a scene started from the menu it keeps its own meaning where it has one: Life shows the brightness test bars, Teapot steps through line teapot, solid teapot and cube. |
| KEY2 tap | jumps to another scene |
| KEY2 hold 0.5 s | back to the menu |
| KEY2 hold 2 s | bootloader, for flashing |

In the menu, KEY1 and KEY2 step, holding KEY1 selects. The scenes are under
GAMES.

## Building

You need the MounRiver RISC-V GCC (`riscv-none-embed-`), which is not
included, and [wchisp](https://github.com/ch32-rs/wchisp) for flashing.

```sh
PREFIX=/path/to/RISC-V_Embedded_GCC/bin/riscv-none-embed- ./build.sh
```

`build.sh` builds for the board this was developed on: second generation,
USB-C, two buttons, LED line T on PB6 (`LED_T_PB6=1 KEY_COUNT=2`). For
another board set `BOARD`, with the options from
[README.upstream.md](README.upstream.md#building-and-flashing-per-hardware-variant):

```sh
BOARD="KEY_COUNT=2" ./build.sh
```

Only the board above has been tested with the effects. The grey levels
depend on the LED pin order of the board; on other boards they may need
work.

Each build gets the time of day as its version, and the badge shows it
("V 1351") for a second when it starts, so you can see that the new
firmware really is running.

### KEY1 wiring

Boards of this family wire KEY1 in two ways: pulling its pin to the supply,
or to ground. The firmware finds out by itself which one it is on, so the
upstream option `KEY1_ACTIVE_LOW` is gone. The method is taken from
[badge.magic.xecaz](https://github.com/xecaz/badge.magic.xecaz). It has only
been tried here on a board whose key pulls to the supply.

## Flashing

```sh
./flash.sh
```

The first time, the badge has to be put into its bootloader by hand (see
[README.upstream.md](README.upstream.md#installation)); the script waits for
it. From then on nobody has to touch the badge: the script sends `wch-ispT`
to the badge's USB serial port, the firmware starts the chip's bootloader,
and wchisp writes the new image. That takes about ten seconds.

How that works, for the curious: a restart is no use, because the bootloader
only stays if the boot pin is physically held. So the firmware copies the
bootloader from the chip's own flash into RAM, the way the bootloader's
start-up code does, replaces its three "is the pin held?" routines with one
that says yes, and jumps into it. The code is in `src/main.c`
(`enter_isp`). Two things to know:

- It recognises bootloader version 02.40 for the CH582 and ignores the
  command on anything else.
- A bootloader started this way does not give up after ten seconds. If a
  flash fails midway, the badge stays dark until `wchisp reset` or until USB
  is unplugged for a moment.

## Your own name for Fluid

Fluid opens with a name written in ink: "TAX" as it comes. To make it yours:

    python3 tools/badgefun/make_fluid_text.py Ada
    ./build.sh && ./flash.sh

Any printable ASCII character will do (capitals, small letters, digits,
signs; put a text with spaces in quotes), and the accented letters of the
Badge Magic app's font. The text is fitted to the panel by itself: three or
four letters are widened a little, five are set as the font has them, longer
ones are squeezed, which stays easy to read up to eight letters or so.
`--preview name.png` writes a picture to look at before flashing. The
result is `src/fluid_text.h`.

## Your own picture for Picture

The repository ships a test pattern. To use a picture of your own:

```sh
python3 tools/badgefun/make_texture.py photo.jpg --focus 0.6,0.57
./build.sh
```

This writes `src/roto_tex.h`, which git ignores. `--focus` is the point the
view goes in on at the end of its tour, as fractions of the width and height.

## How the display works

The panel is charlieplexed: 23 pins drive 484 LEDs, two columns at a time.
Grey levels come from eight bit planes with on-times in powers of two. The
effects draw into `gray_back`, `gray_publish()` turns that into ready-made
port masks, and the timer interrupt only applies them. The top of
`src/life.c` has the details, including the brightness curve: these LEDs are
far from linear, and very bright even at short on-times, so the range is
capped.

RAM is the tight resource. If you add state, check `_ebss` in the build
(`nm build/badgemagic-ch582.elf | grep _ebss`): it has to stay a few
kilobytes below the stack top at `0x2000b800`, or the badge restarts in a
loop.

## Watching the badge from a PC

The badge can send out every frame it shows, and once a second its own
figures, over the same USB cable it is flashed through. A small server on
the PC passes them on to any number of web browsers:

    badge --USB serial--> viewer.py --WebSocket, port 9001--> browsers
                              |
                              +-- the page itself, port 9000

### Setting it up

    pip install websockets
    python3 tools/badgefun/viewer.py        # then open http://localhost:9000

That is all: `viewer.py` finds the badge by itself (the first
`/dev/ttyACM*`) and finds it again after flashing or unplugging. On Linux
the user needs access to the serial port (the group `dialout` on most
systems). The page is served on all network interfaces, so a phone or
another PC on the same network can open `http://<this PC>:9000` too.

| Option | For |
|---|---|
| `--host 127.0.0.1` | keeping the page to this PC |
| `--http 8000` | another port for the page; the WebSocket takes the one after it |
| `--port /dev/ttyACM1` | a badge on another serial port |

### What the page shows

- **The panel**, 44 by 11, in the LED colour you pick, with the name of the
  scene and the badge's build and frames a second below it. Frames are
  played by the badge's own clock, a tenth of a second behind, so they come
  as evenly as the badge showed them however unevenly they arrive.
- **Frames sent**, a slider: 0 for none, 1 for every frame (to begin with),
  N for one in N, up to 16. The choice is the badge's to carry out, and it
  holds for all pages that are open. With no page open the badge sends
  nothing, so nothing is lost by leaving the server running.
- **Badge, last second**: frames a second, and how the time of a frame
  divides between drawing, working out the LED timing and sending.
- **Memory**: bars for flash, RAM (code, variables, heap, stack) as the
  badge reports them.
- **Link**: bytes a second, how small the frames were packed, frames lost,
  and how far behind the badge the picture is played.

The page carries its own version and loads itself again when the page or
`viewer.py` has been changed; `viewer.py` then starts itself again too, so
both can be worked on while they run.

`tools/badgefun/reel.py` makes the reel play only some scenes, without
flashing: `reel.py rocket ship` for those two in a loop, `reel.py` for all
again.

### What goes over the wire

Sending is off until the PC asks for it with the four bytes `strm` and one
more: 0 for nothing, N for every N-th frame. From the badge come, mixed:

- once a second, sending or not, a line of text, `stat` followed by
  `name=value` pairs: the figures;
- frames: `a5 5a 'F' 'Z'`, the frame's number (2 bytes), how far the fade
  between scenes is, the scene's place in the reel, and when it was shown
  in milliseconds since the badge started (4 bytes); then the 704 bytes of
  the eight bit-planes (first the low byte of each of their 352 columns,
  then the high bytes), run-length packed. A byte c below 128 says that
  c + 1 bytes follow as they are; one from 128 up says that the next byte
  stands for c - 125 of itself. See `frame_out()` in `src/life.c` and
  `unpack()` in `viewer.py`.

Packed, a frame is on average a third of its size (from 3 % for a black
panel to 82 % for Gasket), but packing costs the badge 2 to 5 ms a frame,
so the frame rates are lower while a page watches. With the slider at 0
they are what they are without the PC.

## Licence and credits

Apache License 2.0, like the firmware it is based on
([LICENSE.md](LICENSE.md)).

- [FOSSASIA Badge Magic firmware](https://github.com/fossasia/badgemagic-firmware)
  and its contributors: everything this builds on. The full upstream history
  is kept in this repository.
- [badge.magic.xecaz](https://github.com/xecaz/badge.magic.xecaz): the
  automatic detection of the KEY1 wiring.
- WCH's libraries under `CH5xx_ble_firmware_library/` carry their own terms.
- Everything new here was written by an AI agent, Claude Code, under
  direction: see [Steven Spielberg coded](#steven-spielberg-coded).

Changes from upstream: the files `src/life.c`, `march.c`, `road.c`,
`roto.c`, `swarm.c`, `gasket.c`, `sponge.c`, `ship.c`, `skim.c`, `bulb.c`,
`mandel.c`, `cal.c`, `probe.c` and `life.h` are new; `src/main.c`,
`leddrv.c`, `button.c`, `power.c`, the fonts and the USB set-up code were
changed; `build.sh`, `flash.sh` and `tools/badgefun/` were added.

# wmtama - A Tamagotchi dockapp

wmtama is a 64x64 dockapp (Window Maker, AfterStep, Fluxbox/Openbox slit, ...)
emulating a first-gen Tamagotchi (P1) with
[TamaLIB](https://github.com/jcrona/tamalib/). The HAL, the key bindings and the
save format come from [TamaTool](https://github.com/jcrona/tamatool/).

Unlike TamaTool, there is no shell nor background picture: the whole tile is used
for the LCD and the 8 status/command icons, so that it stays readable at 64x64.

```
+----------------------------------+  3px of window manager tile (shaped window)
| +------------------------------+ |  1px bevel
| | food  light  game  medicine  | |  4 icons, 13x13
| |                              | |
| |  32x16 LCD, scaled to 56x28  | |
| |                              | |
| | bath  meter  discipline call | |  4 icons, 13x13
| +------------------------------+ |
+----------------------------------+
```

Like classic dockapps, the tile shows around a sunken 56x56 panel. The LCD is
32x16 and every column is used (clock, status screens...), so it is scaled 1.75x,
with a filter blending the lit and unlit colors (17 shades) to keep the pixels
evenly sized:

- `area` (default): each screen pixel gets the fraction of lit LCD area it
  covers. Sharp, with at most one blended pixel on each edge.
- `bilinear`: smooth, but soft edges.
- `nearest`: no blending, crisp but uneven (some LCD pixels are 1px wide/high).

## Building

```
$ nix-build          # result/bin/wmtama
$ nix-shell --run make
```

Only libX11 and libXext are needed, so a plain `make` works too if their headers
are installed.

## Usage

wmtama needs a Tamagotchi P1 ROM (not provided), in TamaTool's format
(16 bits big-endian per instruction). Either pass it with `-r`, or copy it to
`~/.local/share/wmtama/rom.bin`.

```
$ wmtama -r tama.b
```

In Window Maker, the dockapp first appears as an app icon: since the dockapp uses
the whole tile, drag it to the dock with **Alt+drag** (a plain drag is a button press).

The emulation state is loaded at startup, and saved every minute, on exit
(SIGTERM, SIGINT, SIGHUP, window closed) and if the X server goes away. It goes to
`~/.local/state/wmtama/<rom name>.state` by default (see `-s` and `-n`). Like with
TamaTool, time is frozen while wmtama is not running.
The file format is TamaTool's one, with the display memory appended (TamaTool
ignores it), so saves can be exchanged with TamaTool (`tamatool -l file`).

### Controls

| Tamagotchi        | Keyboard     | Mouse         |
|-------------------|--------------|---------------|
| A (select)        | Left arrow   | Left button   |
| B (execute)       | Down arrow   | Middle button |
| C (cancel)        | Right arrow  | Right button  |
| Tap sensor        | Space        |               |
| Speed 1x/10x/max  | f            |               |

Docked windows never get the keyboard focus from the window manager, so wmtama
takes it while the pointer is over it, and gives it back when the pointer leaves
(disable with `-F`).

Short clicks/key presses are stretched to 100 ms, otherwise the ROM may miss them.

### Options

```
-r | --rom <path>      The ROM file to use
-s | --state <path>    State file
-n | --no-state        Do not load nor save any state (a new egg every time)
-d | --display <name>  X display to use
-w | --windowed        Run in a normal window instead of a dockapp
-F | --no-focus        Do not grab the keyboard focus on hover
-b | --bell            Ring the X bell when the Tamagotchi beeps
     --on <color>      Color of the lit pixels (default #40f040)
     --off <color>     Color of the unlit pixels (default #0c300c)
     --filter <name>   LCD scaling filter: area (default), bilinear or nearest
     --bg <color>      Background color (default #000000)
-v | --verbose         Show information messages
```

There is no sound output: the bevel flashes while the Tamagotchi beeps
(and `-b` rings the X bell).

## License

GPLv2 or later, like TamaLIB and TamaTool (see `COPYING`). `lib/` is an
unmodified copy of TamaLIB (commit aebea04, the one used by TamaTool).

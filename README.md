# BatTerminal

A small terminal emulator for Linux, written from scratch in C with [raylib](https://www.raylib.com/).

![BatTerminal running in a dark red window](screenshot.png)

I built it to learn how terminals work: how a program talks to a shell, what escape codes are, and how text ends up on the screen.

## Features

- Runs your normal shell, and full-screen programs like `vim` and `less`
- 16 text colours, with a theme you can edit
- 10,000 lines of scrollback
- Resizable window
- Select, copy and paste

## Build and run

With [Nix](https://nixos.org/) (flakes enabled):

```sh
git clone https://github.com/Loui510s/BatTerminal.git
cd BatTerminal
nix develop
gcc -Wall -Wextra -g terminal.c -o batterminal $(pkg-config --cflags --libs raylib)
./batterminal
```

Without Nix, install `gcc`, `pkg-config` and `raylib`, then run the last two commands.

Start it from the project folder, because it loads the font from there.

## Keys

| Key | Action |
|---|---|
| Mouse wheel | Scroll |
| Shift + PageUp / PageDown | Scroll one page |
| Drag with the mouse | Select text |
| Ctrl + Shift + C | Copy |
| Ctrl + Shift + V | Paste |

## Change the theme

The colours are in the `theme` list in `terminal.c`, written as red, green, blue and opacity. `window_background`, `cursor_color` and `selection_color` are set separately. Compile again to see your changes.

## How it works

1. `forkpty()` starts a shell connected to a pseudo-terminal (PTY).
2. Key presses are written to the PTY, and the shell's output is read back.
3. `put_char()` and `run_csi()` read that output, including escape codes such as `ESC[31m` for red.
4. The result is stored in a grid of cells, each with a letter and its colours.
5. raylib draws the grid 60 times a second.

## Not supported yet

- Characters outside ASCII, such as `æøå` and line-drawing symbols
- Restoring the old screen after quitting programs like `vim`
- Safe multi-line paste: each pasted line runs straight away
- Re-wrapping long lines when the window gets narrower

## Font

[Overpass Mono](https://github.com/RedHatOfficial/Overpass) Light, under the SIL Open Font License.

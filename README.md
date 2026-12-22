# BatTerminal

A small terminal emulator for Linux, written from scratch in C with [raylib](https://www.raylib.com/).

![BatTerminal running in a dark red window](screenshot.png)

I built it to learn how terminals work: how a program talks to a shell, what escape codes are, and how text ends up on the screen.

## Features

- Runs your normal shell, and full-screen programs like `vim` and `less`
- 16 theme colours you can edit, plus 256 colours and true colour
- Unicode text such as `æøå`, line drawing and block graphics
- 10,000 lines of scrollback
- Resizable window that re-wraps long lines
- A separate screen for programs like `vim`, so your old text comes back afterwards
- Select, copy and paste, without pasted lines running by themselves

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
| Mouse wheel | Scroll (moves the cursor in `vim` and `less`) |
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

- Emoji and other characters the font doesn't have (shown as `?`)
- Mouse clicks inside programs like `vim` and `htop`
- Italic and underlined text
- Tabs and split windows

## Font

[Overpass Mono](https://github.com/RedHatOfficial/Overpass) Light, under the SIL Open Font License.

# Scripted runs

Frame-timed input scripts for the game's `--script` option. The parity reports in `docs/parity/` cite them as the
scripted checks behind their entries. Each run writes screenshots (`shot` lines) relative to the working directory;
inspect them by eye.

Always run them against the test game directory, never the real `1.12.2/saves`:

    build/slopcraft --gamedir build/testgame --new-world <name> <seed> --script tests/scripts/<script>.txt

`sh tools/testworlds.sh` creates `build/testgame` (see `tests/testworlds.h` for what is in it); `--new-world`
adds a throwaway world of its own beside the ones the tests use.

`build/slopcraft-headless` (from `make headless`) runs the same scripts with no window system and no GL under it at
all, so a scripted run can share the machine with whoever is using it, or run on a machine with no display at all.
Everything but the drawing happens: the world ticks, the commands run, the GUI lays itself out, the sounds are
mixed. The `shot` lines still write a PNG, but nothing is rasterised, so it is a flat rectangle of the colour the
frame cleared to — screenshots to inspect by eye have to come from the windowed build.

`gui_cred.txt`, `gui_lan.txt` and `hud6.txt` start on the main menu, so run them without `--new-world`.
`gui_lan.txt` expects a LAN announcement on 224.0.2.60:4445 (`python tests/scripts/lan_send.py`).

| Script | Checks |
|---|---|
| `hud1.txt` .. `hud6.txt` | HUD: absorption and poison hearts, effect icons, pumpkin blur, F3 layout, tooltips, game over, language screen |
| `gui_spec.txt` | spectator menu (open, select, scroll, close) and subtitles |
| `gui_cred.txt` | credits from the main menu's copyright line, end poem scrolling |
| `gui_cmd.txt` | command block editor (modes, conditional, output toggle) |
| `gui_struct.txt` | structure block editor in every mode |
| `gui_rb.txt` | recipe book alternatives overlay |
| `gui_lan.txt` | LAN world discovery in the multiplayer list |
| `gui_misc.txt` | hotbar pop animation, error screen ignoring Escape |
| `items1.txt` | buckets, item use and inventory |
| `worldgen1.txt`, `worldgen2.txt` | spectator fly-overs of villages, huts, mesa, monuments, mansions (seed 1234567890123) |

Script lines are `<frame> <op> <args>`: `key`, `keyup`, `down`, `up`, `char`, `mouse`, `look`, `cmd`, `shot`, `quit`,
and the developer ops `wheel`, `cheats`, `pickup`, `sound`, `open`, `freeze` (hold the world still with no screen
over it) and `glpath NAME 0|1` (switch one of the GL fast paths of `src/render_gl.h`) - see `script_run` in
`src/game.c`. `freeze` and `glpath` together draw one frame both ways for a pixel-by-pixel comparison. `pngdiff.py A.png B.png [DIFF.png]`
compares the two shots (differing pixels, the largest channel difference, a histogram, a diff image).

## `settle` before a screenshot

A script's frames advance with the frame counter; the world does not. On a loaded machine terrain can still be
generating hundreds of frames in, and a `shot` taken then captures sky, the HUD and the held item over an empty
world — which reads as a rendering bug and has been reported as one more than once. `settle [sections] [timeout]`
holds the script until the visible section count stops changing, then shifts the remaining operations by however
long it waited, so their spacing is preserved. Use it after the world opens and before the first `shot`.

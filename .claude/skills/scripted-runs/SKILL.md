---
name: scripted-runs
description: Drive the SlopCraft client or server from an input script to test behaviour and take screenshots without ever showing a window - scratch game directories, the --script format, reading results back from the log, GUI click coordinates, and the traps that make a scripted click silently do nothing. Use for any check that needs the running game rather than a unit test.
---

# Scripted runs

A unit suite in `tests/` is the first choice. When the thing to check only exists in the running game (a screen, a
walk through a portal, what a mod does on a server), drive the game by script and read the result back.

## The rules that apply to every run

- `--no-show` on every client run. The window exists and is rendered into, and is never shown, focused or fronted.
  The headless build (`make headless`) needs no flag and draws nothing.
- A scratch game directory under `build/`, made for the test: `--gamedir build/tmp/<name>`. Never the default game
  directory, never an existing `saves/`, never a player's `mods/`.
- `--frames N` so the run ends by itself even if the script does not reach its `quit`.
- One run at a time. Start nothing in the background that you do not stop by PID before finishing.
- Never `GALLIUM_DRIVER=d3d12`. For real pictures without a GPU or a window, build the terminal front end with the
  software rasteriser (`TTY_GL=soft make tty`) and take the shots there.

## A run

```sh
build/slopcraft --root . --gamedir build/tmp/mytest --new-world t 12345 \
    --script build/tmp/mytest/script.txt --frames 4000 --no-show > build/tmp/mytest/run.log 2>&1
```

- `--new-world NAME SEED` creates a world and opens it. `--world NAME` opens one a previous run made, which is how
  save and reload is tested: two runs over the same game directory.
- `--connect 127.0.0.1:PORT` joins a dedicated server started with `build/slopcraft-server --root . --dir DIR`.
  The server needs `eula.txt` and `server.properties` in its directory; make the client's player an operator
  through `ops.json` when the script issues commands. `tests/run.sh` (`portal_dedicated`) is a complete example,
  including stopping the server through its console instead of killing it.
- `--no-mods` makes the client exactly vanilla. Mods under test are copied into `<gamedir>/mods/`.
- `--width`, `--height` fix the window size, which fixes GUI coordinates.

## The script

One operation per line, prefixed by the frame it runs on; frame numbers must increase.

```
2   cheats 1
4   cmd gamemode creative
6   cmd fill ~-1 ~ ~-3 ~5 ~3 ~3 minecraft:air
10  look 0 20
20  down 1
24  up 1
30  settle
40  shot build/tmp/mytest/after.png
50  quit
```

The manual lists every operation and its arguments (`docs/manual/ch/03-running.tex`, "The scripting harness"),
and `make envcheck` keeps that list complete. Worth knowing beyond the obvious ones: `settle` waits until the
visible sections stop changing, `leave` and `join` close and reopen the world inside one run, `mouse x y` and
`down`/`up` click in screens, `glpath NAME 0|1` switches a GL path, and `mem` logs memory. `tests/scripts/` and `tests/*/` hold scripts to copy from; the tables in
chapter 17 say what each checks.

On Windows give `shot` a path the Windows runtime understands (`build/...` relative, or `C:/...`), not `/c/...`.

## Reading the result

A screenshot is evidence for a person, not a check. Make the run assert something a script can read:

- Chat output lands in the log as `[CHAT] ...`. A test mod that answers a command with the state you care about
  (position, dimension, inventory, a list of portals) turns the log into the check; `tests/portal/ptest` and
  `tests/vehicles/vtest` are examples.
- The integrated and dedicated servers log what they did; grep for the line.
- Exit status: a scripted run that crashes or hits a fatal error exits non-zero.

Wire the run into `tests/run.sh` as part of a suite when it should keep passing.

## Traps

- **The player spawns inside tall grass or a double plant.** The crosshair ray starts inside the plant, a click
  hits the plant, and nothing happens. Translucent green panels in a screenshot are that plant from inside, not a
  rendering bug. Start every click test by clearing the area *including the player's own column*:
  `cmd fill ~-1 ~ ~-3 ~5 ~3 ~3 minecraft:air`.
- **A click must span a tick**: put the `up` a few frames after the `down`. A down and up in the same frame is
  not a click the game sees.
- **Shift-clicks from a script** need the script's own `key` operation to hold shift; where that is not enough, use
  two plain clicks (pick up, then put down).
- **GUI coordinates depend on window size and GUI scale.** A container is centred, so compute slot positions from
  the size you passed. Copy an `options.txt` with the scale you assume into the game directory.
- **A world just created is still streaming.** Use `settle` before a shot of terrain, and give light time
  before judging brightness.
- **Mod textures that a script generates** (`make example-mods`) are missing from a mod copied straight out of
  `docs/examples/mods/`; a magenta-and-black item in a shot is that, not a bug.
- **A Windows Firewall prompt** may appear the first time a server build listens. Leave it alone; loopback tests
  work without answering it.

## Screenshots worth keeping

Take one before and one after for a visual fix, at the same camera, and name them so. Keep them under `build/`.
They may show absolute paths of the scratch directory; never copy one into the repository or a report without
looking at it.

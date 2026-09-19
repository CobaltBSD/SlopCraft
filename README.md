# SlopCraft

A from-scratch C99 reimplementation of the Minecraft 1.12.2 client with Xlib (GLX/sndio, OpenBSD) and Win32
(WGL/waveOut) front ends. It uses the original game files in this directory at runtime (the 1.12.2 client jar for
textures, models, blockstates, loot tables and recipes; the asset index for sounds and languages) and reads and
writes vanilla 1.12.2 saves (Anvil region files, level.dat, player data). No Java or third-party C libraries are
used: zip/inflate, PNG, JSON, NBT, Ogg Vorbis, AES/SHA-1 and all game logic are implemented in `src/`.

Behaviour is ported from the decompiled, MCP-named 1.12.2 source (`tools/src-mcp`, generated statically with
`tools/remap.py` and CFR).

## Building

OpenBSD (the primary Unix target — X11 and sndio are in base, no packages needed):

    ./build.sh            # produces build/slopcraft

`build.sh` uses `gmake` when it is installed and otherwise compiles the sources directly, because OpenBSD's `make`
is not GNU make. With gmake:

    gmake                 # same build; gmake AUDIO=alsa forces the ALSA backend instead of sndio

Other Unix systems (Linux, FreeBSD, NetBSD) build the same way; ALSA is the default backend outside OpenBSD and
NetBSD, and X11/GL development packages must be installed.

Windows (Git Bash, bundled llvm-mingw toolchain):

    ./build.sh            # produces build/slopcraft.exe

### OpenBSD notes

* X11 headers and libraries are taken from `/usr/X11R6`, and ports headers from `/usr/local`.
* Audio goes through sndio (`-lsndio`); the backend reopens the device if `sndiod` restarts.
* After the window, assets and audio device are up, the process calls `pledge(2)` with
  `stdio rpath wpath cpath flock unix inet dns prot_exec drm audio` — `prot_exec` for Mesa's llvmpipe JIT, `drm`
  for direct rendering, `audio` for sndio, `unix` for the X11 and sndiod sockets, `inet`/`dns` for multiplayer.
  Set `SC_NO_PLEDGE=1` to skip it (for example when debugging a driver that needs more).
* `unveil(2)` is deliberately not used: Mesa loads drivers and shader caches from paths that vary per system.

Cross-checking the Unix front end from another OS: `build/unixstubs` holds minimal X11/GLX/sndio/ALSA headers and
`build/unixcheck/*.c` wrappers, so `clang -fsyntax-only -Isrc -Ibuild/unixstubs build/unixcheck/check_x11.c`
type-checks `platform_x11.c` and `audio_sndio.c` without an X11 installation. They are for syntax checking only.

## Running

    build/slopcraft                      # main menu; saves are in 1.12.2/saves, options in 1.12.2/options.txt
    build/slopcraft --world "My World"   # load a save directly

Useful developer flags: `--gamedir DIR` (use another game directory), `--new-world NAME SEED`,
`--exec "/command"`, `--script FILE` (frame-timed input: `key`, `down`, `up`, `look`, `cmd`, `shot`, `quit`),
`--frames N --screenshot out.png`.

Environment variables: `SC_PROFILE=1` prints a per-frame timing breakdown, `SC_NO_OCCLUSION=1` disables the
VisGraph occlusion culling, `SC_NO_FACEGROUPS=1` disables back-face group skipping (both for comparison), and
`SC_NO_PLEDGE=1` is described above.

## Performance

The renderer targets OpenGL 1.1, so it runs on software rasterisers (the development machine has only Windows'
"GDI Generic" GL). Two culling passes keep that usable: vanilla's VisGraph flood fill skips sections sealed off
from the camera, and each section's quads are grouped by facing so groups pointing away from the camera are never
submitted. Together they cut the development machine's frame time about three-fold.

## Tests

Headless tests live in `tests/` (core formats, models, physics against vanilla reference values, chunk meshing
and ambient occlusion, world generation, Vorbis decoding, networking, mobs, tile entities, maps and books,
advancements and statistics, redstone). Each file's header shows its build command; run them from `build/` so they
find the game files one directory up.

## Status

See the project notes produced during development for what is complete and what is simplified; notable gaps are
listed at the end of each module's header comment.

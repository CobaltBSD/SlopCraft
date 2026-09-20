# SlopCraft

A from-scratch C99 reimplementation of the Minecraft 1.12.2 client with Xlib (GLX/sndio, OpenBSD) and Win32
(WGL/waveOut) front ends. It uses the original game data as plain files, with no jar read at run time: `resources/` holds the
default resources imported once from the 1.12.2 client jar (textures, models, blockstates, loot tables, recipes),
`assets/` the asset index and objects (sounds and languages). It reads and writes vanilla 1.12.2 saves (Anvil
region files, level.dat, player data). No Java or third-party C libraries are
used: zip/inflate, PNG, JSON, NBT, Ogg Vorbis, AES/SHA-1 and all game logic are implemented in `src/`.

Behaviour is ported from the decompiled, MCP-named 1.12.2 source (`tools/src-mcp`, generated once, statically, with
`tools/remap.py` and CFR; neither the jars nor a JVM are needed to build, run or test the client).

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
* `pledge(2)` is opt-in: with `SC_PLEDGE=1`, once the window, assets and audio device are up, the process pledges
  `stdio rpath wpath cpath tmppath flock unix sendfd recvfd inet dns prot_exec drm audio`. `prot_exec` is for
  Mesa's llvmpipe JIT, `drm` for direct rendering, and `audio` for sndio. `unix`, `sendfd` and `recvfd` cover the
  X11 and sndiod sockets and the DRI3 file descriptors Mesa passes over them, and `inet`/`dns` are for
  multiplayer. It is off by default because the promises a GL driver needs vary between systems.
* `unveil(2)` is deliberately not used: Mesa loads drivers and shader caches from paths that vary per system.

Cross-checking the Unix front end from another OS: `tools/unixcheck/stubs` holds minimal X11/GLX/sndio/ALSA headers and
`tools/unixcheck/*.c` wrappers, so `clang -fsyntax-only -Isrc -Itools/unixcheck/stubs tools/unixcheck/check_x11.c`
type-checks `platform_x11.c` and `audio_sndio.c` without an X11 installation. They are for syntax checking only.

## Setup

The default resources are imported once from a vanilla `minecraft-1.12.2-client.jar` (the only time a jar is read;
only the files under `assets/` and the root `pack.png` are copied, no classes):

    build/slopcraft --import-jar /path/to/minecraft-1.12.2-client.jar

This writes `resources/assets/...`, `resources/pack.png` (the Default entry's icon in the resource pack screen,
which `DefaultResourcePack.getPackImage` reads from the jar root) and `resources/index.txt` (the file list in the
jar's order, which fixes the
order recipes and advancements load in, as in the Java client). The root directory then needs only `resources/`,
`assets/` (`indexes/1.12.json` and `objects/`, from a vanilla installation) and the game directory `1.12.2/`.

## Running

    build/slopcraft                      # main menu; saves are in 1.12.2/saves, options in 1.12.2/options.txt
    build/slopcraft --world "My World"   # load a save directly

`--username NAME` sets the name sent when joining a server (default `Player`), the same argument
`net.minecraft.client.main.Main` takes from the launcher; `SLOPCRAFT_USERNAME` is a fallback. A server that knows
your account under a different spelling will refuse the default.

Useful developer flags: `--gamedir DIR` (use another game directory), `--new-world NAME SEED`,
`--exec "/command"`, `--script FILE` (frame-timed input: `key`, `down`, `up`, `look`, `cmd`, `shot`, `quit`),
`--frames N --screenshot out.png`.

Environment variables: `SC_PROFILE=1` prints a per-frame timing breakdown (`SC_PROFILE_CPU=1` alongside it drops
the `glFinish` calls, so the buckets measure CPU submission instead of GPU time), `SC_NO_OCCLUSION=1` disables the
VisGraph occlusion culling, `SC_NO_FACEGROUPS=1` disables back-face group skipping (both for comparison), and
`SC_PLEDGE=1` is described above.

## Resource packs

Zip files and folders holding a `pack.mcmeta` in `1.12.2/resourcepacks` are listed by the resource pack screen and
stack over the default resources, top pack first, as vanilla's `ResourcePackRepository` does (including the
`pack_format` 2 `LegacyV2Adapter`).

A server may also send a pack. The server entry's "Server Resource Packs" setting behaves as in vanilla — enabled,
prompt or disabled — and the answer is written back to `servers.dat`. `level://` packs, which a world sends from its
own save folder, are applied; `http://` and `https://` URLs are answered with `FAILED_DOWNLOAD`, because there is no
HTTP or TLS code here and writing a TLS stack is out of scope for this project. The pack a server sends is applied
above every selected pack and never appears in the resource pack screen, as in vanilla.

## Performance

The renderer targets OpenGL 1.1, plus `ARB_vertex_buffer_object` when the driver offers it, so it still runs on a
software rasteriser. Two culling passes keep that usable: vanilla's VisGraph flood fill skips sections sealed off
from the camera, and each section's quads are grouped by facing so groups pointing away from the camera are never
submitted. Measured on Windows' "GDI Generic" GL, together they cut frame time about three-fold.

Section meshes are built on a pool of chunk batcher threads, as vanilla's `ChunkRenderDispatcher` does, leaving the
game thread only the upload: chunk update time per frame is 0.1–1.5 ms instead of 2.6–7.8 ms. World generation is
still on the game thread under a 10 ms per-frame budget, so heavy terrain streaming shows up as terrain arriving
later rather than as a stutter.

Two limits are not the client's: with vsync on, the swap is paced by the session (29 fps against 55–78 fps with it
off, same build and world, in a remote desktop session), and audio latency below the mixer belongs to the host
audio stack — the client reaches the mixer in about 1 ms and its output ring adds 93 ms, but a redirected "Remote
Audio" device buffers far more on top.

## Tests

Headless tests live in `tests/` (core formats, models, physics against vanilla reference values, chunk meshing
and ambient occlusion, world generation, Vorbis decoding, networking, server handshake and status ping, mobs,
tile entities, maps and books, advancements and statistics, redstone). Each file's header shows its build command.

Most of them expect to run from `build/`, so they find the game files one directory up. The exceptions take the
game root as an argument and default it to the current directory, so they run from the project root instead:
`test_core`, `test_vorbis`, `test_sound_mix`, `test_gen`, `test_net`, `test_deflate` and `test_saves`. Running a
test from the wrong directory fails with missing assets rather than a real defect.

`test_saves` walks every chunk of every region file, which takes hours over a large world; its third argument
bounds that (`test_saves build/testgame/saves - 2`). `test_platform` opens a window and runs until it is closed,
and `test_sound_play` needs an audio device.

## Status

See the project notes produced during development for what is complete and what is simplified; notable gaps are
listed at the end of each module's header comment.

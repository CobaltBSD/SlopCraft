# SlopCraft

A from-scratch C99 reimplementation of the Minecraft 1.12.2 client with Xlib (GLX/sndio, OpenBSD) and Win32
(WGL/waveOut) front ends. It uses the original game data as plain files, with no jar read at run time: `resources/` holds the
default resources imported once from the 1.12.2 client jar (textures, models, blockstates, loot tables, recipes),
`assets/` the asset index and objects (sounds and languages). It reads and writes vanilla 1.12.2 saves (Anvil
region files, level.dat, player data). No Java is used: zip, JSON, NBT, AES/SHA-1 and all game logic are
implemented in `src/`, and DEFLATE, PNG, Ogg Vorbis and RSA come from four system libraries — see
[Required system libraries](#required-system-libraries). Nothing is vendored and there is still no configure step;
on Windows `make deps` builds the four into `tools/deps/` once.

Behaviour is ported from the decompiled, MCP-named 1.12.2 source (`tools/src-mcp`, generated once, statically, with
`tools/remap.py` and CFR; neither the jars nor a JVM are needed to build, run or test the client).

## Building

`make`, and nothing else. There is no build script and no configure step; the same command builds the client on
Windows, Linux, FreeBSD, OpenBSD and NetBSD:

    make                  # produces build/slopcraft (build/slopcraft.exe on Windows)
    make -j8              # eight jobs; plain make already runs one job per CPU when the make has -j

The `Makefile` is strictly POSIX — no conditionals, no wildcards, no `$(shell)`, none of GNU make's functions, no
`:=`/`?=`/`+=` and no `make -C` — so OpenBSD's own `make` builds it, as do GNU make and the mingw32-make bundled
with the Windows toolchain. So do `java/Makefile` and `docs/manual/Makefile`, which the root one runs with
`make -f java/Makefile ROOT=.` and `cd docs/manual && make`.

Supported makes are GNU make (3.81 or newer), the BSD makes, and any make that follows POSIX.1-2017. The last is
tested rather than assumed: every target that builds on Windows (`make`, `windows`, `forge` with the full Java shim
and the test mods, `headless`, `server`, `server-check`, `tty`, `testworlds`, `clean`, and the recursion into
`java/` and `docs/manual`) has been built with [pdpmake](https://frippery.org/make/), a public-domain make that
implements the standard and nothing more, in its strictest mode: `PDPMAKE_POSIXLY_CORRECT` set (no extensions)
and `PDPMAKE_PRAGMAS="posix_2017 target_name"` (the 2017 standard rather than 2024). `target_name` is the one
liberty taken: POSIX.1-2017 only promises target names made of letters, digits, `.` and `_`, so `src/world.o` and
`server-check` need it; POSIX.1-2024 allows `/` and `-`, and no make has ever refused them. What strictness means
for anyone editing the Makefiles: every recipe line runs under `sh -e`, macros go before the target on a `make`
command line, `#` in a recipe starts a comment, `.PHONY` does not exist in 2017 (a target named like an existing
file needs a `FORCE` prerequisite — see `docs`), and `$(MAKE)` may be the plain word `make`.

Parallel builds: `-j` is POSIX.1-2024, not 2017. The platform targets ask the make that runs them whether it takes
`-j` and use one job per CPU when it does; a make that does not (pdpmake in 2017 mode, say) builds one job at a
time instead of failing. With GNU make or a BSD make the build is therefore parallel with no option at all;
`make -j8` names the job count instead, and `make -j1` asks for one job at a time.

What POSIX make cannot do is detect the front end. What it can do is run shell: the default target's recipe looks
at `uname`, works out the front end and re-runs make on the plain `exe` target with the macros set. Naming a front end
yourself skips the detection:

    make windows          # WGL + waveOut
    make linux            # Xlib + GLX + ALSA   (make freebsd is the same)
    make openbsd          # Xlib + GLX + sndio  (make netbsd is the same)
    make headless         # no window system and no GL at all (see "Headless builds")
    make tty              # no window system either, but a picture: EGL where there is one, this tree's own
                          #   rasteriser where there is not, and ANSI colour in a terminal (see "The terminal
                          #   front end")
    make drm              # Linux or OpenBSD on a bare console: DRM/KMS mode setting with no X server and no
                          #   terminal (see "The DRM console front end")
    make server           # build/slopcraft-server: the standalone (dedicated) server, with no window system, no
                          #   GL and no audio backend at all (see "Running a server")
    make server-check     # the same, plus a check of the binary's imports that it really has none of the three
    make forge            # the same client with the optional Forge layer compiled in (see "Mods")
    make clean
    make docs             # the LaTeX manual, docs/manual/manual.pdf

Every macro can be overridden on the command line, and an override is passed through to the second make untouched;
only the ones left alone are filled in by the detection:

    CC              the compiler (cc; on Windows clang or gcc when there is no cc on PATH)
    CFLAGS          warnings, optimisation, -Isrc; not platform specific
    PLATFORM_OBJ    src/platform_x11.o or src/platform_win32.o
    AUDIO_OBJ       src/audio_sndio.o, src/audio_alsa.o or src/audio_win32.o
    PLATFORM_LIBS   the link libraries and -L paths for that combination
    OSFLAGS         extra compiler flags: include paths, feature-test macros
    EXE             the executable (build/slopcraft; Windows appends .exe when the name has none)
    LIBFLAGS        the -I for the required system libraries; empty means "look for them"
    LIBLIBS         their link flags; empty means the same
    RES_OBJ         Windows only: the resource object carrying the executable's icon
    WINDRES         the resource compiler that builds it

    make CC=gcc           # build with gcc instead
    AUDIO=alsa make       # force the ALSA backend on a system that would pick sndio

Objects are built beside their sources, which is the only layout a POSIX inference rule can produce. Every object
depends on every header, so touching a header rebuilds the tree and touching one source rebuilds one object.

### Required system libraries

Four modules are built on a system library and need it. There is no second implementation of any of them in the
tree and nothing is vendored, so these four are prerequisites of a build.

| Library | Used by | Why |
| --- | --- | --- |
| zlib | `src/compress.c`, the DEFLATE codec | Vanilla's `java.util.zip.Deflater` *is* zlib. Linking the real one reproduces the region-file and NBT bytes by construction rather than by porting `deflate_slow` and hoping; `tests/test_deflate.c` checks byte equality against worlds vanilla wrote. |
| OpenSSL or LibreSSL | the RSA half of `src/net_crypto.c` | The bignum, the PKCS#1 v1.5 padding and the DER reader run on bytes a server chooses, before the player has trusted anything. The library's are audited and constant-time; a hand-written Montgomery ladder was not. SHA-1 and AES-CFB8 are still written out in that file: they are straight-line transforms over fixed-size buffers, checked against the FIPS known answers. |
| libpng | `src/png.c` | The decoder is handed images from resource packs, servers and server icons and sizes allocations from them. |
| libogg + libvorbis | `src/vorbis.c` | Same reason, one step further out: a resource pack is a zip a stranger wrote and its `.ogg` files reach the decoder. Nothing compares audio samples with vanilla, so the reference decoder satisfies the same contract. |

Two more make it faster and are optional too: **libdeflate** (every inflate, and the network's deflate) and
**libspng** on **zlib-ng** (PNG decoding). `make fastlibs` builds them from sources already unpacked under
`tools/deps/src` into `build/deps`, where the build finds them; without `build/deps` the build is what it was.
Neither changes a saved byte or a pixel (the manual's chapters 2, 5 and 16 have how, and what they measured).

There is a fifth, and it is the only one that is optional for what it does rather than for speed: **LuaJIT**,
the runtime behind the Lua modding API (`src/mods.c`, and "Mods" below). When the probe finds it the build defines `SC_HAVE_LUA` and mods load; when it
does not, the build says so once and carries on, and the client is exactly the client it was. Optional rather
than required because LuaJIT is not packaged everywhere, has no port for every architecture this tree targets,
and nothing in vanilla behaviour depends on it.

Finding them is part of the default target's recipe, not a configure step: for each library it asks `pkg-config` if
there is one, and either way compiles and links a two-line probe with the same compiler and platform flags the
client is about to be built with. It prints what it linked:

    $ make
    make: system libraries: -lz -lssl -lcrypto -lpng -lz -lvorbisfile -lvorbis -logg -lm

A library it cannot find stops the build with a message naming it and saying where to get it. The answer is part
of the `build/.mode` stamp, so changing it rebuilds the tree rather than linking objects compiled against two
different sets of headers. To say where they are yourself:

    make LIBFLAGS=-I/opt/include LIBLIBS='-L/opt/lib -lz -lssl -lcrypto -lpng -lvorbisfile -lvorbis -logg'

Packages, where they are not already in base:

    Debian / Ubuntu    apt install zlib1g-dev libssl-dev libpng-dev libvorbis-dev libluajit-5.1-dev
    OpenBSD            pkg_add png libvorbis luajit   # zlib and LibreSSL are in base
    FreeBSD / NetBSD   pkg install png libvorbis openssl luajit
    Windows            make deps

(LuaJIT last on each line: leave it out and everything still builds, without the mod loader. On OpenBSD it has
to be a package built since October 2025, or the client turns the mod loader off at start-up and says why — see
the OpenBSD notes below.)

#### Windows: `make deps`

`make deps` is for Windows and nothing else. Linux and the BSDs all ship these four as packages — use the line for
your system from the table above and go straight to `make`; running `make deps` there would build a second private
copy of libraries the system already has, and the probe would find the system ones first anyway.

Windows has no package manager to ask and the bundled toolchain ships none of the four, so `make deps` builds them:

    make deps             # once; ten minutes or so from nothing, most of it downloading
    make deps-clean       # throw the whole thing away again

Measured here: about six minutes of compiling, of which LibreSSL is five, and the rest is fetching 50MB of
tarballs. Re-running it when everything is already built takes ten seconds and builds nothing. `tools/deps` ends
up around 120MB, most of that the unpacked source; `make deps-clean` removes all of it.

It runs `tools/deps/fetch.sh`, which downloads the five tarballs named in `tools/deps/manifest.txt` — zlib, libpng,
libogg, libvorbis and LibreSSL — and builds each one **from source with the same bundled clang the client is built
with**, into `tools/deps/include` and `tools/deps/lib`. Nothing prebuilt is downloaded: a prebuilt MSYS2 or vcpkg
binary would have to be taken on trust and would have been linked by a different toolchain, whereas anything built
here has the ABI of the compiler that is about to link it, and `libpng`'s own `pngtest` is run as a check before it
is installed. Re-running skips anything already built at the version in the manifest, so it is cheap to repeat;
bumping a version in the manifest rebuilds that one library. LibreSSL rather than OpenSSL because its CMake build
needs nothing but `cmake` and `make`, while OpenSSL's wants Perl and its own Configure machinery — the client uses
only `libcrypto`, and that part of the two is the same API.

The libraries are **static** (`.a`), so `build/slopcraft.exe` carries them inside it and imports nothing but the
Windows system DLLs. There is no `zlib1.dll`, no `libpng16-16.dll` and no MinGW runtime to ship beside the
executable, and you can check that with the toolchain's own `llvm-readobj --coff-imports build/slopcraft.exe`.

What it is verified against, and what that does and does not prove: `manifest.txt` pins an exact SHA-256 for every
tarball, copied from the project's published checksum list, and `fetch.sh` refuses to unpack a download that does
not match. Because the manifest is in the repository, a tarball that changed upstream cannot change what gets built
here without a visible diff. Three of the five (zlib, libvorbis, LibreSSL) also publish a detached GPG signature;
`fetch.sh` checks it when `gpg` is installed, against the key fingerprint pinned in the manifest, and a signature
from any other key is a hard failure. For those three the check is genuinely independent, because `fetch.sh`
fetches the key by that fingerprint from a public keyserver — `keyserver.ubuntu.com`, falling back to
`keys.openpgp.org` — rather than from the host that served the tarball. For libogg, which upstream no longer
signs, the checksum list and the tarball come from the same host, so the hash alone proves only that the download
was not corrupted in transit — the manifest records the cross-check against GitHub's copy of the same file that
was done by hand instead. `manifest.txt` spells all of this out, including what it still does not cover.

Once `tools/deps` has been built, it wins: `pkg-config` is not consulted at all on Windows, so an MSYS2 tree on
`PATH` cannot quietly take over a build that `make deps` has already provided for. Without `tools/deps`, an MSYS2 or
vcpkg tree with `pkg-config` is found and used, in which case `make deps` is not needed — but check which MSYS2
environment it is first. The bundled toolchain targets **UCRT**
(`x86_64-w64-windows-gnu`, `ucrt64`), and MSYS2's `mingw64` packages are built against the old MSVCRT instead.
Linking those into a UCRT executable mixes two C runtimes, which does not reliably fail at link time; it misbehaves
later, around `FILE *`, `errno` and anything that passes a file descriptor across the boundary. Use the
`mingw-w64-ucrt-x86_64-*` packages, or `make deps`, which sidesteps the question by compiling everything with the
toolchain that will link it.

To point the build at `tools/deps` by hand — which is what `make deps` arranges — the flags are:

    make LIBFLAGS=-Itools/deps/include \
         LIBLIBS='-Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lssl -lcrypto -lbcrypt -lcrypt32'

`-lbcrypt` is there because LibreSSL's `getentropy` on Windows calls `BCryptGenRandom`, and `-lcrypt32` because the https client reads the Windows certificate store; `-lws2_32`, which
`libcrypto` also needs, is already in the Windows `PLATFORM_LIBS`.

Licensing: none of these libraries' code is copied into this repository, so their terms attach to a binary that
links them rather than to these sources. See `NOTICE`.

#### Optional: prebuilt Mesa on Windows

Everything above is source compiled here. This one is not, and it is opt-in for that reason:

    sh tools/deps/fetch.sh mesa      # about 90 seconds and 58MB; NOT part of "make deps"

It downloads two archives from one [mesa-dist-win](https://github.com/pal1000/mesa-dist-win) release — pinned,
like everything else, by an exact SHA-256 in `tools/deps/manifest.txt` — and installs four DLLs, two mingw import
libraries and the EGL headers under `tools/deps/mesa`. Nothing else in the tree depends on it, and no target
looks for it unless it is there. It buys two things:

* **`make tty` draws through a real OpenGL.** Mesa's Windows build does ship EGL, and it does support
  `EGL_MESA_platform_surfaceless` with a desktop GL context, so `src/gl_egl.c` — the same file Linux and the
  BSDs use — compiles and runs on Windows against it, with llvmpipe rasterising. `make tty` probes for it, says
  which path it took, and puts the result in `build/mesa/slopcraft-tty.exe`, beside the DLLs, because Windows
  looks for a DLL next to the `.exe` and in `system32` and never on `PATH` first. Without Mesa, `make tty` is
  exactly what it was: `src/gl_soft.c`, at `build/slopcraft-tty.exe`, linking no GL library at all.
* **the ordinary windowed build can run with no GPU driver involved**, which is worth having for testing on a
  machine that has none:

      make windows EXE=build/mesa/slopcraft.exe
      sh tools/deps/fetch.sh mesa-dlls build/mesa
      GALLIUM_DRIVER=llvmpipe build/mesa/slopcraft.exe

  `build/slopcraft.exe` is deliberately left alone: dropping Mesa's `opengl32.dll` into `build/` would silently
  take the normal build off the GPU driver too, so the Mesa-flavoured executables live in `build/mesa` with the
  DLLs they need. Without `GALLIUM_DRIVER=llvmpipe` (or `LIBGL_ALWAYS_SOFTWARE=1`) Mesa picks its best driver,
  which on a machine with a GPU is `d3d12` — still Mesa, still not the vendor's GL, but not software either.

**This is a third-party binary, and the pin does not change that.** The SHA-256s prove that the bytes downloaded
are the bytes that were downloaded here on 2026-09-23 and tested against this tree, and `fetch.sh` deletes the
download and stops if they ever differ. They do not prove the DLLs were built from the Mesa source they claim to
be: the build is not reproducible, there is no attestation, mesa-dist-win publishes no checksums and no
signatures of its own, so — unlike zlib, libvorbis and LibreSSL, whose GPG signatures are checked against a key
fetched from a keyserver rather than from the download host — there is no second party corroborating anything.
Running it means trusting that project, in the way installing any distribution binary does. `manifest.txt` says
all of this at greater length, next to the hashes.

**Not wanting a third-party binary on the machine costs nothing.** Do not run that one command. `make`,
`make windows`, `make headless`, `make server` and `make tty` never look at `tools/deps/mesa`, the client has no
feature that needs it, and `make tty` says in one line which renderer it built. To remove it afterwards:
`rm -rf tools/deps/mesa tools/deps/.built-mesa build/mesa` (or `make deps-clean`, which takes the rest with it).

`tools/deps/un7z.py` is there because mesa-dist-win publishes `.7z` and nothing else, Git Bash has no 7-Zip and
the `bsdtar` in Windows answers "LZMA codec is unsupported". It is a small stdlib-only reader for the coders
those archives use — including BCJ2, which Python's `lzma` does not have — and it checks every file it writes
against the CRC32 the archive carries for it.

### Unix

OpenBSD is the primary Unix target: X11 and sndio are in base, so no packages are needed. Linux, FreeBSD and
NetBSD build the same way — ALSA is the default backend outside OpenBSD and NetBSD, and the X11 and GL development
packages must be installed. Any make will do: GNU, BSD, or any other POSIX.1-2017 make.

### Windows

Git Bash, plus a `make` and a C compiler. The compiler is the bundled llvm-mingw toolchain in `tools/`; the
Makefile's `windows` target prepends `tools/llvm-mingw-20260908-ucrt-x86_64/bin` to `PATH` itself, so nothing has
to be set up in the shell, and falls back to a clang or gcc already on `PATH` when that directory is missing.

Git Bash ships no make, so install one once — GNU make 3.81 or newer (a make without `-j` works too, one job at a
time):

    winget install ezwinports.make      # or GnuWin32.Make; scoop install make; choco install make

On a machine with no package manager, the ezwinports `make.exe` is a single static binary: dropping it into a
directory that is already on the user `PATH` (`%LOCALAPPDATA%\Programs\bin`, say) is enough.

Then open a new Git Bash (installers extend the Windows `PATH`, which an already-running shell does not see) and:

    make                  # produces build/slopcraft.exe

The executable's icon is vanilla's: `tools/gen/mkicon.sh` finds `icons/icon_16x16.png` and `icons/icon_32x32.png`
through `assets/indexes/1.12.json` and packs them into `build/slopcraft.ico`, which `src/slopcraft.rc` embeds
(compiled by the toolchain's windres; the `windows` target passes it to the second make as `RES_OBJ`, which is
empty by default). The PNGs are Mojang's and never part of the repository, so without the game's assets the exe is
built with no icon. At run time the window's title-bar and taskbar icons are set from the same two PNGs, as
`Minecraft.setWindowIcon` does, falling back to the embedded icon.

### The manual

`docs/manual/manual.pdf` (LaTeX) is not part of the default target, because building the client needs no TeX
installation. The `docs` target adds a per-user TeX Live under `AppData/Local/Programs/texlive` to `PATH` on
Windows and then runs `docs/manual/Makefile`, which prefers latexmk and falls back to pdflatex:

    make docs

### OpenBSD notes

* X11 headers and libraries are taken from `/usr/X11R6`, and ports headers from `/usr/local`.
* Audio goes through sndio (`-lsndio`); the backend reopens the device if `sndiod` restarts.
* `pledge(2)` is **mandatory**, not opt-in: if it fails the client exits rather than carrying on unsandboxed.
  `src/sandbox.c` applies it once the window, the GL context and the audio device are up and the run-time paths
  are resolved, and the promise list is deliberately generous, because a promise that is too narrow aborts the
  process rather than failing a call and the exact set depends on the GL driver:
  `stdio rpath wpath cpath flock unix sendfd recvfd inet dns mcast proc exec prot_exec drm audio tty`.
  `prot_exec` is for Mesa's llvmpipe JIT, the driver's `dlopen`, LuaJIT's JIT and the JVM the Forge layer
  starts, `drm` for direct rendering, `audio` for
  sndio's raw device, and `flock` for Mesa's shader cache. `unix`, `sendfd` and `recvfd` cover the X11
  and sndiod sockets and the DRI3 file descriptors Mesa passes over them, `inet`/`dns` are for multiplayer,
  `mcast` for the LAN world detector's multicast group, `proc`/`exec` for the `xdg-open` that a chat link or an
  "open folder" button runs, and `tty` for the terminal front end's raw mode (the X11 build never uses it, but
  the two share a list). The headless build talks to none of the first group and pledges
  `stdio rpath wpath cpath inet dns mcast` instead. The DRM/KMS front end (`make drm`, `-DSC_DRM`) gets the
  windowed list minus `proc` and `exec`, because on a bare console `plat_open_url` only logs and nothing in that
  build forks or execs; there `drm` is finally the client's own ioctls rather than Mesa's, and `tty` covers the
  wscons and `VT_*` ioctls. That last one is the only promise whose coverage cannot be settled by reading the
  manual page, and it is not left to luck: everything the restore path does with an ioctl, the kernel also does
  when the last descriptor closes, so a promise that turns out to be too narrow means a `SIGABRT` on the way out
  with the console already restored, not a machine that needs power-cycling.
* **`tmppath` is gone** from the windowed and DRM lists (the headless one never had it), and if you are running
  a build that still has it, that is why it dies at start-up on 7.9 with `pledge(...) failed: Invalid argument`. OpenBSD deleted the promise from the
  kernel in February 2026, so passing it is `EINVAL` and the whole call fails; `rpath wpath cpath` were already
  there, which is the replacement `pledge(2)` names, and `/tmp` is bounded by `unveil` here in any case. Because
  this will happen again — the lists are compile-time constants written on a machine that is not OpenBSD, and
  `pledge` does not say *which* word it rejected — `src/sandbox.c` now retries on `EINVAL` with one promise left
  out at a time and takes the first list the kernel accepts, saying loudly which one it had to drop. Two unknown
  promises at once still exits.
* **BTCFI.** OpenBSD enforces hardware branch-target control-flow integrity in userland (IBT on amd64, BTI on
  arm64) since 7.4: an indirect branch to an instruction that is not a landing pad is `SIGILL`. The thing in
  this client that trips over it is **LuaJIT**, whose assembly interpreter and run-time-generated code had no
  landing pads until upstream added them in 2025 behind `-DLUAJIT_ENABLE_CET_BR`. With an older LuaJIT the
  client would die during start-up, inside `luaL_newstate`. It no longer does: `src/mod_lua.c` makes LuaJIT's
  first call with `SIGILL` caught, and if it faults it disables the Lua layer, logs what happened and plays on
  without mods. To get the mods back, `pkg_add -u luajit` — OpenBSD's port has built it with the flag since
  October 2025 — and rebuild. As a last resort, `make openbsd LDEXTRA=-Wl,-z,nobtcfi` turns BTCFI off for the
  whole process, which is a hardening feature given up for every library in it and not just LuaJIT. Turning
  LuaJIT's JIT compiler off is *not* a fix: the interpreter is the assembly with the indirect dispatch in it.
  The other run-time code generator to watch is the **JVM**: a `make forge` build `dlopen`s `libjvm.so` into
  this process, and OpenBSD's `devel/jdk/17` and `devel/jdk/21` ports both mark their own `java` binary
  `USE_NOBTCFI` — a marking that does not travel into a program that loads the library itself — so that
  combination should be expected to need `LDEXTRA=-Wl,-z,nobtcfi` too. Mesa's llvmpipe is not expected to; its
  port sets no such marking. This was diagnosed and fixed without an OpenBSD machine to test on; see
  `docs/manual` ch. 2 for the sources and for what to verify first.
* `unveil(2)` restricts the filesystem before the pledge: `<root>` read-only, `<gamedir>` read-write-create (it
  is created first, so a first run does not fail with `ENOENT`), the directory of `--screenshot`, and the paths
  X11, the GL driver, sndio and the resolver need — `/dev/dri`, `/tmp/.X11-unix`, `/usr/X11R6`, `/usr/local`,
  the sndio socket and raw device, Mesa's shader cache, `/etc/resolv.conf` and friends. `SC_NO_UNVEIL=1` turns
  off that half alone, for a driver that wants a path the list does not know about; `pledge` still applies. A
  `-DSC_DRM` build adds the device nodes it holds open for the whole run and gives the console back through:
  `/dev/wskbd`, `/dev/wsmouse`, `/dev/ttyC0`..`ttyC5` and `/dev/ttyCcfg`.

Cross-checking the Unix front ends from another OS: `tools/unixcheck/stubs` holds minimal X11/GLX/sndio/ALSA,
libdrm/GBM/EGL, `linux/{input,kd,vt}.h` and `dev/wscons/*` headers, and `tools/unixcheck/*.c` wrappers, so
`clang -fsyntax-only -Isrc -Itools/unixcheck/stubs tools/unixcheck/check_x11.c` type-checks `platform_x11.c` and
`audio_sndio.c` without an X11 installation. `check_drm.c` does the same for the DRM front end's hardware path
and its Linux evdev input, `check_drm_soft.c` for the software path and the OpenBSD wscons input — between them
every line of `platform_drm.c` and both input backends. `check_tty_egl.c` does it for `gl_egl.c`, the terminal
front end's EGL path. `check_openbsd.c` compiles `sandbox.c` with
`__OpenBSD__` defined and `pledge`/`unveil` declared, and `check_drm_sandbox.c` compiles it again with `SC_DRM`.
They are for syntax checking only.

## Installing

Optional, and for the Unix systems: the client runs perfectly well from `build/`. `make install` copies exactly
two files — the executable, under the name `slopcraft`, and the manual page — and `make uninstall` removes the
same two. `DESTDIR` stages the install elsewhere for packaging and `PREFIX` decides where it ends up:

    make install                              # /usr/local/bin/slopcraft, .../share/man/man6/slopcraft.6
    make install PREFIX="$HOME/.local"        # a per-user install
    make install DESTDIR=/tmp/pkg             # staged, for a package
    make uninstall                            # same macros, removes the two files

The game data is not installed: `resources/`, `assets/` and the game directory are the player's own and stay where
they are. An installed binary looks for `resources/` beside itself and will not find them there, so point it at
them with `--root`, or keep using the binary in `build/`.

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
    build/slopcraft --help               # every option, with its argument and its default
    build/slopcraft --version            # the build identifier, the same one the F3 overlay shows

`--help` lists the options and nothing else. The full reference is the manual page `docs/slopcraft.6`, which also
covers the environment variables, the game directory layout, the script operations and the exit statuses:

    man ./docs/slopcraft.6               # or "man slopcraft" after make install

An unknown option, a missing argument or a stray word is a usage error: a one-line hint on standard error and exit
status 2, rather than a window on the wrong game directory.

`--username NAME` sets the name sent when joining a server (default `Player`), the same argument
`net.minecraft.client.main.Main` takes from the launcher; `SLOPCRAFT_USERNAME` is a fallback. A server that knows
your account under a different spelling will refuse the default.

`--connect host:port` joins a server on start instead of showing the main menu, which is what direct connect in
the multiplayer screen does. A world of your own is opened to other players from the pause menu's **Open to LAN**
button, or with `/publish` (`/publish <port>` to pick the port); see "Open to LAN" below.

Useful developer flags: `--gamedir DIR` (use another game directory), `--new-world NAME SEED`,
`--exec "/command"`, `--script FILE` (frame-timed input: `key`, `down`, `up`, `look`, `cmd`, `shot`, `quit`),
`--frames N --screenshot out.png`.

### Headless builds

`make headless` builds `build/slopcraft-headless`, the same client linked against `src/platform_headless.c` and
`src/gl_null.c` instead of a window system and a GL driver. It imports no `user32`, `gdi32` or `opengl32` on
Windows and no `libX11` or `libGL` on Unix, so it runs with no display server, no `DISPLAY`, no session and no
GPU — on a build machine, in a container, over ssh, or beside a user who is using the desktop for something else.
It is driven exactly like the windowed build:

    make headless
    build/slopcraft-headless --gamedir build/testgame --new-world t 1 --script tests/scripts/hud1.txt

Everything that is not a pixel works: worlds load, tick and save, the integrated server runs, entities move, chunk
meshes are built, the GUI lays itself out, commands run, and sounds are resolved and mixed offline with no device
opened. The matrix and enable state a GPU would hand back is real, so frustum culling and the renderers'
save-and-restore behave as they do windowed. What is missing is drawing: nothing is rasterised, so `--screenshot`
and a script's `shot` lines write a flat rectangle of the colour the frame cleared to rather than a picture. A test
that has to look at pixels wants the windowed build.

To verify a headless binary has no window system in it: `llvm-readobj --coff-imports build/slopcraft-headless.exe`
(or `objdump -p`) on Windows, `ldd build/slopcraft-headless` on Unix.

Objects are built beside their sources and the headless front end compiles them differently, so switching between
`make` and `make headless` rebuilds the tree; the Makefile stamps `build/.mode` and clears the objects itself, so
the two can never be mixed. Run `make` again before the tests that link `src/*.o`.

### The terminal front end

`make tty` builds `build/slopcraft-tty`, which needs a display server exactly as little as the headless build does
— and still shows the game. Two new files sit under the client:

* an OpenGL that draws into a buffer instead of onto a surface, behind `src/gl_fb.h`. Which one is a build-time
  choice, because `src/gl_soft.c` and `libGL` define the same symbols and a binary links one or the other:
  * **`src/gl_egl.c` — EGL, and a real OpenGL.** Preferred, and taken wherever EGL and `<GL/gl.h>` compile and
    link, which on Linux and the BSDs means wherever Mesa is installed. It asks EGL for a *desktop* GL context
    (`eglBindAPI(EGL_OPENGL_API)`; the client is fixed-function and GLES has none) on Mesa's surfaceless
    platform, draws into a pbuffer — or into a framebuffer object when the driver offers no pbuffer config — and
    reads the frame back with `glReadPixels`. With no GPU, Mesa's llvmpipe rasterises it: still software, but a
    conformant GL doing it, threaded and vectorised, and the whole of GL rather than a subset.
  * **`src/gl_soft.c` — this tree's own software rasteriser.** The fallback, and what a Windows `make tty` gets
    by default: this repository carries no Mesa and the bundled toolchain has no EGL, so unless Mesa has been
    fetched (see *Optional: prebuilt Mesa on Windows* above) a Windows build lands
    here. `src/soft/GL/gl.h` (generated by `tools/gen/gen_softgl.py`) stands in for the system's
    `<GL/gl.h>`, so no GL header or library is read or linked at all. It does the matrix stack, immediate mode,
    client arrays, display lists, texturing on two units, near-plane clipping, perspective-correct
    interpolation, a depth buffer, alpha test, blending, fog and culling.

  The build prints which one it took, and so does the front end's start-up log. `TTY_GL=soft make tty` forces the
  rasteriser on a machine that has Mesa; `TTY_GL=egl make tty` fails rather than falling back.

  > **What the EGL path has actually been run against.** This tree is developed on Windows, which has no EGL of
  > its own — but Mesa's Windows build does ship one, and with `sh tools/deps/fetch.sh mesa` (below) the EGL
  > path builds and runs there unchanged: surfaceless platform, desktop GL context, pbuffer, and
  > `llvmpipe (LLVM 22.1.8, 256 bits) | 4.6 (Compatibility Profile) Mesa 26.2.1` in the start-up log. A frame
  > drawn that way was compared against the same scene and seed on this machine's GPU (`AMD Radeon RX590 GME`,
  > 854x480): every region's mean colour within **3.9/255**, mean per-pixel difference **1.57/255**, a third of
  > the pixels bit-identical, 0.2% differing by more than 32/255, and an edge-map agreement of **0.956**. On a
  > Unix with Mesa installed it is the same two files doing the same thing; that case is still only
  > compile-checked here, by `tools/unixcheck/check_tty_egl.c` against a stub header. Every terminal screenshot
  > in this README came out of `src/gl_soft.c`, and `TTY_GL=soft make tty` is there if EGL does not come up on a
  > machine that has it.
* `src/platform_tty.c`, which implements `src/platform.h` against a terminal: the framebuffer goes to stdout as
  24-bit ANSI colour using U+2580 UPPER HALF BLOCK, so one cell carries two stacked pixels and the pixel grid is
  square; the keyboard and the mouse come from stdin.

```
make tty
build/slopcraft-tty --gamedir build/ttygame --new-world t 1
```

The game does not render at the terminal's size. Minecraft's GUI is laid out in pixels and its scale factor cannot
go below 1, so a framebuffer smaller than 320x240 does not shrink the interface, it crops it — at the ~100x58
pixels a default terminal comes to, a main-menu button alone (200 wide) runs off the edge. So the frame is drawn
into a logical framebuffer of its own and box-filtered down onto the cells when it is presented,
letterboxed rather than stretched. `--tty-render WxH` sets that resolution; the default is 320x240 widened to the
shape of the terminal, so the picture fills the cells, and `854x480` — the windowed client's size — is the
smoothest downscale at about five times the cost (measured on one world against `src/gl_soft.c`: 10 fps at
401x240 against 2 at 854x480; llvmpipe is a good deal quicker than that).
`--width` and `--height` are ignored here. The logical size is fixed for the run: a terminal resize rebuilds the
scaler and nothing else, so no GUI screen re-lays itself out while the window is dragged. Screenshots, `shot` and
`--screenshot` are the full logical framebuffer, and a mouse report, which arrives in whole cells, is mapped back
through the same scaling to the pixel under the centre of the cell.

How many cells there are comes from `TIOCGWINSZ`, or `GetConsoleScreenBufferInfo` on a Windows console, or — over
a pseudo-terminal, where neither answers, as in Git Bash / MinTTY — from the cursor-position report (`ESC[6n`),
or from `COLUMNS` and `LINES`; the log line says which one answered. It follows `SIGWINCH`, the console's resize
event, and on a pty a re-query once a second. `--tty-size COLSxROWS` pins it, which is what a reproducible capture
wants. Colour falls back to the xterm 256-colour cube when `COLORTERM` does not advertise truecolor, and to
`" .:-=+*#%@"` ASCII shading when `TERM` offers no colour at all; `--tty-mode auto|truecolor|256|ascii` forces
one. Only the cells that changed are rewritten each frame.

The client logs to stderr, which is the same terminal the picture is on, so when stderr is a terminal it is
redirected to `slopcraft-tty.log` (or `$SC_TTY_LOG`) on the way in; redirect stderr yourself and it is left alone.
The terminal is restored on exit, on `SIGINT`/`SIGTERM` and on a crash. Piping stdout to a file captures the
escape sequences for later inspection.

What renders: the world, the sky, clouds, the lightmap on texture unit 1, entity and block-entity models, items,
particles, the whole GUI and the font. What does not: mipmaps (the base level is sampled, so distant terrain
shimmers), the stencil buffer (`GL_STENCIL_BITS` answers 0, so the client takes its no-stencil path),
`glTexGen` (the enchantment glint draws without its generated coordinates), `glPolygonMode`, `glLogicOp`,
specular lighting and line width. Vertex buffer objects are absent on purpose: `plat_gl_proc` resolves only
`glActiveTexture`, `glClientActiveTexture` and `glMultiDrawArrays`, so the chunk renderer keeps its geometry in
client memory. Expect around ten frames a second at the default resolution and a small render distance, and a
fifth of that at `--tty-render 854x480`: above a few hundred pixels across it is the pixels, not the vertices,
that cost.

The binary links no `opengl32`, `gdi32`, `user32`, `libX11` or `libGL` — check it the same way as the headless
one. `build/.mode` covers this front end too, so switching between `make`, `make headless` and `make tty`
rebuilds the tree and the three can never be mixed.

Environment variables: `SC_PROFILE=1` prints a per-frame timing breakdown (`SC_PROFILE_CPU=1` alongside it drops
the `glFinish` calls, so the buckets measure CPU submission instead of GPU time), `SC_NO_OCCLUSION=1` disables the
VisGraph occlusion culling, `SC_NO_FACEGROUPS=1` disables back-face group skipping (both for comparison), `SC_CULLCHECK=1` audits that
skipping quad by quad against the eye and logs how many it dropped that the GPU would have drawn (zero, so
far, over fifteen billion), and `SC_NO_UNVEIL=1` is described above.

## Running a server

Two ways to let other people into a world: open the one you are playing to your network, or run a server of its
own that nobody has to be playing for.

### Open to LAN

Pause the game and press **Open to LAN**. The screen that opens is vanilla's `GuiShareToLan`: a game mode for
everyone who joins (survival, creative, adventure or spectator - your own mode does not change), an **Allow
Cheats** toggle, and **Start LAN World**. Starting it binds a free port, prints `Local game hosted on port NNNNN`
in chat, and begins announcing the world on the network.

The announcement is vanilla's `ThreadLanServerPing`: every 1.5 seconds a UDP datagram

    [MOTD]<your name> - <world name>[/MOTD][AD]<port>[/AD]

to the multicast group `224.0.2.60`, port `4445`, with the multicast TTL at 1 so it stays on the local segment.
That is byte for byte what a real 1.12.2 client sends and what a real 1.12.2 client listens for, so the world
appears under "Scanning for games on your local network" in anyone's multiplayer screen - SlopCraft's or vanilla's
- and is joined from there with no address to type. `/publish` does exactly the same thing from the chat line,
keeping your current game mode and cheat setting; `/publish <port>` picks the port instead of taking a free one.

The world keeps running while the host has a screen open (vanilla's `IntegratedServer.getPublic`), so the game no
longer pauses once it is shared. Closing the world stops the server and the announcement. A world can only be
shared once - the button is disabled afterwards, and in a world you joined rather than host.

### The dedicated server

    make server
    build/slopcraft-server --dir /path/to/server

`--dir` is the server directory (the current directory by default): `server.properties`, `eula.txt`, the operator
and ban lists, and the world itself all live there, exactly where a vanilla server puts them. The first run writes
the defaults and creates the world, which takes a moment while the spawn area is generated, and then:

    [12:00:00] [Server thread/INFO]: Starting Minecraft server on *:25565
    [12:00:00] [Server thread/INFO]: Done! For help, type "help"

Options: `-d, --dir DIR`, `--root DIR` (where `resources/` is, if not beside the binary), `-p, --port N` and
`-w, --world NAME` to override `server-port` and `level-name` for one run, `--nogui` (accepted and ignored, as
there is no server GUI), `--help`, `--version`.

Stopping it saves the world: type `stop` at the console, or press Ctrl-C - the signal handler only asks the tick
loop to stop, which then saves every world and every player and exits.

The server links the same world, block, item, entity, generator, command and protocol code the client links, and
none of the three things a server has no business having: there is no window system, no GL and no audio backend in
it at all. `make server-check` proves it from the binary rather than from the link line - it reads the import
table with `llvm-readobj --coff-imports` (or `ldd` on Unix) and fails if `opengl32`, `gdi32`, `user32`, `winmm`,
`libX11`, `libGL`, `libasound` or `libsndio` is among them. On Windows a working server imports
`KERNEL32`, `WS2_32`, `ADVAPI32`, `bcrypt` and the C runtime, and nothing else.

#### server.properties

Written with the vanilla defaults on the first run and re-written on every start, in `java.util.Properties`
order, with keys that are set honoured, keys that are out of range clamped (and the clamp logged), and keys this
build does not know kept and reported as ignored rather than silently dropped. The ones that do something here:

| key | what it does |
|---|---|
| `level-name` | the world folder under the server directory (`world`) |
| `level-seed` | empty for a random seed, a number for that seed, anything else for its `String.hashCode()` |
| `level-type` | `DEFAULT`, `FLAT`, `LARGEBIOMES`, `AMPLIFIED`, `CUSTOMIZED`, `DEBUG_ALL_BLOCK_STATES` |
| `generator-settings` | the superflat / customized string the generator takes |
| `generate-structures` | villages, temples, monuments, mansions, strongholds |
| `gamemode`, `force-gamemode` | the mode a player joins in, and whether it is forced on returning players |
| `difficulty`, `hardcore`, `pvp` | as in vanilla |
| `max-players` | the player limit (an operator with `bypassesPlayerLimit` gets in anyway) |
| `view-distance` | chunks, 3..32 |
| `motd` | the line in everyone's server list, colour codes and all |
| `online-mode` | **must be false**; see below |
| `white-list` | whether `whitelist.json` is enforced |
| `op-permission-level` | the level `/op` writes into `ops.json` |
| `spawn-protection` | read and written only when the file already has it, as vanilla does |
| `allow-flight`, `allow-nether`, `enable-command-block`, `spawn-animals`, `spawn-monsters`, `spawn-npcs`, `player-idle-timeout`, `max-build-height`, `network-compression-threshold`, `server-ip`, `server-port`, `resource-pack`, `resource-pack-sha1` | as in vanilla |

`enable-query`, `enable-rcon`, `snooper-enabled`, `prevent-proxy-connections`, `max-world-size` and
`max-tick-time` are kept in the file so it round-trips, and are not acted on; the log says so at startup.

**Online mode is not supported.** Verifying a player with Mojang needs `sessionserver.mojang.com`, so
`online-mode` is written as `false` and a server whose file says `true` refuses to start rather than accept
anybody under any name while claiming to have checked. Players are identified by name only, with the offline UUID
`UUID.nameUUIDFromBytes("OfflinePlayer:" + name)` vanilla uses in the same situation. Do not put a server like
this on the internet; use the whitelist.

`eula.txt` is written and read in vanilla's format. SlopCraft is an independent reimplementation and not Mojang's
software, so there is nothing here to agree to and the file is created already accepted, with a comment saying
why; setting `eula=false` still stops the server, because that is what the format means.

#### Operators, whitelist and bans

`ops.json`, `whitelist.json`, `banned-players.json`, `banned-ips.json` and `usercache.json`, in vanilla's format -
the same pretty-printed Gson, the same fields, the same `yyyy-MM-dd HH:mm:ss Z` timestamps and the same literal
`forever` for a ban that does not expire - so the files from a vanilla server can be dropped in and back out.
They are read at startup, written whenever they change, and re-read by `/whitelist reload`.

#### The console

Lines typed at the server's standard input are commands, run as the server itself: vanilla's `MinecraftServer` as
an `ICommandSender`, named `Server`, at the world origin, with permission level 4, and with everything the command
says written to the log instead of to a chat window. A leading `/` is optional. The command set is the client's
(`/time`, `/weather`, `/gamemode`, `/tp`, `/give`, `/say`, `/gamerule`, `/summon`, `/setblock`, ... - all of
`commands.c`, one dispatcher for the console, for a remote operator's chat and for a command block) plus the ones
only a server has:

    stop                      save everything and shut down
    save-all [flush]          save every world and every player now
    save-off / save-on        suspend and resume auto-saving (for an external backup)
    list [uuids]              who is online
    op <player> / deop        ops.json
    kick <player> [reason]
    ban <name> [reason]       banned-players.json; the player is disconnected
    ban-ip <address|player> [reason]   banned-ips.json; everyone on that address is disconnected
    pardon <name> / pardon-ip <address>
    banlist [ips|players]
    whitelist <on|off|list|add|remove|reload>
    setidletimeout <minutes>

A player who is an operator runs the same commands from chat, with the replies sent back over the connection and
the usual gray `[Name: message]` notification to the other operators.

#### What a dedicated server does not do yet

The play stack it runs is the one described in `src/server.h`: joining, chunks, movement, digging, placing, chat,
commands and saving all work, and everything in `server_track.c` and `server_window.c` - other players' and mobs'
entities, and the server-side container windows - is being written. The Nether and the End are not hosted; a
player whose saved data says another dimension is put in the overworld. Respawning after death over a connection
is not implemented either.

### The DRM console front end

> **This front end has never been run on hardware.** It was written and compile-checked on a Windows machine that
> has no DRM device, no evdev and no wscons; `tools/unixcheck` is the whole of the verification. It sets video
> modes and takes the keyboard away from the console, so the first person to run it should be able to reach the
> machine another way.

`make drm` builds `build/slopcraft-drm`: the game on a bare console, driving the display itself through DRM/KMS,
with no X server, no Wayland compositor and no terminal. **Linux and OpenBSD only** — the mode setting would port
to the other BSDs unchanged, the input would not, and `make drm` elsewhere stops and says so.

    make drm                  # probe, and prefer the hardware path
    DRM_GL=soft make drm      # the software path even on a machine with Mesa
    DRM_GL=gbm make drm       # the hardware path, and fail rather than fall back

    build/slopcraft-drm --drm-list                    # cards, connectors and modes; prints and exits
    build/slopcraft-drm --gamedir build/drmgame --new-world t 1
    build/slopcraft-drm --drm-connector HDMI-A-1 --drm-mode 1920x1080@60

**Two rendering paths, chosen when the client is built.** *Hardware:* libdrm + GBM + EGL, asking for a **desktop**
GL context (`eglBindAPI(EGL_OPENGL_API)`) so the existing fixed-function renderer runs unchanged on the GPU;
links `-ldrm -lgbm -lEGL -lGL`. *Software:* DRM dumb buffers mapped and scanned out directly, with `src/gl_soft.c`
— the terminal front end's fallback rasteriser, reused unmodified — doing the drawing; links `-ldrm` and nothing
else, so it works wherever DRM works, including with no 3D driver at all. It is much slower, so it renders 854x480 by
default and scales that up to the mode (`--drm-render` changes it).

The choice is a build-time one because `src/gl_soft.c` defines `glBegin` and the rest as real symbols and so does
`libGL`; one binary links one or the other, and the alternative — every GL call in the client going through a
function pointer — would slow the windowed builds down to pay for a case they do not have. So the Makefile probes
for GBM and EGL with the same compile-and-link test the four required libraries get, prefers the hardware path,
and falls back to the software one. A hardware build whose EGL turns out to offer only GLES says to rebuild with
`DRM_GL=soft` rather than pretending it can fall back at run time.

**Mode setting.** `/dev/dri/card0`..`card7` are tried and the first with a connected connector wins;
`--drm-device`, `--drm-connector` and `--drm-mode` override. Two buffers are flipped with `drmModePageFlip`, so
the frame rate is the monitor's and the picture does not tear; vsync off asks for `DRM_MODE_PAGE_FLIP_ASYNC`
instead. The console's CRTC is saved before anything changes and restored on exit, from `atexit`, and from every
fatal signal — and underneath that, both kernels restore the console themselves when the last descriptor closes,
which is why even `SIGKILL` leaves a usable machine. **Ctrl+Alt+Backspace quits** from anywhere;
**Ctrl+Alt+F1..F12** switch virtual terminal, dropping and retaking DRM master around the switch.

**Input is written twice, on purpose**, behind `src/drm_input.h` — evdev on Linux, wscons on OpenBSD:

| | Linux: evdev | OpenBSD: wscons |
| --- | --- | --- |
| devices | `/dev/input/event*`, enumerated and classified with `EVIOCGBIT`; every keyboard and mouse node is read | `/dev/wskbd` and `/dev/wsmouse`, the multiplexers; no enumeration, nothing to classify |
| events | `struct input_event {type, code, value}`, packets ended by `SYN_REPORT` | `struct wscons_event {type, value, time}`: one value, the type says what it means |
| exclusion | `EVIOCGRAB` per device plus `KDSKBMODE K_OFF` | nothing: opening `/dev/wskbd` stops the kernel translating for the console |
| console | `KDSETMODE KD_GRAPHICS`, `VT_SETMODE VT_PROCESS` | `WSDISPLAYIO_SMODE WSDISPLAYIO_MODE_MAPPED`, plus the same USL `VT_*` ioctls |
| mouse | relative Y grows down; `BTN_LEFT/RIGHT/MIDDLE` | relative Y grows **up** and is negated; buttons are 0 left, 1 **middle**, 2 **right**; `WSMOUSEIO_SETVERSION` is mandatory |
| key codes | identity for 1–88, a table for what Linux renumbered into 89–127 | identity throughout |

The key codes are nearly free on both because the client's codes are LWJGL 2's, which are DirectInput's, which
are PC scan code set 1 with the E0-prefixed keys at `0x80 + code` — and both Linux input event codes and
OpenBSD's `pckbd(4)`/`ukbd(4)` keycodes are built from that same set.

**libinput is deliberately not used.** It is the right answer for a compositor — acceleration, tap-to-click, palm
rejection, a quirks database, hotplug — and this client wants none of it: it asks for raw relative motion, which
it scales by the player's own sensitivity and which acceleration would ruin. Reading evdev directly is two
`read(2)` loops and adds no dependency, in a project that vendors nothing. What is given up is hotplug, the
quirks database and touchpad gestures.

Characters and key repeat are done once, in `src/platform_drm.c`, because neither system provides them: a US
QWERTY table with Shift and Caps Lock (another layout gets the right letters and the wrong punctuation, and is
told so in the log), and a 500 ms / 30 Hz repeat, with evdev's own repeats dropped so the two systems behave the
same.

**Permissions.** `/dev/dri/card*` needs the `video` group on Linux and root on OpenBSD; `/dev/input/event*` needs
the `input` group; `/dev/wskbd` and `/dev/wsmouse` are `root:wheel` mode 600, so the OpenBSD build is started as
root in practice. Start it from a text console: an X server or compositor holds DRM master and will not give it
up. Over `ssh` there is no virtual terminal — the game still runs and draws on the machine's screen, but the
console underneath is left in text mode and Ctrl+Alt+Fn does nothing.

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

The tests open worlds under `build/testgame/saves`, never the real `1.12.2/saves`. Those worlds are declared in
`tests/testworlds.h` and built by `tools/testworlds.sh`, which is the only thing that makes them:

    make
    sh tools/testworlds.sh

Three of them (`flat_test`, `default_test`, `dragontest`) are generated from a pinned seed, generator and
superflat preset, so they are a few hundred bytes of `level.dat` each and reproduce exactly anywhere; a test
creates one on demand if it is missing. The fourth, `halloween`, is a ~20 MB subset copied out of one of the
user's own saves, because `test_core`, `test_mobs` and `test_deflate` check our NBT, entity and DEFLATE output
against bytes that a real vanilla 1.12.2 client wrote. Opening a missing copy fails with the command that makes
it rather than with a mysterious assertion.

Most of them expect to run from `build/`, so they find the game files one directory up. The exceptions take the
game root as an argument and default it to the current directory, so they run from the project root instead:
`test_core`, `test_vorbis`, `test_sound_mix`, `test_gen`, `test_net`, `test_deflate`, `test_saves` and
`test_forge`. Running a
test from the wrong directory fails with missing assets rather than a real defect.

`test_saves` walks every chunk of every region file, which takes hours over a large world; its third argument
bounds that (`test_saves build/testgame/saves - 2`). `test_platform` opens a window and runs until it is closed,
and `test_sound_play` needs an audio device.

## Mods

The modding interface is a **LuaJIT API**. A mod is a directory or a `.zip` under `<gamedir>/mods` holding a
`mod.json` manifest and a Lua entry point; the client finds them at startup, sorts them by their declared
dependencies, and runs each one in a shared LuaJIT state, sandboxed (no `io`, no `os.execute`, no FFI, no
`require`) and behind an error boundary, so a bad mod is disabled and named rather than taking the game with it.
Mod code runs on the client's thread and the integrated server's, one at a time, behind one lock; with Lua mods
loaded the server holds it across each whole tick, so a handler never sees a server world half-ticked.

What a mod can do today: register blocks (texture, model, hardness, resistance, light, sound, material, drops)
and items (texture, stack size, use behaviour), put them in the **creative menu**, ship its own textures, models
and translations, and listen on a Forge-shaped event bus --- five priorities, cancellable events --- for the
tick, block breaking, block placing, players joining and chat. Three worked examples are in
[`docs/examples/mods`](docs/examples/mods), with a [README](docs/examples/mods/README.md) beside them.

### The creative menu

Registering an item is not enough to have it in the game: vanilla's creative menu is a static table generated
from 1.12.2, and an item in no tab cannot be found in creative and cannot be obtained at all in survival. So a
mod says where its things belong, which is Forge's `setCreativeTab`, with Forge's two choices:

    creative_tab = "decorations"    -- the end of one of vanilla's nine item tabs

    sc.creative.tab {               -- or a tab of the mod's own: new CreativeTabs(MODID)
        name         = "examplemod",
        display_name = "Example Mod",
        icon         = "examplemod:copper_block",
    }

**The default is a tab of the mod's own.** That is one deliberate difference from Forge, where an item with no
`setCreativeTab` appears nowhere at all --- the mod loads, the item is registered, and there is no way to find
it. `creative_tab = "none"` asks for that behaviour when a mod wants it. Whatever tab an item is on, the search
tab finds it.

Vanilla fills all twelve tab positions, so extra tabs are paged the way Forge pages them: page 1 is vanilla's
twelve, unchanged, and the `<` `>` buttons appear above the window only when a mod added a tab.

### Installing mods, and seeing that they loaded

A mod is a directory, a `.zip` (Lua) or a `.jar` (Forge) dropped into `<gamedir>/mods` — for the game directory
this repository ships with, that is `1.12.2/mods`. The directory is created for you if it is missing, and a mod
is picked up on the next start; there is no reload. The Makefile will install the examples:

    make example-mods                          # into 1.12.2/mods
    make example-mods GAMEDIR=build/testgame   # into another game directory

It copies the three Lua examples and, once a build with a JDK has produced it, the example Forge mod
`build/testmods/hellomod.jar`. Nothing else in the game directory is touched.

**How you can tell.** A mod that loads invisibly is indistinguishable from one that failed, so:

* the main menu has a **Mods** button, beside *Minecraft Realms* where Forge puts it. It lists every mod that
  loaded, Lua and Forge together, with name, version, id and description — and every mod that *failed*, in red,
  with the reason. With nothing installed it names the directory to put mods in, and has a button that opens it;
* startup logs one line naming the directory it searched whatever the answer was
  (`mods: 1.12.2/mods: 3 Lua mod(s) loaded, 0 failed, 2 blocks, 1 items`), plus a line per mod, plus the reason
  for each one that did not load;
* a `.jar` nothing loaded is not ignored in silence: the Mods screen lists the file by name, in red, with the
  reason (no Forge layer in this build, no Java on the machine, no shim jar, ...) and what to do about it.

**Chapter 19 of the manual** is the reference: directory layout, the manifest, the event list with its fields,
the registry calls, the sandbox rules, the threading rule, and an honest roadmap of what full Forge coverage
still needs. `tests/test_mods.c` covers the loader, the sandbox, the error boundary and the bus.

LuaJIT is the one **optional** dependency. `make deps` builds it on Windows; on Unix install
`libluajit-5.1-dev` (apt) or `luajit` (pkg_add, pkg install). Without it the build says so once and carries on
with no mod loader. `--no-mods` does the same at run time, and with no mods loaded the client is bit-identical
to the one that had none of this.

On **OpenBSD** LuaJIT needs to be new enough to have branch-tracking landing pads in it, because the system
enforces BTCFI (IBT on amd64, BTI on arm64) and LuaJIT's interpreter is assembly full of indirect jumps.
`pkg_add -u luajit` gets one; upstream added the support in 2025 behind `-DLUAJIT_ENABLE_CET_BR` and the port
has built it that way since that October. An older one raises `SIGILL` the first time the client enters its VM —
which the client now catches, reporting it and running on without mods rather than dying. See the OpenBSD notes
above and `docs/manual` ch. 2.

Beside the Lua API there is an **optional** Forge compatibility layer: an embedded JVM that loads Minecraft
Forge 1.12.2 mods (`.jar` files in `<gamedir>/mods`) and runs Forge Mod Loader's lifecycle on them.

It costs a JDK at build time and nothing else: `src/forge/*.c` include `jni.h`, and the Java half (the shim jar
mods are loaded against) is compiled by `javac`. So a plain `make` **probes for a JDK** the way it probes for
LuaJIT and builds the layer in when it finds one, saying which way it went; a `.jar` in `mods/` then just works.
Everything else about the layer is free: the JVM is opened at run time and never linked against, so the binary
still starts and plays on a machine with no Java at all; with no `.jar` in `mods/` it returns on its first line
and no JVM is started; and a game with no mods behaves identically to one built without it.

    make                             the client, with the layer when a JDK is there
    make forge                       the layer required: an error rather than a client without it,
                                     and the Java half rebuilt rather than reused
    make -C java                     the Java half on its own

When there is no JDK the build says so and the client says so too, per file, on the Mods screen. Settings, if
any are wanted, go in `<gamedir>/slopcraft-forge.txt`.

**Java 8 or newer**, for building and for running, in any combination — Forge 1.12.2 is a Java 8 platform and
many players have nothing newer. Everything the build compiles is Java 8 class files against Java 8's API
(`javac --release 8` on JDK 9+, `-source 8 -target 8` on JDK 8), so a shim built with JDK 17 runs on a Java 8
JRE and one built with JDK 8 runs on Java 17. The build uses `JAVA_HOME` when it is set, otherwise a bundled
`tools/jdk*` (a Java 9+ one before a Java 8 one): `JAVA_HOME=/path/to/jdk8 make forge` builds with Java 8, whose
own `unpack200` also covers the one-time binpatches step. At run time the client takes `javaHome=` from
`slopcraft-forge.txt`, then `JAVA_HOME`, then `tools/jdk*` / `tools/jre*` (9+ first), then the usual system
places, finds the JVM library in either layout (`bin/server/jvm.dll`, or a Java 8 JDK's `jre/bin/server/jvm.dll`),
asks it which version it is before starting it and leaves out options Java 8 does not have (`--add-opens`). The
log names it: `forge: Java 1.8.0_504 (OpenJDK 64-Bit Server VM 25.504-b01, Temurin) from ...`. Manual ch. 19,
"Java 8, and every Java after it", has the details.

Be clear about how far it goes. Mod **discovery, ordering, construction, annotation injection, the event bus and
the whole lifecycle** work and are tested. The **`net.minecraft` API a mod actually calls does not**: `Block`,
`Item`, `World`, `Entity` and the rest are unfinished and are not connected to the engine, so a mod that
registers a block, adds a recipe or draws anything loads, runs and has no effect on the game. Coremods and ASM
transformers cannot work here at all --- there is no Minecraft bytecode to transform. The Forge chapter of the
manual says what finishing it would take and why the Lua API is the better bet.

The example Forge mod is [`java/testmods/hellomod`](java/testmods/hellomod) (its own
[README](java/testmods/hellomod/README.md)), built into `build/testmods/hellomod.jar` and
installed by `make example-mods`. Because a Forge mod cannot change the game yet, proving that it *loads* is its
entire purpose: it is a normal `@Mod` class with the usual annotations and `mcmod.info`, and every FML callback
it receives is logged as it arrives —

    [INFO] forge: 1 mod(s): hellomod@1.0.0
    [INFO] [hellomod/INFO] lifecycle: preInit
    [INFO] [hellomod/INFO] lifecycle: proxy=client
    [INFO] [hellomod/INFO] lifecycle: newRegistry
    [INFO] [hellomod/INFO] lifecycle: init
    [INFO] [hellomod/INFO] lifecycle: postInit
    [INFO] [hellomod/INFO] lifecycle: loadComplete

— and it then appears on the Mods screen as `Hello Mod 1.0.0 / Forge - hellomod.jar`. Nothing appears in the
world, and nothing is meant to. `tests/test_forge.c` is the same run as an automated test.

## Status

See the project notes produced during development for what is complete and what is simplified; notable gaps are
listed at the end of each module's header comment.

## Licence

SlopCraft's own source is under the Zero-Clause BSD licence (`SPDX-License-Identifier: 0BSD`): use, copy, modify
and distribute it for any purpose, with or without attribution. See [LICENSE](LICENSE).

The grant covers this repository's code only. It contains no Minecraft code or assets: SlopCraft reads the game
files you already own, which stay under Mojang's terms, and those directories are excluded from the repository.

The strict-JSON code in `src/datafix.c` is a port of a Gson 2.8.0 subset and keeps its original terms (Apache
2.0), reproduced in [NOTICE](NOTICE). The four system libraries the client links are not part of this repository
and their terms attach to a binary, not to these sources; they are listed in [NOTICE](NOTICE) too. Everything else
is 0BSD.

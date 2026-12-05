---
name: unix-portability
description: Keep SlopCraft building and running on Linux and the BSDs when developing on another system, and triage bugs that only show on OpenBSD - strict POSIX make, POSIX sh, LF line endings, the unixcheck stubs, and the sandbox, W^X and stale-build traps. Use when editing the Makefile, a shell script or Unix-only C, and when a report says "works on Windows, broken on OpenBSD".
---

# Unix portability

The maintainer runs every change on OpenBSD by copying the working tree there. Most development happens
elsewhere, so portability is checked by construction and by stubs, not by luck.

## The Makefile is strict POSIX make

Its header says what that means; the short form:

- no conditionals, no `$(shell)`, no wildcards or functions, no pattern rules, no `$^`, no `:=`, `?=` or `+=`;
- no `make -C` inside a recipe (use `cd dir && make`, or `make -f dir/Makefile ROOT=.`);
- every recipe line runs under `sh -e`; a `#` in a recipe line starts a comment; macros go before the target on a
  command line;
- anything that needs a decision is plain shell inside a recipe, or a script in `tools/gen/`.

A target added to the Makefile gets its line in the header's list of targets, and a new variable gets documented;
`make envcheck` checks the make settings too.

When a strict POSIX make is available (pdpmake), run the build under it after a Makefile change. GNU make accepting
a line proves nothing.

## Shell scripts are POSIX sh

`#!/bin/sh`, no arrays, no `[[`, no `local`, no process substitution, no `echo -e`, `$(...)` or backticks only.
Check with `dash -n script.sh` or `sh -n` on a system whose `sh` is not bash. Tools must be the POSIX ones with
POSIX options (`sed -i` is not portable; write to a temporary file and move it).

## LF line endings

A CRLF Makefile fails on OpenBSD with "Missing dependency operator", and a CRLF script fails with a `\r` in the
interpreter name. Windows tools read text mode and hide the problem, so do not look for it with `grep`:

```sh
git ls-files --eol | awk '$1 == "i/lf" && ($2 == "w/crlf" || $2 == "w/mixed")'     # must print nothing
```

Editors and scripts on Windows must write LF (`newline='\n'` in Python, binary mode otherwise).

## C

- C99. GNU or compiler-specific features go through `src/compat.h`.
- Platform code lives in `src/platform_*.c`, `src/audio_*.c` and the sandbox files, selected by the Makefile. No
  `#ifdef _WIN32` scattered through engine code where a platform function would do.
- `make unixcheck` compiles the Unix-only sources (X11, DRM, terminal, ALSA, sndio, the OpenBSD sandbox, the Forge
  JVM start-up) against stub headers in `tools/unixcheck/`, on any host. It must stay clean. When a Unix-only file
  starts using a new system function, add the declaration to the stubs.
- unixcheck proves that code compiles, not that it works. Say "compiled only, not run on OpenBSD" in the report
  when that is the case.

## OpenBSD-only symptoms: suspect these before the renderer

| Symptom | Usual cause |
|---|---|
| "Missing dependency operator", `\r: not found` | CRLF in the copied tree |
| Works until the game starts, then a file or socket fails; a frozen area after a resize; vsync flicker | the sandbox: `pledge` promises or `unveil` paths. Something needs a path that is hidden after the lock (Mesa's shared-memory fences use `/tmp`). `SC_NO_UNVEIL=1` is the quick test |
| The JVM will not start, or dies at the first compiled method | W^X: the client must be linked `-z wxneeded` and `-z nobtcfi` (`tools/gen/jvmlink.sh`) and sit on a `wxallowed` mount |
| `NoSuchMethodError` in a library class from a mod | a stale loader-only `slopcraft-forge.jar` beside the client |
| Mods do not load, Forge screens are empty | the report came from a front end built without the Forge layer; ask which build |
| An OpenGL error only there | ask for a log with `SC_GLDEBUG=1`, which names the call that raised it |

New code that opens a file, a socket or a device after start-up must be checked against the sandbox: where is the
lock taken (`sandbox_*` calls in `src/game.c` and `src/server_main.c`), what is unveiled, and which promises
remain. Work that needs the network before the game starts (downloading the game files) runs before the lock.

## Static linking

`make STATIC_LIBS=yes` links the libraries statically on Linux and the BSDs and takes the dependency closure from
`pkg-config --static`. On OpenBSD LuaJIT's unwinder needs the base system's `libc++abi`, which stays dynamic.

## Building elsewhere to check

A Linux container or VM with gcc catches a different set of warnings from clang (see `build-verify`). Copy the
tree with `git ls-files` (tracked and untracked-but-not-ignored), build in a fresh directory, and delete nothing
you did not create.

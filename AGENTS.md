# Working on SlopCraft as an agent

SlopCraft is a C99 reimplementation of Minecraft 1.12.2: a client (Win32, X11, DRM, terminal and headless front
ends), a dedicated server, a LuaJIT mod API, a Forge 1.12.2 compatibility layer that runs real mods on an in-process
Java 8 JVM, and an optional UltraFPS mode. Read `README.md` and `docs/DESIGN.md` first; they are the maintainer's
own words and outrank this file where they differ.

## Rules

These are not style preferences. Each one exists because breaking it cost the maintainer something.

- **`README.md` and `docs/DESIGN.md` are the maintainer's.** Read them, follow them, never edit them.
- **Vanilla-exact by default.** Without mods, normal mode must behave exactly like the real 1.12.2 client and server:
  same blocks, ticks, random numbers, saves, packets and picture. It must not get slower either: an engine hook for
  mods costs nothing when no mod uses it. A change to gameplay or to what is drawn belongs in a mod or in UltraFPS
  mode, and is documented as a difference.
- **No private details in the repository**: no user names, home directory paths, host names, LAN addresses, e-mail
  addresses, and no details of the machines used (CPU or GPU models, driver versions, OS editions). Describe a test
  machine generically ("a 4-core desktop", "a discrete GPU on Windows"). Run the `privacy-scan` skill before a commit.
- **Nothing of Mojang's or of a mod author's is committed.** Game files (`assets/`, `libraries/`, `resources/`), the
  decompiled reference source and third-party jars stay out of git. Assets added to the tree are original and made by
  a script in the tree.
- **Downloads need the maintainer's permission**, every time. That includes `make deps`, `make assets` and anything a
  test would fetch. Tests that exercise downloading use a stand-in server on 127.0.0.1.
- **Never put a window on screen.** Every game run uses `--no-show`, or the headless or terminal build.
- **Never run Mesa's d3d12 driver** (`GALLIUM_DRIVER=d3d12`): it leaks memory fast enough to take the machine down.
  llvmpipe and the tree's own software GL (`TTY_GL=soft`) are fine.
- **One heavy job at a time** (a build, a test suite, a game run), and check free memory before a large one. Kill only
  processes you started, by PID, and leave none running.
- **Only touch test data you created.** Never write into an existing saves directory or a player's `mods/` folder.
  Scratch game directories go under `build/`.
- **LF line endings everywhere.** The tree is copied to OpenBSD, where a CRLF Makefile does not parse.
- **C99.** Compiler extensions go through `src/compat.h`. The Forge layer is Java 8 only; never add or change `-Xmx`.
- **No OptiFine and no Cleanroom**: no features, file formats, option names or mentions.
- **Generated files are not kept in git** (`.gitignore` lists them: `src/*_lua.inc`, `docs/manual/ch/gen-*.tex`, two
  example mods' textures). A generator in the Makefile makes them.
- **Git:** the branch is `master`. Commit and push only when asked. Never rewrite history, never `git stash` in a
  shared tree, and never modify a published release without an explicit yes.

## Layout

| Path | What is there |
|---|---|
| `src/` | The engine, one flat directory; the file name prefix is the subsystem (`gui_`, `render_`, `server_`, `net_`, `gen_`, `mod_lua_`, `blocks_`, `mobs_`, ...). Objects are built next to the sources. |
| `src/forge/`, `java/` | The Forge layer: the JNI bridge in C, the shims and test mods in Java. |
| `tests/` | `run.sh` and one `test_<suite>.c` per suite; `tests/scripts/` holds frame-timed input scripts. |
| `docs/manual/` | The LaTeX manual. Chapter 4 is the architecture, 16 performance, 17 testing, 19 modding. |
| `docs/parity/` | One report per domain comparing this code with vanilla, class by class, with `file:line` citations. |
| `docs/examples/mods/` | Example mods (Lua and Forge) that double as test subjects. |
| `docs/slopcraft.6` | The man page. Every option and environment variable is in it. |
| `tools/gen/` | Generators and checkers run by the Makefile. The rest of `tools/` is untracked: toolchains, the JDK, the decompiled reference (`tools/src-mcp`), mod jars. |
| `build/` | All build and test output. Untracked. |

## Build

On Windows the compiler is the llvm-mingw bundled under `tools/`; put it first on `PATH`, because a system clang
without a sysroot fails on the first `#include`:

```sh
for d in tools/llvm-mingw-*/bin; do PATH="$PWD/$d:$PATH"; done; export PATH
make -j4
```

On Unix it is the system `cc` and libraries. The comment block at the top of `Makefile` describes every target and
variable; the ones used daily:

| Command | Builds |
|---|---|
| `make` | the client for this platform (`build/slopcraft`) |
| `make server`, `make headless`, `make tty`, `make drm` | the other front ends (`TTY_GL=soft make tty` for the software rasteriser) |
| `make FORGE=yes` | with the Forge layer required (`auto`, the default, builds it in when a JDK is found; `no` leaves it out) |
| `make STATIC_LIBS=yes` | libraries linked statically (Linux and the BSDs) |
| `make unixcheck` | compiles the Unix-only sources against stub headers, on any host |
| `make envcheck` | fails when an option, environment variable, script operation or GL path is undocumented |
| `make docs` | the manual (needs Python 3 and LaTeX) |
| `make example-mods` | installs the example mods, generating their textures |

All front ends share the objects in `src/`. Building another front end rebuilds them in its mode, so **run `make`
again before running tests**, or suites that link the tree's objects fail to link.

Warnings are errors in spirit: every build must finish with none.

## Test

```sh
sh tests/run.sh --list          # the suite names
sh tests/run.sh gui portal      # named suites
sh tests/run.sh                 # all of them (close to an hour)
make check ASAN=1               # under AddressSanitizer
```

A suite whose prerequisite is missing (LuaJIT, a JDK, the game files) reports "skipped" and does not fail. Run the
suites that cover what you touched while working, and the whole set before a commit. The `build-verify` skill has a
script that does the full pre-commit check.

A behaviour claim needs evidence: a unit check, a scripted run whose log is read back, or a screenshot. See the
`scripted-runs` skill for how to drive the game without a window.

## Documentation is part of the change

- A new option, environment variable, script operation or GL path goes into `docs/slopcraft.6` and chapter 3 of the
  manual; `make envcheck` enforces it.
- A change to how a vanilla class is covered goes into `docs/parity/<domain>.md`. Moving code moves the line numbers
  those files cite, so regenerate and check them: see the `parity-docs` skill.
- An optimization is documented in chapter 16 with its measurement and its off switch: see `perf-measure`.
- Code comments say why, in full sentences, and name the vanilla class or method being ported.

## Skills

Project skills live in `.claude/skills/`. Each is a `SKILL.md`, some with scripts beside it.

| Skill | Use it when |
|---|---|
| `build-verify` | building, choosing which suites to run, and running the full check before a commit |
| `scripted-runs` | driving the game by script to test behaviour or take screenshots without a window |
| `parity-docs` | code moved or parity entries changed, and the citations need regenerating and auditing |
| `perf-measure` | measuring performance or adding an optimization |
| `forge-testing` | building the Forge shims and testing Java mods |
| `unix-portability` | a change touches the Makefile, shell scripts or Unix-only code, or a bug shows only on OpenBSD |
| `agent-worktrees` | several agents work in parallel and their work is merged back |
| `privacy-scan` | before any commit or release: private details and secrets |
| `release-build` | producing binaries for a release |

## Reporting

End a task with a short report: what changed (files), any behaviour change, the evidence (builds, suites,
screenshots), what was not verified and why, and that no process is left running. Say plainly when something is a
fallback, untested or only estimated.

---
name: build-verify
description: Build SlopCraft, pick the test suites that cover a change, and run the full pre-commit verification (every front end with no warnings, the platform and documentation checks, the suites, the manual). Use when building, when a build or link fails oddly, when deciding what to test, and before any commit.
---

# Building and verifying

## Toolchain

Windows: the llvm-mingw under `tools/` must be first on `PATH`. A system clang without a sysroot fails on
`stdio.h`, and the test recipes call plain `clang`.

```sh
for d in tools/llvm-mingw-*/bin; do PATH="$PWD/$d:$PATH"; done; export PATH
```

Unix: the system `cc`. The Makefile is POSIX make and must stay that way (see `unix-portability`).

`tools/` is untracked. A git worktree has none of it and must borrow it from the main checkout (see
`agent-worktrees`).

## Front ends share objects

Objects are built next to the sources in `src/`. `make server`, `make headless` and `make tty` rebuild them in
their own mode. Consequences:

- After building another front end, run `make` again before `sh tests/run.sh`. Otherwise the suites that link the
  tree's objects fail with undefined GL symbols.
- Never run two builds of the same tree at once.
- `make FORGE=yes` and `make FORGE=no` are different modes too.

## While working

Run only the suites that cover what you touched. `sh tests/run.sh --list` names them; the name usually matches the
subsystem:

| Touched | Suites |
|---|---|
| blocks, tile entities, redstone | `blocks tiles dispense physics` |
| items, inventory, containers | `items gui` |
| mobs, entities, AI | `mobs dragon physics` |
| world generation | `gen` |
| server, players, saving | `server saves integration` |
| protocol | `net server` |
| GUI and screens | `gui` |
| chunk rendering, LOD, portals | `render_chunks luaview portal particles` |
| Lua mod API | `mods luareg luasys luafluid luastruct luaview vehicles portal` |
| Forge layer | `forge forgefix screentest fluidmix forgetty` |
| commands | `commands` |
| downloading game files | `fetchui` |
| software GL, terminal front end | `gl_soft tty_input` |

Logs are in `build/tmp/test_<suite>.log`. A suite passes when its summary line reads `rc=0 0 FAIL-lines`.
"skipped" means a prerequisite is missing, not a pass: say so in the report.

## Before a commit

```sh
sh .claude/skills/build-verify/verify.sh            # everything; close to an hour
sh .claude/skills/build-verify/verify.sh gui net    # the builds and checks, but only these suites
```

It checks line endings and parity citations, builds headless, server, terminal (software GL), the client and the
client with Forge, runs `make unixcheck` and `make envcheck`, the suites, and `make docs`. It prints one line per
step and ends with `VERIFY: ok` or `VERIFY: FAILED` and the failing steps. Logs go to `build/tmp/verify/`.

Every step must be clean:

- Builds: `rc=0 warnings=0`. Fix warnings; do not silence them.
- `envcheck`: a new option, environment variable, script operation or GL path must be in `docs/slopcraft.6` and
  `docs/manual/ch/03-running.tex`.
- Suites: all listed as `rc=0 0 FAIL-lines`.
- Docs: no undefined references in the manual's log.

`make docs` leaves `docs/manual/manual.pdf` and the generated tables behind; `(cd docs/manual && make clean)`
removes them. They are ignored by git either way.

## gcc

The tree is developed with clang. gcc finds a few things clang does not. When a Linux machine or container is at
hand, build there with `make -j4 FORGE=no` and read the warnings: format-truncation notes on bounded `snprintf`
calls and `-Wclobbered` around `setjmp` are known and accepted; anything else is new.

## AddressSanitizer

`make check ASAN=1` (or `ASAN=1 sh tests/run.sh <suite>`) builds a second set of objects under `build/asan/` and
runs the suites against it. Use it after touching memory management, parsers or the mod API.

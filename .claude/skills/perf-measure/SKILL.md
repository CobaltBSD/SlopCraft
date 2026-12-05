---
name: perf-measure
description: Measure SlopCraft's performance and add optimizations the project will accept - the exactness constraint, the benchmark scene and the built-in instruments, interleaved A/B runs, the off switch every optimization needs, and how it is written up in chapter 16. Use before proposing, implementing or reviewing any performance change.
---

# Measuring and optimizing

## What an optimization may not do

Normal mode is vanilla-exact. An optimization must produce the same blocks, light, ticks, packets, save bytes,
random-number sequence and picture as the code it replaces. That rules out, in normal mode, anything that reorders
ticks or updates, skips work whose side effects can be observed, or changes per-vertex light or geometry.

- A change that alters behaviour or picture can only be an **UltraFPS** option, off by default and documented as a
  difference (`docs/manual/ch/16-ultrafps.tex`, `docs/parity/ultrafps.md`).
- The renderer's baseline is OpenGL 1.1 fixed function. A faster path is probed at run time and has the 1.1 path
  beside it.
- A hook added for mods must cost nothing when no mod uses it.

## Read what is already there

`docs/manual/ch/16-performance.tex` records every optimization made so far, what was measured and what was tried
and dropped. Read the sections for the area you are looking at before proposing anything: the common ideas are in
there already, several with the reason they were rejected.

## Measure first

Guessing is not allowed here. Find where the time goes, then decide.

| Instrument | Answers |
|---|---|
| `SC_PROFILE=1` | the frame split into buckets every 20 frames (`SC_PROFILE_CPU=1` leaves out the `glFinish` calls) |
| `SC_FRAMELOG=1` | frame-time distribution each second (p50, p99, max); `=2` logs each spike |
| `SC_TICKLOG=1` | the server tick by phase |
| `SC_STREAMLOG=1` | how fast the world arrives: chunks generated, read, meshed, the provider's time |
| `--frames N` | an fps line each second and a clean exit |
| `tools/memtrack.py` | memory over a run |

Chapter 16's "Profiling" section describes each and the others not listed here.

## The benchmark

Chapter 16, "The benchmark", defines the scene every comparable figure uses: a reference world frozen under
`build/perfbench/pristine` (not in the repository; the chapter says how it is made), copied fresh before each run,
spectator at a fixed camera, in two shapes: standing still and travelling. Use it, so numbers can be compared with
the ones in the chapter. A change to world generation or the server tick uses the travelling shape; a rendering
change uses both.

```sh
rm -rf build/perfbench/saves/bench && cp -r build/perfbench/pristine build/perfbench/saves/bench
SC_FRAMELOG=1 SC_TICKLOG=1 build/slopcraft --gamedir build/perfbench --world bench \
    --script still16.txt --frames 14000 --width 854 --height 480 --no-show
```

## Comparing

- **Interleave**: off, on, on, off (or more pairs), never all of one arm and then all of the other. The machine
  is shared and drifts.
- Start every run from a fresh copy of the world.
- Report the figure the user feels: longest tick or frame per second and p99, not only the mean.
- Prove exactness, do not assert it: hash the result in both arms (chunk bytes, light, pending ticks, packets sent,
  the random state) and show the hashes equal. For a rendering change compare screenshots pixel by pixel in several
  scenes. `tests/test_gen.c` holds the vanilla world-generation oracle.
- One heavy run at a time, and never Mesa's d3d12 driver.
- Say what was not measured (a render distance, many players, a software rasteriser) instead of extrapolating
  silently.

## Every optimization has an off switch

So a regression can be bisected in the field without a rebuild. Follow the existing style:

- an environment variable `SC_<NAME>`, where `0` selects the old code, for engine and server changes;
- a named GL path under `SC_GLOFF=<name>` for a rendering path.

Both must be documented in `docs/slopcraft.6` and `docs/manual/ch/03-running.tex`; `make envcheck` fails otherwise.

## Writing it up

A section in chapter 16 with: what was slow and how that was found, what the change does, why it is exact, the
before and after numbers with the scene and the method, and the switch. Describe the machine generically (core
count, "a discrete GPU"): no model names. Then update the parity report if an entry's wording is affected (see
`parity-docs`).

A proposal that was measured and not implemented is worth a paragraph too, with the estimate and the reason, so the
next sweep does not redo it.

---
name: forge-testing
description: Build and test SlopCraft's Forge 1.12.2 compatibility layer - the loader-only and full shims, building into a separate directory so the working jar is never overwritten, scratch game directories for Java mods, the test mods and their suites, and how to find which API a real mod needs. Use when touching src/forge, java/, or debugging a Forge mod that misbehaves.
---

# The Forge layer

Two halves: C in `src/forge/` (the JVM start-up and the JNI bridge between the engine and Java) and Java in
`java/` (the shim that presents Forge's and Minecraft's API to a mod). `docs/manual/ch/19-forge.tex` is the
reference; `java/Makefile`'s header says exactly what is built from what.

## Constraints

- **Java 8 only.** `tools/gen/findjdk.sh` picks the JDK: `JAVA_HOME` if it is a Java 8 JDK, else a bundled
  `tools/jdk*`, else the system's. Never raise the language level.
- **Never add or change `-Xmx`** anywhere, in code, defaults, tests or docs.
- **Nothing derived from Mojang's or Forge's jars is committed or shipped.** The full shim is generated from the
  vanilla client jar, the MCP mappings and Forge's jars, all untracked (`libraries/`, `tools/mcp`, `tools/forge`).
  The generated `slopcraft-forge.jar` is build output only.
- Third-party mod jars used for testing live under untracked `tools/` and are never committed. Getting a new one is
  a download and needs the maintainer's permission.

## Two shims

| Shim | Built by | Contains |
|---|---|---|
| loader-only | `cd java && make` | the FML half: discovery, ordering, the event bus, the lifecycle, plus the test mods |
| full | `cd java && make full full-mods` | the above and the generated `net.minecraft.*` API real mods call |

The root Makefile builds what its inputs allow when `FORGE=auto` or `FORGE=yes`.

A loader-only jar left beside a client that expects the full one shadows real library classes with stand-ins and
fails with `NoSuchMethodError`. When a mod suddenly cannot find Guava methods, check which jar is being loaded.

## Never build experiments into `build/`

`build/slopcraft-forge.jar` and the client beside it may be the copy the maintainer is running. Build experiments
somewhere else and point a scratch game directory at them:

```sh
(cd java && make full full-mods B=build/forge-test)      # several minutes
```

`B` is relative to the project root. The binpatches step needs `unpack200`, which only JDKs up to 13 ship; pass
`UNPACK200=/path/to/unpack200`, or copy an existing `build/forge/binpatches.jar` to `build/forge-test/forge/` to
skip the step.

A scratch game directory selects its shim with a `slopcraft-forge.txt` (man page, "Forge layer"):

```
jar=/absolute/path/to/build/forge-test/slopcraft-forge.jar
jvmArgs=-Dslopcraft.forge.traceTiles=true
```

The `.classpath` file beside the jar is read automatically. Put the mod jar in `<gamedir>/mods/` and run as in the
`scripted-runs` skill. Give each mod under test its own game directory when two mods share a mod id (the Lua and
Java example mods do).

## The test mods and their suites

`java/testmods/` holds small mods, each exercising one area (registration, events, GUIs, rendering hooks, fluids,
core mods, data fixers). `docs/manual/ch/17-testing.tex`, "The test mods", says what each is for.

| Suite | Needs |
|---|---|
| `forge` | a JDK's `jni.h` |
| `forgefix`, `screentest`, `fluidmix` | a client built with the layer in (`make FORGE=yes`), the full shim and its test mods; the last two also LuaJIT |
| `forgetty` | also a terminal build with the layer in (`make FORGE=yes tty`) |

Each reports "skipped" when its prerequisite is missing. After `make tty` or `make server`, run `make FORGE=yes`
again before these suites.

## Debugging a real mod

- `jvmArgs=-Dslopcraft.forge.traceTiles=true`, `traceModels=true`, `dumpRegistries=true`: see the man page for the
  full list.
- **Which API does the mod actually call?** Run `javap -c` over every class in the mod's jar, map the `func_` and
  `field_` names to MCP names with `tools/mcp/methods.csv` and `fields.csv`, and match them against
  `slopcraft/forge/stubs.txt` inside the shim jar, walking superclasses. A method that is still a generated stub
  is the first suspect.
- A throwaway probe is often fastest: reflect into the mod's statics from the bridge's receive or tick path, read
  what you need, then remove the probe.
- Client-side tile entities of some mods only get their fields from a packet answered for the right player and
  chunk; test with a machine in a chunk whose x and z differ.
- GUI tests of a mod's screens go by click coordinates. Fix the window size and GUI scale (copy an `options.txt`)
  and compute positions from the container's size; back up and restore any config file a mod's config screen
  writes.

## When the bridge changes

A new native method, a changed signature or a new callback touches both halves: the C side in
`src/forge/forge_bridge.c` and the Java declaration. Rebuild both, run `forge` and `forgefix`, and update
chapter 19 and `docs/parity/modding.md` (whose citations are moved by hand; see `parity-docs`).

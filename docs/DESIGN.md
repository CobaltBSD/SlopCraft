# SlopCraft

SlopCraft is a reimplementation of Minecraft 1.12.2 in C.

## Features
SlopCraft has 100% feature parity with Vanilla Minecraft 1.12.2, with the ONLY exceptions being as follows:
- Realms, Microsoft/Mojang auth, telemetry and any other online "features" which require phoning home to Microsoft's servers.
- pledge/unveil sandboxing (OpenBSD only)
- The modding APIs
- The F3 debug screen's Java line: without the Forge layer no Java runtime is running, so it reads "SlopCraft <build> 64bit" instead of "Java: <version> 64bit" (with the Forge layer it is Vanilla's).

All deviations that improve performance/QoL while not meaningfully altering worldgen, gameplay or compatibility are allowed. Deviations that may alter gameplay are allowed and encouraged as long as they are featured only as part of UltraFPS mode (see below).

In the source tree, utilize the `docs/parity` directory to identify and address any parity issues, as well as the manual found in `docs/manual`. It is critical that Vanilla SlopCraft appears indistinguishable from regular Minecraft when playing -- worlds from one should load the same in the other, and Minecraft servers should be fully playable in SlopCraft. It is critical that all tick-dependent functionality (such as certain redstone contraptions) behave identically to regular Minecraft.

## Mods
SlopCraft contains two modding APIs:
### LuaJIT API
The native API of SlopCraft is based on LuaJIT. It features 100% feature parity with the Forge API (see below). It features extensive additional APIs for making the game how you want it to be.

Disabled by default, the following example mods are provided:
- LOD renderer
- 128-chunk rendering distance
- Non-Euclidian rooms
- Realistic vehicles
- A few less-notable reference implementation mods found in docs/examples/mods are also provided
### Forge API
The Forge API utilizes a Java runtime, and is a compatibility layer for running Forge mods. It implements 100% of Forge's API, except in areas that specifically concern Java-specific behavior such as mixins. A disabled-by-default example mod is shipped called "CopperCraft," but you can also just try loading any other Forge mod as well. Those that do not meddle too deeply in Minecraft's internals should work.

## UltraFPS Mode
SlopCraft supports an "UltraFPS" mode which can be enabled using a command-line flag. This flag aggressively optimizes for performance and memory usage, and unlocks granular performance settings, especially on constrained platforms, and will tolerate larger parity deviations to make that happen. Compatibility/worldgen must still be identical, but everything else is fair game. It is compatible with the LuaJIT mod loader, but not the Forge layer.

## Optimization
SlopCraft is intended for x86\_64, arm64 and riscv64 platforms and shall be optimized utilizing the following:
- Proper multithreading/parallelism
- Assembly-level optimizations where acceptable
- Optimized third-party libraries
- OpenGL/shader optimizations

## Documentation
Documentation that is intended purely for LLM ingestion should be written in markdown format (such as the parity notes). Documentation intended for both Human consumption and LLMs shall be written using LaTeX (such as the manual).

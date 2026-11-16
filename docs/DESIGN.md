# SlopCraft

SlopCraft is a reimplementation of Minecraft 1.12.2 in C.

## Features
SlopCraft has 100% feature parity with Vanilla Minecraft 1.12.2, with the ONLY exceptions being as follows:
- Realms, Microsoft/Mojang auth, telemetry and any other online "features" which require phoning home to Microsoft's servers.
- pledge/unveil sandboxing
- The LuaJIT API
- All deviations that improve performance/QoL while not meaningfully altering worldgen, gameplay or compatibility are allowed.
- The F3 debug screen's Java line: without the Forge layer no Java runtime is running, so it reads "SlopCraft <build> 64bit" instead of "Java: <version> 64bit" (with the Forge layer it is vanilla's).

In the source tree, utilize the `docs/parity` directory to identify and address any parity issues, as well as the manual found in `docs/manual`. It is critical that Vanilla SlopCraft appears indistinguishable from regular Minecraft when playing -- worlds from one should load the same in the other, and Minecraft servers should be fully playable in SlopCraft. It is critical that all tick-dependent functionality (such as certain redstone contraptions) behave identically to regular Minecraft.

## Mods
SlopCraft contains two modding APIs:
### LuaJIT API
The native API of SlopCraft is based on LuaJIT. It features 100% feature parity with the Forge API (see below).
### Forge API
The Forge API utilizes a Java runtime, and is a compatibility layer for running Forge mods. It has 100% feature parity with Forge, except in areas that specifically concern Java-specific functionality that is unreconcilable with SlopCraft's C codebase.

## UltraFPS Mode
SlopCraft supports an "UltraFPS" mode which can be enabled using a command-line flag. This flag aggressively optimizes for performance and memory usage, and unlocks granular performance settings, especially on constrained platforms, and will tolerate larger parity deviations to make that happen. Compatibility/worldgen must still be identical, but everything else is fair game. It is compatible with the LuaJIT mod loader, but not the Forge layer.

## Optimization
SlopCraft is intended for x86_64 platforms and shall be optimized utilizing the following:
- Multithreading/parallelism
- Assembly-level optimizations where acceptable (x86_64)
- Optimized third-party libraries
- OpenGL/shader optimizations

## Documentation
Documentation that is intended purely for LLM ingestion should be written in markdown format (such as the parity notes). Documentation intended for human consumption shall be written using LaTeX (such as the manual).
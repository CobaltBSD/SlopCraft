# SlopCraft

Minecraft 1.12.2 in C. Entirely vibe-coded, but achieves full gameplay parity with astronomically better performance.

## Features
* 100% feature parity and compatibility with Minecraft, with the exception of functionality requiring third-party platforms - It can even join Vanilla MC multiplayer servers, as long as they are set to Offline Mode.
* Many graphical frontends - Xlib and Win32 are the main options supported on \*nix and Windows respectively. Also supported are an ncurses-based terminal frontend (you can play it through SSH!) and a DRM frontend.
* Cross-platform - Primary tested operating systems are OpenBSD and Windows, but it will also build and run on Linux and other BSDs. MacOS is not tested or supported at this time.
* Multi-architecture - Leverage architecture-specific extensions for amd64, arm64 and riscv64.
* Extreme optimization - Rough measurements indicate that average frames-per-second are many times higher than Java-based Minecraft. Testing on i7-13700KF w/ RX 9060 XT on OpenBSD, Vanilla 1.12.2 achieves an average of 120 FPS. The same configuration on SlopCraft averages well above 1000 when uncapped. This is achieved through a combination of highly-optimized libraries, assembly code, proper multithreading among other techniques.
* Modding support - A novel LuaJIT modding API is supported. We include some fun-but-pointless mods for your amusement, such as non-Euclidian rooms, an LOD renderer and realistic vehicles. An experimental and limited-scope Forge compatibility layer is also provided. This compatibility layer requires an OpenJDK 8 runtime.
* Written in C99 - Very few dependencies, compiles in under a minute on most hardware.
* Vanilla-compatible - You can load your Vanilla 1.12.2 worlds and join Vanilla 1.12.2 servers. Please create backups before loading any old worlds. The goal of SlopCraft is full 1.12.2 parity. Some parity-breaking features are offered (such as 'UltraFPS mode,' which further improves FPS at the expense of parity), but all of these are opt-in.

## Installation
Pre-built binaries are provided in the Releases section.

Alternatively, you can download the source code and run `make`. You will need X11+Mesa development headers; please refer to your distribution's package management for obtaining these and other build dependencies. View the large comment at the top of the Makefile for additional options and build targets.

You will also need Minecraft assets. For legal reasons, we cannot distribute these. Luckily, they are publicly hosted on Microsoft's servers and we provide the tools to download them.

## Contributing
All contributions must be produced using AI. Bonus points if your state which model you're using, and even more points if it is locally-hosted. The only exceptions to this rule are this README.md file and the design document located at docs/DESIGN.md, both of which were written by meatbags.

## License
SlopCraft is licensed under the public-domain-equivalent 0BSD license, except for a few third-party components. See `LICENSE`.

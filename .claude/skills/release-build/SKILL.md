---
name: release-build
description: Produce SlopCraft release binaries for Windows, Linux and OpenBSD - what to build on each system, static linking, what may and may not be shipped, checking the archives for embedded private paths, and the approval needed before anything is published or replaced. Use when asked to cut a release, build prebuilt binaries, or change a published release.
---

# Release builds

## Before building

1. The tree is committed and the full verification passes (`build-verify`).
2. `privacy-scan` is clean on the tracked files.
3. The maintainer has said which commit, which version name and which platforms.

## What goes in an archive

- the client and the dedicated server for the platform, stripped;
- `LICENSE`, `NOTICE`, `docs/slopcraft.6`;
- a short `README.txt`: what it is, that the game files are downloaded on first start or with `--fetch-assets`,
  what the binary needs from the system, and how to get the Forge layer.

## What never goes in an archive

- **Game files.** Nothing from `assets/`, `libraries/` or `resources/`. The program downloads them, with the
  player's consent, from Mojang's servers.
- **`slopcraft-forge.jar`.** It is generated from Mojang's and Forge's jars. A player who wants the Forge layer
  builds it from their own files (`java/Makefile` says how); the README says so.
- **Mod jars, the decompiled reference, toolchains.**
- **The Windows icon question.** `tools/gen/mkicon.sh` builds the executable's icon from the vanilla window icons
  found in the builder's own game files, so a Windows client built on a machine that has the game files embeds
  Mojang's icon. Raise this with the maintainer before publishing a Windows binary; do not decide it yourself.

## Per platform

| Platform | Build | Notes |
|---|---|---|
| Windows | `make -j4 FORGE=yes`, `make server`, then strip with the toolchain's `llvm-strip` | the Windows dependencies are linked statically already (`make deps`) |
| Linux | `build_unix.sh` (below) | glibc and the X11 and GL libraries stay dynamic; everything else is static |
| OpenBSD | `build_unix.sh` | base libraries stay dynamic; state the OpenBSD release it was built on, binaries do not carry across releases |

`make release` (`-O3` with link-time optimisation) and `make pgo` (the same with a training run) produce a faster
client with bit-identical results; the Makefile's "release and profile-guided builds" section explains the flags
and why `-march`, `-ffast-math` and FMA contraction are forbidden. Use them when the maintainer asks for an
optimised build; a plain build is the default for a release.

### Linux and OpenBSD

Build in a fresh directory on the target system (a container or a VM), from a tar of the tree made with
`git ls-files`:

```sh
sh build_unix.sh SRC.tar WORKDIR JDK_HOME OUT.tar.gz README.txt NAME
```

`WORKDIR` must not exist yet; the script creates it and deletes nothing. It builds the client and server with
`FORGE=yes STATIC_LIBS=yes`, strips them, packs the archive and prints what the client still needs from the system
(`ldd`). Two things in it are deliberate:

- The C half of the Forge layer needs only `jni.h`, which is compatible across Java versions, so the script makes a
  stand-in `JAVA_HOME` that exposes whatever JDK the system has. The layer still *runs* only on a Java 8 JVM.
- A placeholder jar with a matching stamp stops the build from generating the shim, since the jar is not shipped.

Check the output: no warnings, and the `ldd` list holds only system libraries.

## Check every archive before it leaves the machine

```sh
python .claude/skills/privacy-scan/bin_strings.py <each stripped binary>     # must report 0 hits
```

Debug information holds the checkout path, so an unstripped binary always has hits: strip first. A dependency
compiled with absolute paths in `__FILE__` puts the builder's home directory into the binary even after stripping. If a
stripped binary has hits, find the library, rebuild it with `-ffile-prefix-map` (as `tools/deps/fetch.sh` does), relink and
check again. Also unpack each archive and list it: only the files named above.

Then run each binary once where it was built: `--version` or `--help`, and the server as far as its EULA stop.

## Publishing

Creating a release, uploading an asset, replacing an asset and deleting a release are all outward-facing and hard
to undo: downloads may already have been made. **Each needs an explicit yes from the maintainer in the
conversation**, naming the release. A build finishing is not that yes, and an approval for one release does not
cover the next.

- Use the maintainer's stored git credential through a credential helper; never print or write down a token.
- The release notes say what is in the archives, what each needs from the system, what was tested on each
  platform and what was not.
- If a published archive turns out to contain something it should not, say so at once with the specifics, propose
  the replacement, and wait.

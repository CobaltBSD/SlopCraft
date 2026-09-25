# Hello Mod — the example Forge mod

A complete, ordinary Minecraft Forge 1.12.2 mod: `@Mod`, `@Mod.Instance`, `@SidedProxy`, `@Mod.EventHandler`,
`@SubscribeEvent`, an `mcmod.info`, a client proxy and a server proxy. It is the example mod for SlopCraft's
optional Forge compatibility layer, and it is also what `tests/test_forge.c` runs.

## Be clear about what it proves

**A Forge mod cannot change the game yet.** SlopCraft's Forge layer discovers mod jars, constructs them, injects
their annotations and drives them through Forge Mod Loader's whole lifecycle — but the `net.minecraft` API a real
mod calls (`Block`, `Item`, `World`, `Entity`, …) is unfinished and is not connected to the engine, so anything a
mod registers is dropped. See the Forge chapter of the manual.

So this mod deliberately does nothing but prove that it was loaded. It touches no `net.minecraft` class, adds no
block, no item and no recipe, and puts nothing in the world. Every callback it receives it logs, through FML's
per-mod logger, and it writes the sequence to `<gamedir>/config/hellomod-stages.txt`. A mod that did more would
be a mod that quietly did not work.

## Building and installing it

From the project root:

    make forge          # the client with the layer, the shim jar, and build/testmods/hellomod.jar
    make -C java        # just the Java side, if the client is already built
    make example-mods   # copy the jar (and the Lua examples) into 1.12.2/mods

`make forge` needs a JDK for `jni.h` — `JAVA_HOME`, or the bundled `tools/jdk-*`. The jar is reobfuscated to SRG
names exactly as a release mod is, so it is loaded through the same path a downloaded mod would be.

## What you should see

    [INFO] forge: Java ./tools/jdk-17.0.20.1+1
    [INFO] forge: 1 mod(s): hellomod@1.0.0
    [INFO] [hellomod/INFO] lifecycle: preInit
    [INFO] [hellomod/INFO] Hello from Hello Mod v1.0.0, config would go in hellomod.cfg
    [INFO] [hellomod/INFO] lifecycle: proxy=client
    [INFO] [hellomod/INFO] lifecycle: newRegistry
    [INFO] forge:   hellomod 1.0.0 (Hello Mod): loaded
    [INFO] forge: 1 mod(s) from 1.12.2/mods (main menu -> Mods for the list)
    [INFO] [hellomod/INFO] lifecycle: init
    [INFO] [hellomod/INFO] lifecycle: postInit
    [INFO] [hellomod/INFO] lifecycle: loadComplete
    [INFO] [hellomod/INFO] every FML callback arrived, in order:
           preInit,proxy=client,newRegistry,init,postInit,loadComplete
    [INFO] forge: 1 of 1 mod(s) loaded

and, on the main menu's **Mods** screen, `Hello Mod 1.0.0` with `Forge - hellomod.jar` under it.

One warning in that log is expected and is the point of the paragraph above:

    [WARN] forge: registries are not bridged - blocks, items, entities and recipes a mod registers are ignored

A client built **without** `make forge` has no Forge layer at all. It will not load this jar, and says so:

    [WARN] mods: hellomod.jar is a Forge mod (.jar) and this build has no Forge layer, so it is ignored
           - build the client with "make forge" to load it

## Files

    src/com/example/hello/HelloMod.java      the @Mod class and every lifecycle callback
    src/com/example/hello/CommonProxy.java   the @SidedProxy target, and its two sides
    src/com/example/hello/ClientProxy.java
    src/com/example/hello/ServerProxy.java
    resources/mcmod.info                     the metadata the Mods screen shows

Starting your own mod from this one means copying the directory, renaming the package and the `modid`, and
adding it under `java/testmods/` — `make -C java testmods` builds every directory there that has a `src/`.

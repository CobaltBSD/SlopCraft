# coretest

A Forge coremod, the smallest that proves the path works: an `IFMLLoadingPlugin` (named by `FMLCorePlugin` in
`MANIFEST.MF`) whose `IClassTransformer` rewrites a method with ASM's tree API, and an `@Mod` in the same jar
(`FMLCorePluginContainsFMLMod`) that reports what happened.

`CoreTest.patched()` returns `false` in the source. The transformer replaces its body with `return true`, and counts
the vanilla classes it sees go past. At init the mod logs both:

    coretest: patched() = true, the transformer saw N net.minecraft classes

A `false` means the transformer never ran on the mod's class; a count of 0 means it never saw the game's classes.

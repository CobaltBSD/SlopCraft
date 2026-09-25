# Coppercraft (Forge)

The Forge half of a pair of sample mods. The Lua half is `docs/examples/mods/coppercraft` and does the same four
things through SlopCraft's own modding API; this one does them the way a released Forge 1.12.2 mod does.

| | what it registers | Forge call |
|---|---|---|
| items | copper ingot, copper wand | `RegistryEvent.Register<Item>` |
| block | copper ore, dropping the ingot | `RegistryEvent.Register<Block>` |
| mob | copper golem, an `EntityIronGolem` subclass | `EntityRegistry.registerModEntity` |
| dimension | the Copper Flats, a flat stone-and-sandstone world | `DimensionType.register` + `DimensionManager.registerDimension` |
| screen | the Copper Forge, 3x9 slots | `NetworkRegistry.registerGuiHandler` + `IGuiHandler` |

The copper wand ties them together: right-click opens the screen, sneak-right-click travels to the dimension and
back.

## It does not compile yet, on purpose

This mod is written against the real Forge API rather than against the subset SlopCraft's shim currently has, so
that it is a fair acceptance test for the compatibility layer rather than a mod shaped around the layer's gaps.

`make -C java shim` reports what is missing. At the time of writing that is 2115 errors, and the packages this
mod needs are among them:

    net.minecraft.entity        the mob
    net.minecraft.world         the dimension
    net.minecraft.inventory     the screen's container
    net.minecraft.client.gui    the screen itself

That is step 2 of the dependency list in `docs/manual/ch/19-forge.tex`, and step 6 - bridging the registries onto
SlopCraft's C tables - cannot run ahead of it. Until both are done this mod is a specification with a compiler
check attached, which is why it is not in the `testmods` target: `make -C java` still has to succeed.

To try it once the shim is further along:

    make -C java testmods MODS="hellomod coppercraft"

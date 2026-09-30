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

## Building and running it

It builds against the full shim, the one made from the real Forge-patched vanilla and Forge classes (docs/manual
ch. 19, "The two shims"):

    make forge                            the client and the full shim, when libraries/, tools/mcp and tools/forge are there
    make -C java full full-mods           only the Java side: build/slopcraft-forge.jar and build/testmods/coppercraft.jar
    mkdir -p build/forgegame/mods && cp build/testmods/coppercraft.jar build/forgegame/mods/
                                          a game directory of its own: the Lua coppercraft has the same mod id

The loader-only shim (`make -C java`) has no vanilla classes to register anything with, so its `testmods` target
skips this mod - the `needs-full-shim` file beside this README says so - and `full-mods` builds it.

What to look for in the game: the *Coppercraft* creative tab; copper ore dropping two ingots; the copper golem (spawn
egg, or `/summon coppercraft:copper_golem`) in its copper skin with 60 health, taking a point of damage every ten
seconds in the rain; the wand opening the *Copper Forge* on right-click and travelling to the Copper Flats and back
on sneak-right-click. The screen's 27 slots are one shared store, kept in the mod's own `InventoryBasic` for as long
as the game runs.

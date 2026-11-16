# Example mods

Eleven worked examples of SlopCraft's two modding interfaces. Seven are Lua and live here; the other four are Forge
mods and live under [`java/testmods`](../../../java/testmods), because they have to be compiled.

| Mod | Kind | What it shows |
|---|---|---|
| [`examplemod`](examplemod) | Lua | the smallest complete mod: a block and an item, with their textures, generated models and translated names, on a creative tab of the mod's own |
| [`blockguard`](blockguard) | Lua | nothing but the event bus: cancelling a block break, reacting to a place, greeting a player, rewriting chat, counting ticks |
| [`copper_tools`](copper_tools) | Lua | dependencies: it declares `examplemod` as required and `blockguard` as optional, drops another mod's item, and puts its block on one of *vanilla's* creative tabs |
| [`coppercraft`](coppercraft) | Lua | all four registries at once: items and a block, a mob, a dimension of its own and a screen, tied together by a wand; the rest of the API - recipes over the ore dictionary, smelting, ore in the world, a config file, a `/copper` command, events, the scheduler and a network round trip; and what Forge has beyond its registries - a lamp with block states and behaviour, a beacon tile entity that ticks, saves, syncs and draws, a capability, a key binding (K) over a channel of its own, drawing in the world and on the HUD, the Copper Islands with a chunk generator of their own (`/coppercore islands`), and a coremod (`core.lua`) |
| [`coppermagic`](coppermagic) | Lua | Forge's registries past blocks and items: a potion with an icon, an attribute modifier and its own effect, three potion types brewed from an awkward potion, an enchantment with its own damage bonus and hit effect, the Copper Grove biome in the overworld's generator and in a dimension of its own (`/grove`), a coppersmith villager with his skin and trades, a sound event with its `sounds.json` and `.ogg` (`/zap`), advancements with Forge's conditions and a trigger of the mod's own, and Forge's `Configuration` over `config/coppermagic/coppermagic.cfg` |
| [`duskwatch`](duskwatch) | Lua | the events Forge posts on the client, in the terrain generator and in FML's lifecycle, and a dimension's provider: the Dusklands of endless dusk with a sky colour, sunrise glow, fixed sun and moon and a sky renderer of their own; HUD parts held back there (`render_overlay_pre`), fog, camera roll and field of view; lava lakes and trees left out of their terrain; greyer grass; `/duskwatch go` (alias `/dw`, with Tab completion) and a client command `/dusksky`; JSON recipes in `assets/recipes` with `_constants.json`, an ore ingredient, NBT and a `forge:mod_loaded` condition, and a recipe of its own kind |
| [`copperworks`](copperworks) | Lua | blocks and mobs past the basics: a pipe of its own shape and actual states, a crate with an inventory that hoppers and comparators reach, a battery whose charge is an item stack capability, and a crab with its own model and AI tasks |
| [`copperflow`](copperflow) | Lua | Forge's systems (manual ch. 19, "Forge's systems"): molten iron, a fluid with its own block and bucket; a smelter whose screen is its own shape - the furnace's background, a flame, an arrow and a tank gauge from the machine's synced data, a button - and whose tank fills a bucket; and a chunk loader that keeps its chunk loaded through ForgeChunkManager's tickets, across restarts |
| `hellomod` | Forge | that a Forge `.jar` is discovered, constructed and driven through FML's whole lifecycle; it touches no game class, so it runs on either shim |
| `coppercraft` | Forge | the same things written as a real Forge 1.12.2 mod, working in the game on the full shim (docs/manual ch. 19): its blocks, items, golem, dimension and its own `GuiContainer`, a ticking tile entity with a `TileEntitySpecialRenderer`, a key binding over a `SimpleNetworkWrapper`, `RenderWorldLastEvent` and HUD drawing, and the Copper Islands with its own `IChunkGenerator` and `ITeleporter` (`/copperdim`) |
| `coretest` | Forge | a coremod: an `IFMLLoadingPlugin` whose `IClassTransformer` rewrites a method with ASM's tree API before its own `@Mod` class loads |
| `rendertest` | Forge | drawing past `GlStateManager`: a `Framebuffer` of its own, a GL15 vertex buffer, a GL20 program, the main framebuffer's texture, the light map (`enableLightmap`, `setLightmapTextureCoords`, a vertex's own light), a layer on the players' renderers, a re-skinned spider with a renderer of its own, and the player and hand render events (see its source's header for what a screenshot shows) |

## Installing them

From the project root:

    make example-mods                          # into 1.12.2/mods, the game directory this repo ships with
    make example-mods GAMEDIR=build/testgame   # into another game directory

That copies each directory here into `<gamedir>/mods/`, and copies `build/testmods/hellomod.jar` too when a
build has produced it — a plain `make` does, when it finds a JDK to build the Forge layer with. Nothing else in
the game directory is touched.

The Forge Coppercraft is not installed with them: it is the Lua one's twin, with the same mod id, and the two
would register the same names. Give it a game directory of its own, after a `make forge` that built the full
shim:

    mkdir -p build/forgegame/mods && cp build/testmods/coppercraft.jar build/forgegame/mods/
    ./build/slopcraft --gamedir build/forgegame

By hand it is exactly the same thing — a Lua mod is a plain directory, and the client also accepts it zipped:

    cp -r docs/examples/mods/examplemod 1.12.2/mods/
    cd docs/examples/mods/examplemod && zip -r ../../../../1.12.2/mods/examplemod.zip .

Mods are read once at startup. Restart the client after adding one.

## Checking that they loaded

Open **Mods** on the main menu: every mod that loaded is listed with its version and description, and every mod
that failed is listed in red with the reason. The startup log says the same thing in one line:

    [INFO] mods: 1.12.2/mods: 3 Lua mod(s) loaded, 0 failed, 2 blocks, 1 items

If the count is zero, the same log line names the directory that was searched, which is usually the answer. A
`.jar` that nothing loaded is on that screen too, in red, by file name, with the reason — a client built
without the Forge layer, or one that found no Java to run it, says so there rather than only in the log.

## What they do when they are in

* `examplemod` adds `examplemod:copper_block` and `examplemod:copper_ingot`, both on an **Example Mod** tab of
  its own — page 2 of the creative menu, reached with the `>` button above the window. `/give @p
  examplemod:copper_ingot` still works; mod ids start above vanilla's, so nothing is displaced.
* `copper_tools` adds `copper_tools:copper_lamp`, which loads only because `examplemod` loaded first. It takes
  the other creative option and puts the lamp at the **end of vanilla's Decoration Blocks tab** instead of on a
  tab of its own.
* Whatever tab a mod item is on, the **search** tab finds it: typing `copper` there brings up all three.
* `blockguard` is deliberately intrusive, because that is how you can see an event bus working: it refuses to
  break bedrock and obsidian, refuses to build against obsidian and greets you when you join. It rewrites chat
  only when asked: a message starting with `!shout ` goes out in capitals. Delete its directory from
  `<gamedir>/mods` if you would rather it did not.
* `coppercraft` (Lua) adds `coppercraft:copper_ore` and two items on a **Coppercraft** tab, a **Copper Golem**
  (`/summon coppercraft:copper_golem`), a flat dimension of its own, and a 3x9 **Copper Forge** screen. The
  copper wand ties them together: right-click a block to open the forge, sneak-right-click to travel to the
  dimension and back. The startup line names what it registered:

        [INFO] mods: 1 Lua mod(s) loaded, 0 failed, 1 blocks, 2 items, 1 mobs, 1 dimensions, 1 screens

* `duskwatch` adds the Dusklands (`/duskwatch go`, `/dw home` to come back): a flat world held just past sunset
  under a full moon, its own band of stars, violet fog and a camera that sways a little; no vignette, air bubbles or
  boss bars are drawn there, and no lava lake or tree grows in it. Grass everywhere is a shade greyer. Three glass
  in the crafting grid make Dusk Glass, and with `blockguard` installed obsidian and glowstone dust make two obsidian.
* `hellomod` does nothing you can see. It logs each FML callback as it arrives and writes the sequence to
  `<gamedir>/config/hellomod-stages.txt`. That is the whole point of it: the Forge layer can load and run a mod,
  but the `net.minecraft` API a real mod calls is not connected to the engine, so a Forge mod's registrations are
  dropped. See `java/testmods/hellomod/README.md` and chapter 19 of the manual.

## Writing your own

Chapter 19 of the manual (`docs/manual/ch/19-modding.tex`) is the reference: the `mod.json` manifest, the
lifecycle, the sandbox and threading rules, the registry calls and the full event list. The shortest possible
mod is a directory holding

    mod.json    {"id": "mymod", "name": "My Mod", "version": "1.0.0"}
    init.lua    sc.on("ready", function() sc.log("hello") end)

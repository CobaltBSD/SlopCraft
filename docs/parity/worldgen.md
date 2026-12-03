# World generation parity

## Coverage
Every class under `net.minecraft.world.gen` (the five chunk generators, `ChunkGeneratorSettings`, the flat-world
parser, `MapGenBase` and the three carvers, the four noise generators), `net.minecraft.world.gen.feature` (all 46
`WorldGen*` classes), `net.minecraft.world.gen.layer` (all 21 layer classes and `IntCache`),
`net.minecraft.world.gen.structure` (the eight `MapGenStructure` families, their piece classes, `StructureStart`,
`StructureComponent`, `StructureBoundingBox`, the save/IO classes) and `.structure.template`, plus
`net.minecraft.world.biome` (all 29 files: `Biome` with its 62 registered biomes, every subclass, the three
decorators, `BiomeProvider`, `BiomeProviderSingle`, `BiomeCache`, `BiomeColorHelper`) and the spawn-point search in
`WorldServer`. The list was taken with `find tools/src-mcp/net/minecraft/world/gen tools/src-mcp/net/minecraft/world/biome`
and each class was compared with src/gen.c, src/gen_layer.c, src/gen_noise.c, src/gen_biome.c, src/gen_overworld.c,
src/gen_carvers.c, src/gen_features.c, src/gen_structures.c, src/gen_flat.c, src/gen_hell.c and src/gen_end.c. The
comparison concentrated on the order and number of `java.util.Random` draws, because one extra or missing draw moves
every later feature in the chunk. The biome registry (ids, names, base height, variation, temperature, rainfall,
snow, mutations) was diffed field by field against `Biome.registerBiomes`, the layer stack against
`GenLayer.initializeAllBiomeGenerators` (including the seed salts and the two river zooms that vanilla never seeds),
the decorator counts and ore tables against `BiomeDecorator` and every biome constructor, structure spacing/salts
against each `canSpawnStructureAtCoords`, and all 79 customized-world JSON keys against `ChunkGeneratorSettings`.
Chest loot tables, spawner mobs and structure entities cross into the blocks/entity modules through the hooks in
src/gen_biome.h (gw_set_loot_table, gw_set_spawner_entity, gw_set_tile_nbt, gw_spawn_structure_mob, gw_spawn_entity_nbt);
the two calls other modules make into the generator (recreateStructures when a saved chunk is loaded, src/world.c:1397,
and the bonus chest when a world is created, src/world.c:4109) are both in place.

## Exact
- `net.minecraft.block.Block.getBlockFaceShape` (UP, for BlockSnow.canPlaceBlockAt in World.canSnowAt) — src/gen_biome.c:943 — the generator's table now has BlockPistonBase (SOLID retracted, or extended facing down), BlockPistonExtension (SOLID facing up) and BlockTrapDoor (SOLID when the top half and closed) as vanilla overrides them, so the freeze pass puts snow on such blocks where vanilla does; slabs, stairs, snow, leaves, glass, ice, hoppers, cauldrons, farmland and grass paths as before. tests/test_gen.c test_vanilla_fixtures.
- `net.minecraft.tileentity.TileEntityEndGateway` (findExitPortal) — src/end_gateway.c:118 — Vec3d.normalize with MathHelper's float square root (a zero vector stays zero), the 16-step back/forward walk over Chunk.getTopFilledSegment (the highest section that exists, emptied or not), findSpawnpointInChunk in BlockPos.getAllInBox order (x fastest, then y, then z; first of equals kept), and when no end stone is found the fallback end island grown with a Random seeded from BlockPos.toLong of the exit position (x << 38 | y << 26 | z); WorldGenEndIsland and WorldGenEndGateway place with flag 2 (doBlockNotify false: no neighbour updates).
- `net.minecraft.world.WorldProvider` (canCoordinateBeSpawn, getAverageGroundLevel) — src/gen.c:577 — void biome always valid, otherwise the first non-air block above sea level must be grass; average ground level 4 in superflat, sea level + 1 elsewhere.
- `net.minecraft.world.WorldProvider` (flat biome) — src/gen_flat.c:272 — Biome.getBiome(flatGeneratorInfo.getBiome(), Biomes.DEFAULT): a preset naming an unregistered biome id gets Ocean, a registered one is kept; pinned by tests/test_gen.c.
- `net.minecraft.world.WorldServer` (createSpawnPosition, createBonusChest) — src/gen.c:585 — biome search in a 256-block radius with the world-seed Random, reservoir choice among forest/plains/taiga/taiga hills/forest hills/jungle/jungle hills, then up to 1000 random steps until the ground above sea level is grass; checked against the Java, spawn pinned by tests/test_gen.c. createBonusChest (src/gen_features.c:2541) makes up to 10 attempts around the spawn with World.rand and is called by world_create_with (src/world.c:4109) when the create-world screen's Bonus Chest option is on and hardcore is off.
- `net.minecraft.world.biome.Biome` — src/gen_biome.c:105 — all 62 ids 0..167 with vanilla names, registry names, heights, variations, temperatures, rainfall, snow/rain flags, water colours and mutation links (diffed against registerBiomes); `generateBiomeTerrain` (src/gen_biome.c:541) with the per-column `nextDouble` band, `nextInt(5)` bedrock, sandstone under sand and gravel below sea level; height-dependent temperature with TEMPERATURE_NOISE (src/gen_biome.c:412); grass/foliage colormap lookups (src/gen_biome.c:487); tree/flower/grass selection per class (src/gen_features.c:1998).
- `net.minecraft.world.biome.BiomeBeach` — src/gen_biome.c:79 — sand top and filler, no trees, reeds, cacti or dead bushes.
- `net.minecraft.world.biome.BiomeCache` — src/gen_layer.c:855 — per-chunk 16x16 cache of the voronoi layer; a pure cache, so lookups return exactly the provider's value.
- `net.minecraft.world.biome.BiomeColorHelper` — src/render_colors.c:26 — 3x3 averaged grass/foliage/water colours over gen_biome_grass_color / gen_biome_foliage_color (render module; the averaging was compared with the Java).
- `net.minecraft.world.biome.BiomeDecorator` — src/gen_features.c:2157 — the whole genDecorations order (ores, sand, clay, gravel, trees with extraTreeChance, big mushrooms, flowers, grass, dead bushes, lily pads, mushrooms, the fixed 10 reed attempts, pumpkins, cacti, 50 water / 20 lava springs) with every `nextInt(16) + 8`, getHeight/getTopSolidOrLiquidBlock choice and the short-circuit draws; ore counts, sizes and ranges taken from the world's generator options (src/gen_features.c:2133; parsed once when the generator is created, where vanilla re-parses the same unchanging string on every call, so the values are identical, including in the Nether and End); the shared per-biome chunkPos that cascaded population overwrites.
- `net.minecraft.world.biome.BiomeDesert` — src/gen_features.c:2393 — decorator counts, then the 1/1000 desert well one block above the surface and the 1/64 fossil.
- `net.minecraft.world.biome.BiomeEnd` — src/gen_biome.c:95 — dirt top/filler and the End decorator.
- `net.minecraft.world.biome.BiomeEndDecorator` — src/gen_end.c:283 — ores (which find no stone), the ten obsidian spikes from the seed's 16-bit key shuffled with `Collections.shuffle`, radii/heights/iron-bar cages, and now the ender crystal on each spike with its yaw drawn from the World Random (was missing, the dragon fight had to invent one later); crystal count checked in tests/test_gen.c.
- `net.minecraft.world.biome.BiomeForest` — src/gen_features.c:2423 — roofed-forest 4x4 grid of canopy trees / big mushrooms, the `nextInt(5) - 3` (+2 for flower forest) double-plant clusters that stop at the first success, then the decorator; birch/roofed/flower tree and flower rules (src/gen_features.c:2012, 2083); roofed-forest grass tint.
- `net.minecraft.world.biome.BiomeForestMutated` — src/gen_features.c:2013 — tall/normal birch coin flip.
- `net.minecraft.world.biome.BiomeHell` — src/gen_hell.c:243 — Nether biome with the empty BiomeHellDecorator.
- `net.minecraft.world.biome.BiomeHellDecorator` — src/gen_features.c:2360 — decorates nothing.
- `net.minecraft.world.biome.BiomeHills` — src/gen_biome.c:739, src/gen_features.c:2401 — stone/gravel tops from the surface noise per type, then 3..8 emerald ore attempts and 7 silverfish veins after the decorator; 2/3 spruce trees.
- `net.minecraft.world.biome.BiomeJungle` — src/gen_features.c:2484 — melon patch and 50 vine columns after the decorator; big/shrub/mega/cocoa jungle tree choice, fern ratio.
- `net.minecraft.world.biome.BiomeMesa` — src/gen_biome.c:648 — clay band table (src/gen_biome.c:603), bryce pillars with the pillar noise seeded from the previous world seed, forest plateau coarse dirt/grass, orange clay caps, the extra 20 gold veins at 32..80 (src/gen_features.c:2149). Fixed in this audit: the 15-block surface limit counted every y level instead of only stone blocks, so mesa and mesa plateau surfaces were bare stone; now guarded by tests/test_gen.c and checked in screenshots.
- `net.minecraft.world.biome.BiomeMushroomIsland` — src/gen_biome.c:75 — mycelium top, no trees/flowers/grass, one mushroom and one huge mushroom per chunk.
- `net.minecraft.world.biome.BiomeOcean` — src/gen_biome.c:114 — default surface and decoration.
- `net.minecraft.world.biome.BiomePlains` — src/gen_features.c:2379 — noise-selected flower/grass counts, 7 tall-grass clusters, 10 sunflower clusters for Sunflower Plains, tulip/daisy flower rules (src/gen_features.c:2062).
- `net.minecraft.world.biome.BiomeProvider` — src/gen.c:131 — getBiomesForGeneration (gen layer, 10x10 per chunk), getBiomes (index layer, cached), areBiomesViable (src/gen_structures.c:781), findBiomePosition reservoir sampling (src/gen_structures.c:798), getBiome.
- `net.minecraft.world.biome.BiomeProviderSingle` — src/gen.c:132 — single biome for the Nether, End, superflat and debug worlds, including its findBiomePosition draws.
- `net.minecraft.world.biome.BiomeRiver` — src/gen_biome.c:121 — default surface.
- `net.minecraft.world.biome.BiomeSavanna` — src/gen_features.c:2499 — 7 tall-grass clusters before the decorator, 4/5 acacia trees.
- `net.minecraft.world.biome.BiomeSavannaMutated` — src/gen_biome.c:757 — stone/coarse-dirt shattered surface and the decorator-only decorate.
- `net.minecraft.world.biome.BiomeSnow` — src/gen_features.c:2471 — Ice Plains Spikes: snow-block top, 3 ice spikes and 2 packed-ice paths before the decorator.
- `net.minecraft.world.biome.BiomeStoneBeach` — src/gen_biome.c:80 — stone top and filler.
- `net.minecraft.world.biome.BiomeSwamp` — src/gen_biome.c:771 — water holes and lily pads from GRASS_COLOR_NOISE at y 62, swamp grass/foliage colours, blue orchids, 1/64 fossil after the decorator.
- `net.minecraft.world.biome.BiomeTaiga` — src/gen_biome.c:749, src/gen_features.c:2456 — podzol/coarse-dirt mega taiga tops, mossy boulders, 7 fern clusters, pine/spruce/mega pine/mega spruce choice.
- `net.minecraft.world.biome.BiomeVoid` — src/gen_features.c:2362 — the 33x33 stone platform with the cobblestone centre under the spawn point.
- `net.minecraft.world.biome.BiomeVoidDecorator` — src/gen_features.c:2362 — only decorates chunks within 32 blocks of spawn.
- `net.minecraft.world.gen.ChunkGeneratorDebug` — src/gen.c:240 — barrier floor at y 60 and every block state of the registry on the y 70 grid (getBlockStateFor), the state list in Block.REGISTRY order with each block's BlockStateContainer.getValidStates order; all 5485 states and every cell of the 75 x 74 grid compared with vanilla's own ALL_VALID_STATES (`sh tests/oracle/run.sh debug`: 36864 cells, 0 differ).
- `net.minecraft.world.gen.ChunkGeneratorEnd` — src/gen_end.c:66 — island noise field, getIslandHeightValue with the simplex outer-island noise (src/gen_end.c:43), 2x2 interpolation, outer islands, chorus trees, end gateways; the End decorator now runs on World.rand as in vanilla and new gateways store their exit (100, 50, 0) with ExactTeleport (were missing).
- `net.minecraft.world.gen.ChunkGeneratorFlat` — src/gen_flat.c:322 — layer column, sea level from the layers, structure generators in vanilla HashMap order (Monument, Temple, Village, Mineshaft, Stronghold; checked by hashing the keys), lakes, lava lakes, dungeons and the decoration switch.
- `net.minecraft.world.gen.ChunkGeneratorHell` — src/gen_hell.c:74 — 5x17x5 height field, lava sea at 32, soul sand/gravel/netherrack surfaces with their per-column draws, the Nether population in vanilla order with the re-evaluated fire/glowstone loop bounds; fortresses are now populated regardless of the structures flag, as vanilla does for starts already in the map.
- `net.minecraft.world.gen.ChunkGeneratorOverworld` — src/gen_overworld.c:599 — noise field (every coefficient of generateHeightmap, amplified scaling, biome weights), setBlocksInChunk, replaceBiomeBlocks, generation order caves, ravines, then mineshaft, village, stronghold, temple, monument and mansion, populate order and seeding (src/gen_overworld.c:634), generateStructures for monuments (src/gen_overworld.c:680); surface heights pinned by tests/test_gen.c.
- `net.minecraft.world.gen.ChunkGeneratorSettings` — src/gen_overworld.c:310 — all 79 JSON keys with vanilla defaults, the fixedBiome remap and stop-at-first-error parsing. Factory.jsonToFactory reads the options through Gson 2.8.0's strict JsonReader (src/gen_overworld.c:61): comments, unquoted or single-quoted strings, trailing commas, '='/';' separators, NaN, leading zeros and bad escapes give the all-default Factory, keywords in any case, last duplicate key wins, text after the object ignored; JsonUtils' getters as vanilla's: a string where a number is expected stops the parse, a number where a boolean is expected reads false and goes on, a boolean string is "true" in any case, ints are LazilyParsedNumber.intValue (integer part, low 32 bits) and floats Float.parseFloat of the text; 30 cases pinned by tests/test_gen.c.
- `net.minecraft.world.gen.ChunkProviderServer` (loadChunk / populate) — src/gen.c:560 — neighbour-driven population (Chunk.populate's four 2x2 checks), cascading generation through block access, and recreateStructures for every chunk read from disk (gen_recreate_structures, called at src/world.c:1397 before population), gated per dimension like the vanilla generators.
- `net.minecraft.world.gen.FlatGeneratorInfo` — src/gen_flat.c:184 — version 2/3 preset strings, biome and structure option parsing.
- `net.minecraft.world.gen.FlatLayerInfo` — src/gen_flat.c:109 — `NxBlock:meta` layers with min Y bookkeeping.
- `net.minecraft.world.gen.IChunkGenerator` — src/gen.h:14 — generateChunk, populate, getNearestStructurePos (structs_find_nearest), generateStructures, recreateStructures (gen_recreate_structures). getNearestStructurePos and isInsideStructure ask the MapGenStructures each generator really owns (src/gen_structures.c:2066): the overworld all six with map features on, whatever its customized use* settings (a disabled village or mansion is still located); a flat world only those its preset names and none with structures off; the Nether and the End their one type. Where vanilla's lookup dereferences a null MapGenBase.world (a stronghold generator that never generated, a Nether fortress generator before its first generate or recreate) it reports an exception: /locate says commands.generic.exception and the eye of ender is not thrown. Mineshaft and fortress searches honour findUnexplored. getPossibleCreatures (structs_possible_creatures, src/gen_structures.c:5137): the overworld's swamp huts (isSwampHut, getStructureAt's component test) and, with useMonuments, monuments; the Nether's fortress pieces or fortress box over nether brick; nothing for flat, End and debug worlds. The advancements' location "feature" uses isInsideStructure. All checked against vanilla's code run headless (`Oracle find`) and pinned by tests/test_gen.c.

  Re-entrancy: `gen_generate_chunk` is a pure function of (seed, cx, cz) and of the `ChunkGenerator` it is given, so two
  generators may run it at once, on different threads, for the same or different chunks. Vanilla's mutable `Biome`
  instance fields (`topBlock`, `fillerBlock`, which `genTerrainBlocks` writes and `MapGenCaves.digBlock` and the
  decorators read back) and `BiomeMesa`'s lazily built bands and pillar noise are per generator (`ChunkGenerator.surf`,
  `ChunkGenerator.mesa`), not global; the structure-start warm-up that vanilla does inside `generateChunk` is hoisted
  out into `gen_warm_structures`, which `world_get_chunk` calls first, on the thread that owns the world, because it
  mutates the shared structure maps, reads live chunks and touches the structure data files; and `gen_prewarm` forces
  every lazy init (biome registry, simplex constants, light tables, the data fixer) so that a worker is never the first
  caller of one. `gen_populate_around` is unchanged and still belongs to the game thread: it writes blocks and entities
  into live neighbouring chunks, and the decorator state in src/gen_features.c (`deco`, `sim_world_rand`,
  `double_plant_type`) is still file scope. Generation is byte-identical either way; a 441-chunk hash sweep over eight
  seeds, world types and dimensions is unchanged, and two generators running concurrently produce the same hashes.
- `net.minecraft.world.gen.MapGenBase` — src/gen_carvers.c:289 — range 8 scan with the `i * l1 ^ j * l2 ^ seed` chunk seeds.
- `net.minecraft.world.gen.MapGenCaves` — src/gen_carvers.c:25 — addTunnel/addRoom with every float constant, the branch point, the 1/4 skip, water check, lava below y 10 and grass restore from the biome's current top block; recursiveGenerate draw chain (src/gen_carvers.c:132).
- `net.minecraft.world.gen.MapGenCavesHell` — src/gen_carvers.c:307 — Nether caves (lava check, y cap 120, netherrack only).
- `net.minecraft.world.gen.MapGenRavine` — src/gen_carvers.c:166 — 1/50 ravines with the per-layer width table.
- `net.minecraft.world.gen.NoiseGenerator` — src/gen_noise.c:1 — abstract base, nothing to port.
- `net.minecraft.world.gen.NoiseGeneratorImproved` — src/gen_noise.c:38 — permutation setup and populateNoiseArray incl. the 2D fast path and the y-cache, double for double. The 3D case (improved_populate3) computes the y/z cell, fade and the first two hash levels once per call/column instead of per element, keeps the y-cache quirk (lerps reused with the dy of the run's first k), and runs the y loop's tail through an SSE2 or AVX version picked at run time (src/cpu.c) with the same IEEE operations in the same order (no FMA); checked double for double against the plain loop over 576 chunks and 20000 random calls, and by test_gen's oracle.
- `net.minecraft.world.gen.NoiseGeneratorOctaves` — src/gen_noise.c:216 — octave loop with the 16777216 wrap.
- `net.minecraft.world.gen.NoiseGeneratorPerlin` — src/gen_noise.c:352 — simplex octave sums and getRegion.
- `net.minecraft.world.gen.NoiseGeneratorSimplex` — src/gen_noise.c:275 — getValue and add.
- `net.minecraft.world.gen.feature.WorldGenAbstractTree` — src/gen_features.c:1091 — canGrowInto, setDirtAt, setDecorationDefaults.
- `net.minecraft.world.gen.feature.WorldGenBigMushroom` — src/gen_features.c:1902 — brown/red caps, stems, random type draw.
- `net.minecraft.world.gen.feature.WorldGenBigTree` — src/gen_features.c:1490 — one shared instance like Biome.BIG_TREE_FEATURE, including the session-sticky heightLimit and leafDistanceLimit, leaf nodes, limbs, log axes; reviewed line by line.
- `net.minecraft.world.gen.feature.WorldGenBirchTree` — src/gen_features.c:1209 — normal and tall birch.
- `net.minecraft.world.gen.feature.WorldGenBlockBlob` — src/gen_features.c:936 — mossy boulders.
- `net.minecraft.world.gen.feature.WorldGenBush` — src/gen_features.c:757 — 64 attempts, mushroom light/soil rule, Nether height cap.
- `net.minecraft.world.gen.feature.WorldGenCactus` — src/gen_features.c:829 — 10 attempts, `1 + nextInt(nextInt(3) + 1)` heights, BlockCactus.canBlockStay.
- `net.minecraft.world.gen.feature.WorldGenCanopyTree` — src/gen_features.c:1825 — dark oak trees.
- `net.minecraft.world.gen.feature.WorldGenClay` — src/gen_features.c:654 — clay discs under water.
- `net.minecraft.world.gen.feature.WorldGenDeadBush` — src/gen_features.c:711 — sand/hardened clay/dirt soil.
- `net.minecraft.world.gen.feature.WorldGenDesertWells` — src/gen_features.c:1040 — sandstone well.
- `net.minecraft.world.gen.feature.WorldGenDoublePlant` — src/gen_features.c:870 — two-block plants with the upper-half meta 10.
- `net.minecraft.world.gen.feature.WorldGenDungeons` — src/gen_features.c:449 — room scan, mossy floor, up to two chests; the chest now stores LootTable `minecraft:chests/simple_dungeon` with its drawn seed and the spawner stores its mob (skeleton/zombie/zombie/spider) — both were drawn but thrown away before.
- `net.minecraft.world.gen.feature.WorldGenEndGateway` — src/gen_end.c:211 — bedrock frame around the gateway block.
- `net.minecraft.world.gen.feature.WorldGenEndIsland` — src/gen_end.c:160 — shrinking end stone discs.
- `net.minecraft.world.gen.feature.WorldGenEndPodium` — src/dragon_fight.c:83 — placed by the dragon fight manager, as in vanilla (owned by the dragon-fight module).
- `net.minecraft.world.gen.feature.WorldGenFire` — src/gen_hell.c:214 — fire on netherrack.
- `net.minecraft.world.gen.feature.WorldGenFlowers` — src/gen_features.c:681 — 64 attempts on grass/dirt/farmland.
- `net.minecraft.world.gen.feature.WorldGenFossils` — src/gen_structures.c:2588 — its own chunk-seeded Random, template choice, rotation, coal-ore integrity pass.
- `net.minecraft.world.gen.feature.WorldGenGlowStone1` — src/gen_hell.c:224 — glowstone clusters under netherrack.
- `net.minecraft.world.gen.feature.WorldGenGlowStone2` — src/gen_hell.c:224 — identical to GlowStone1 in 1.12.2 (diffed).
- `net.minecraft.world.gen.feature.WorldGenHellLava` — src/gen_hell.c:192 — lava springs and hidden lava with the immediate tick.
- `net.minecraft.world.gen.feature.WorldGenHugeTrees` — src/gen_features.c:1564 — shared height/space/ground checks.
- `net.minecraft.world.gen.feature.WorldGenIcePath` — src/gen_features.c:970 — packed ice discs.
- `net.minecraft.world.gen.feature.WorldGenIceSpike` — src/gen_features.c:993 — spikes and the rare tall ones.
- `net.minecraft.world.gen.feature.WorldGenLakes` — src/gen_features.c:374 — blob mask, liquid/solid checks, grass/mycelium edges, lava stone rim, water ice; reviewed line by line.
- `net.minecraft.world.gen.feature.WorldGenLiquids` — src/gen_features.c:846 — 3-stone/1-air springs followed by World.immediateBlockTick with the populate Random, which in the game runs the World's own block logic under scheduledUpdatesAreImmediate (src/world.c:3947): nested scheduled ticks run at once with World.rand when the area is loaded, washed-away plants drop as items. The emulation at src/gen_features.c:278 only serves tests/test_gen.c, which has no World.
- `net.minecraft.world.gen.feature.WorldGenMegaJungle` — src/gen_features.c:1623 — 2x2 jungle trees with vines.
- `net.minecraft.world.gen.feature.WorldGenMegaPineTree` — src/gen_features.c:1675 — mega pine/spruce and the podzol circles of generateSaplings (src/gen_features.c:1724).
- `net.minecraft.world.gen.feature.WorldGenMelon` — src/gen_features.c:887 — melons on grass.
- `net.minecraft.world.gen.feature.WorldGenMinable` — src/gen_features.c:563 — float/double mixed vein shape and the natural-stone / netherrack / end-stone predicates; reviewed line by line, ore histogram pinned by tests/test_gen.c. The per-axis distance terms (d13, d14, d15 squared) are computed once per blob and axis instead of once per cell; the cell test is vanilla's expression on the same doubles (boxes over 16 per axis, only possible from a mod, take the per-cell loop).
- `net.minecraft.world.gen.feature.WorldGenPumpkin` — src/gen_features.c:805 — random horizontal facing.
- `net.minecraft.world.gen.feature.WorldGenReed` — src/gen_features.c:786 — water/frosted-ice adjacency, height `2 + nextInt(nextInt(3) + 1)`.
- `net.minecraft.world.gen.feature.WorldGenSand` — src/gen_features.c:637 — sand/gravel discs under water.
- `net.minecraft.world.gen.feature.WorldGenSavannaTree` — src/gen_features.c:1742 — acacia with the optional second branch.
- `net.minecraft.world.gen.feature.WorldGenShrub` — src/gen_features.c:1181 — jungle bushes.
- `net.minecraft.world.gen.feature.WorldGenSpikes` — src/gen_end.c:283 — obsidian pillar, air clearing above y 65, cages, crystal, bedrock cap.
- `net.minecraft.world.gen.feature.WorldGenSwamp` — src/gen_features.c:1345 — swamp oaks sunk into water with vines.
- `net.minecraft.world.gen.feature.WorldGenTaiga1` — src/gen_features.c:1250 — pine.
- `net.minecraft.world.gen.feature.WorldGenTaiga2` — src/gen_features.c:1295 — spruce; reviewed line by line.
- `net.minecraft.world.gen.feature.WorldGenTallGrass` — src/gen_features.c:694 — 128 attempts after sinking through air/leaves.
- `net.minecraft.world.gen.feature.WorldGenTrees` — src/gen_features.c:1102 — oak and jungle trees with trunk vines, hanging vines and cocoa; reviewed line by line.
- `net.minecraft.world.gen.feature.WorldGenVines` — src/gen_features.c:917 — including vanilla's attach-to-the-opposite-block quirk of canAttachTo.
- `net.minecraft.world.gen.feature.WorldGenWaterlily` — src/gen_features.c:730 — lily pads on still water or ice.
- `net.minecraft.world.gen.feature.WorldGenerator` — src/gen.c:665 — setBlockAndNotifyAdequately via gw_set with flag 2/3.
- `net.minecraft.world.gen.feature.WorldGeneratorBonusChest` — src/gen_features.c:2515 — sinks through air and leaves, four placement tries, north-facing chest with LootTable `minecraft:chests/spawn_bonus_chest` and its drawn seed, torches on the four sides that have a solid top below; reached from the create-world screen's Bonus Chest option (src/gui_menus.c:2654) through world_create_with (src/world.c:4109).
- `net.minecraft.world.gen.layer.GenLayer` — src/gen_layer.c:778 — the full stack incl. salts, magnify counts, large-biomes/customized sizes, and the two river zoom layers that GenLayerHills never seeds (world seed 0) exactly as in vanilla; LCG seeding and nextInt (src/gen_layer.c:53); biome ids along a line pinned by tests/test_gen.c.
- `net.minecraft.world.gen.layer.GenLayerAddIsland` — src/gen_layer.c:180 — reviewed line by line.
- `net.minecraft.world.gen.layer.GenLayerAddMushroomIsland` — src/gen_layer.c:303 — 1/100 mushroom islands in deep ocean.
- `net.minecraft.world.gen.layer.GenLayerAddSnow` — src/gen_layer.c:229 — climate assignment.
- `net.minecraft.world.gen.layer.GenLayerBiome` — src/gen_layer.c:390 — warm/medium/cold/ice tables, 1.1 table, mesa/jungle/mega-taiga specials, fixed biome.
- `net.minecraft.world.gen.layer.GenLayerBiomeEdge` — src/gen_layer.c:444 — extreme hills edge, mesa/mega-taiga edges, desert/ice-plains and swamp rules.
- `net.minecraft.world.gen.layer.GenLayerDeepOcean` — src/gen_layer.c:320 — deep ocean where all four neighbours are ocean.
- `net.minecraft.world.gen.layer.GenLayerEdge` — src/gen_layer.c:247 — COOL_WARM (src/gen_layer.c:247), HEAT_ICE (src/gen_layer.c:269), SPECIAL (src/gen_layer.c:290).
- `net.minecraft.world.gen.layer.GenLayerFuzzyZoom` — src/gen_layer.c:142 — random of four instead of mode.
- `net.minecraft.world.gen.layer.GenLayerHills` — src/gen_layer.c:506 — mutation on river noise `(n - 2) % 29 == 1`, hills table, 3-of-4 neighbour rule.
- `net.minecraft.world.gen.layer.GenLayerIsland` — src/gen_layer.c:131 — 1/10 land with the forced origin cell.
- `net.minecraft.world.gen.layer.GenLayerRareBiome` — src/gen_layer.c:610 — 1/57 sunflower plains.
- `net.minecraft.world.gen.layer.GenLayerRemoveTooMuchOcean` — src/gen_layer.c:211 — 1/2 land in open ocean.
- `net.minecraft.world.gen.layer.GenLayerRiver` — src/gen_layer.c:571 — river edges of the filtered river noise.
- `net.minecraft.world.gen.layer.GenLayerRiverInit` — src/gen_layer.c:341 — `nextInt(299999) + 2` on land.
- `net.minecraft.world.gen.layer.GenLayerRiverMix` — src/gen_layer.c:682 — frozen rivers, mushroom shores, ocean passthrough.
- `net.minecraft.world.gen.layer.GenLayerShore` — src/gen_layer.c:634 — beaches, stone/cold beaches, jungle edge, mesa desert edge, mushroom shore.
- `net.minecraft.world.gen.layer.GenLayerSmooth` — src/gen_layer.c:587 — smoothing with the random tie break.
- `net.minecraft.world.gen.layer.GenLayerVoronoiZoom` — src/gen_layer.c:699 — jittered 4x zoom.
- `net.minecraft.world.gen.layer.GenLayerZoom` — src/gen_layer.c:142 — selectModeOrRandom zoom and magnify.
- `net.minecraft.world.gen.layer.IntCache` — src/gen_layer.c:85 — arena allocator; every layer writes all cells it reads, so reuse is invisible.
- `net.minecraft.world.gen.structure.ComponentScatteredFeaturePieces` — src/gen_structures.c:5174 — desert pyramid (src/gen_structures.c:5220), jungle temple with traps (src/gen_structures.c:5410), witch hut (src/gen_structures.c:5567), igloo with basement (src/gen_structures.c:5622); chests now carry desert_pyramid / jungle_temple / igloo_chest loot tables, the dispensers jungle_temple_dispenser, the witch hut spawns its persistent witch and the igloo basement its template villager and zombie villager (all were missing).
- `net.minecraft.world.gen.structure.MapGenEndCity` — src/gen_structures.c:5824 — 20/11 spacing with salt 10387313, island and y >= 60 checks.
- `net.minecraft.world.gen.structure.MapGenMineshaft` — src/gen_structures.c:2388 — chance 0.004 and the `nextInt(80) < max(|x|,|z|)` distance rule; its /locate reproduces vanilla's differently seeded (and therefore often wrong) search.
- `net.minecraft.world.gen.structure.MapGenNetherBridge` — src/gen_structures.c:2774 — 16x16 region seeding `x ^ z << 4`.
- `net.minecraft.world.gen.structure.MapGenScatteredFeature` — src/gen_structures.c:1668 — 32/8 grid with salt 14357617 and the seven allowed biomes.
- `net.minecraft.world.gen.structure.MapGenStronghold` — src/gen_structures.c:1585 — ring placement (count/spread/distance, biome search per stronghold) and nearest-position search; first-ring distance checked against the 88..168 chunk window in tests/test_gen.c.
- `net.minecraft.world.gen.structure.MapGenStructure` — src/gen_structures.c:1763 — isInsideStructure (false while the generator has no world), isPositionInStructure (start box only, after initializeStructureData) and getStructureAt (start box and a component box) as separate tests; recursiveGenerate with its extra `nextInt()`, starts kept in an emulated fastutil Long2ObjectOpenHashMap so generateStructure (src/gen_structures.c:1759) visits intersecting starts in vanilla order on the shared populate Random, findNearestStructurePosBySpacing (src/gen_structures.c:2024).
- `net.minecraft.world.gen.structure.MapGenStructureData` — src/gen_structures_io.inc:646 — starts saved to `data/<Name>.dat` on every world save and read back lazily (initializeStructureData), so per-piece state (villagers spawned, chests and spawners placed, the witch, monument processed chunks) survives a restart; the Features keys in java.util.HashMap order, including the red-black tree bins Java 8 makes of 9 or more keys in one bin of a table of 64 or more (nbt.c java_hashmap_order_keys, checked against a real HashMap over 9000 key sets built to collide: all identical); files compared with vanilla's byte for byte (`sh tests/oracle/run.sh starts`) and round-tripped by tests/test_gen.c.
- `net.minecraft.world.gen.structure.MapGenStructureIO` — src/gen_structures_io.inc:323 — the piece and start id registry for every vanilla structure, readStructureBaseNBT / writeStructureToNBT with each piece's own fields; an unknown piece id is skipped with vanilla's log line (vanilla keeps a null component that later throws).
- `net.minecraft.world.gen.structure.MapGenVillage` — src/gen_structures.c:4276 — 32/8 grid, salt 10387312, plains/desert/savanna/taiga, size parameter, the more-than-two-components validity test.
- `net.minecraft.world.gen.structure.StructureBoundingBox` — src/gen_structures.c:233 — intersection/inside/expand/offset and getComponentToAddBoundingBox (src/gen_structures.c:259).
- `net.minecraft.world.gen.structure.StructureComponent` — src/gen_structures.c:343 — coordinate transforms, fills, random fills, generateChest (src/gen_structures.c:530), createDispenser, generateDoor, clear-up / replace-down helpers.
- `net.minecraft.world.gen.structure.StructureComponentTemplate` — src/gen_structures.c:5931 — template placement then data markers.
- `net.minecraft.world.gen.structure.StructureEndCityPieces` — src/gen_structures.c:5824 — the recursive tower/bridge/fat-tower/ship generator; chests get end_city_treasure, Sentry markers now spawn shulkers attached at the marker and the Elytra marker the item frame holding elytra (src/gen_structures.c:5852; were missing). The sentry is spawned through NBT where vanilla writes `new EntityShulker(world)`, so `Color` is set explicitly to 10: vanilla never reads that entity from NBT and `COLOR` keeps the value `entityInit` registered, `DEFAULT_COLOR = EnumDyeColor.PURPLE`, whereas `readEntityFromNBT` would read a missing `Color` as 0 and make every End City shulker white.
- `net.minecraft.world.gen.structure.StructureMineshaftPieces` — src/gen_structures.c:2441 — rooms, corridors with rails, cobwebs and cave spider spawners (now storing their mob), crossings, stairs; chest minecarts are now spawned with the abandoned_mineshaft loot table and seed (were drawn but never created).
- `net.minecraft.world.gen.structure.StructureMineshaftStart` — src/gen_structures.c:2388 — mesa mineshafts use dark oak.
- `net.minecraft.world.gen.structure.StructureNetherBridgePieces` — src/gen_structures.c:2639 — all bridge and corridor pieces with their weights; nether_bridge chests and blaze spawners now carry their data.
- `net.minecraft.world.gen.structure.StructureOceanMonument` — src/gen_structures.c:6226 — 32/5 spacing with averaged offsets, deep ocean at radius 16 and water at 29, the processed-chunk set.
- `net.minecraft.world.gen.structure.StructureOceanMonumentPieces` — src/gen_structures.c:6152 — room graph (src/gen_structures.c:6015), wings, penthouse, all room fitters; the three elder guardians are now spawned (src/gen_structures.c:6573; were missing); checked in tests/test_gen.c (exactly 3) and by screenshot.
- `net.minecraft.world.gen.structure.StructureStart` — src/gen_structures.c:1508 — generateStructure over intersecting components, markAvailableHeight, setRandomHeight.
- `net.minecraft.world.gen.structure.StructureStrongholdPieces` — src/gen_structures.c:3630 — piece weights with the shared instancesSpawned, portal room with 12 frames that each hold an eye with chance 1/10 (all 12 pre-light the portal) and the silverfish spawner, libraries, crossings; library/crossing/corridor loot tables and the spawner's mob are now written.
- `net.minecraft.world.gen.structure.StructureVillagePieces` — src/gen_structures.c:4276 — weighted piece list, roads, biome-specific blocks, zombie villages; villagers are now spawned by every house with vanilla's chooseProfession overrides (blacksmith 3, library 1, church 2, butcher first in the hall) and the world-Random profession draw (src/gen_structures.c:4457; were missing), blacksmith chest carries village_blacksmith.
- `net.minecraft.world.gen.structure.WoodlandMansion` — src/gen_structures.c:7977 — 80/20 spacing, salt 10387319, roofed forest at radius 32.
- `net.minecraft.world.gen.structure.WoodlandMansionPieces` — src/gen_structures.c:7471 — grid, room layout, template placement with HashMap-ordered data markers; woodland_mansion chests, and the Mage/Warrior markers now spawn persistent evokers and vindicators (were missing).
- `net.minecraft.world.gen.structure.template.BlockRotationProcessor` — src/gen_structures.c:921 — integrity with the position- or seed-derived Random.
- `net.minecraft.world.gen.structure.template.ITemplateProcessor` — src/gen_structures.c:1059 — interface, folded into template_place.
- `net.minecraft.world.gen.structure.template.PlacementSettings` — src/gen_structures.c:877 — mirror, rotation, replaced block, box, integrity, seed/random, ignoreEntities.
- `net.minecraft.world.gen.structure.template.Template` — src/gen_structures.c:1059 — block placement with rotation/mirror, stored tile entity data (with the skull rotation of TileEntitySkull.mirror/rotate), getDataBlocks in HashMap iteration order. addEntitiesToWorld (src/gen_structures.c:999): transformed Pos, a fresh UUID.randomUUID() per entity, created without passengers (EntityList.createEntityFromNBT; unknown ids skipped), then setLocationAndAngles with getMirroredYaw + (rotationYaw - getRotatedYaw) on the yaw readFromNBT left (Rotation % 360), and EntityHanging's overrides for item frames and paintings: the facing turned by mirror.toRotation(facing) and the rotation, +90 / +270 for the quarter turns, hanging position from the transformed Pos; a leash knot (no facing) stops the entity pass as vanilla's NullPointerException does. Pinned by tests/test_gen.c.
- `net.minecraft.world.gen.structure.template.TemplateManager` — src/gen_structures.c:1437 — one cache per save, shared by every dimension, the world generator and the structure blocks, keyed by the resource path: get(server) reads `<world>/structures/<path>.nbt` first (a file that exists but cannot be read is a failure, no jar fallback) and the jar's `assets/<namespace>/structures/<path>.nbt` otherwise, each through DataVersion 500 + the STRUCTURE fixer; getTemplate caches an empty Template on failure; fossils and igloos ask with the world's server (so a save can replace them), end cities and mansions with a null one (cache or jar); a structure block's save replaces the cached template the generator uses from then on, and remove drops it. A template's registry numbers (its tile entities' and entities' items, enchantments, effects) are the save's on disk and the game's in memory: read through the world's id maps and written back through them (src/world.c `world_regids_template_translate`), as under FML every number is the save's; a Forge mod's TemplateManager does the same (java/full/slopcraft/forge/SCTemplateManager.java). Pinned by tests/test_gen.c.
- `net.minecraft.world.storage.WorldInfo` (generatorName, generatorVersion) — src/world.c:67 — WorldType.byName ignores case and falls back to default for an unknown name, the versioned default type with generatorVersion 0 or none becomes default_1_1 (the 1.1 biome set), generatorOptions is read only alongside a name; written back with WorldType.getVersion (1 for default, 0 otherwise).

## Simplified

## Missing

## Checked against real vanilla 1.12.2 output
The worlds in the user's own `saves/` (the game directory the vanilla client played in) were generated by the real vanilla 1.12.2 client, so their region files *are*
vanilla's generator output. `tests/oracle/genverify.c` (build command and options in its header) reads a save directory,
takes the seed, generator name, generator options and MapFeatures flag out of `level.dat`, regenerates every saved
chunk with SlopCraft's generator and compares blocks, biomes, heightmaps and tile entities. It is re-runnable:

    cc -std=c99 -O2 -Isrc -o build/genverify tests/oracle/genverify.c src/gen*.c src/mathx.c src/util.c \
      src/json.c src/nbt.c src/compress.c src/zip.c src/datafix.c src/cpu.c -lz -lm
    ./build/genverify "$SAVES/New Worldtetett" --mode full --tile 32    # SAVES: that saves/ folder

(On Windows: the bundled clang, `-o build/genverify.exe`, and `-Itools/deps/include -Ltools/deps/lib` before `-lz`
and `-lws2_32` after it; the header has both lines.)

### What the tool refuses to count
A saved chunk is only an oracle when nothing but the generator wrote it, so genverify skips:
- chunks whose region-file zlib header is not vanilla's `78 9C` (something other than the vanilla client re-saved
  them; the same signature tests/test_deflate.c uses). All 2464 chunks of `New Worldtesta` and 1029 of the 1043 in
  `New Worldt2` are in this state.
- chunks with `TerrainPopulated = 0`, and any chunk whose 5x5 neighbourhood is not fully populated: populate writes
  from `(cx*16+8, cz*16+8)` outwards, so a chunk beside an unpopulated one is missing decoration that our
  regeneration does produce.
- chunks with a biome cell still at `-1`, which means vanilla never ran `generateChunk` on them (an empty chunk the
  server created because something wrote a block into ungenerated space).
And it normalises two things a world tick, not the generator, decides: the `CHECK_DECAY` bit of leaf metadata
(every `WorldGen*Tree` places leaves with it clear, `breakBlock` sets it and the first `BlockLeaves.updateTick`
clears it again) and flowing-vs-still fluid state. It also applies `BlockFalling.checkFallable` to its own output
before comparing, because vanilla's scheduled block ticks always settle sand and gravel before the chunk is saved.

### Results (all dimensions, `--mode full --tile 32`)
| world | seed | dim | chunks compared | biome cells | bedrock | chunks identical | blocks differing |
|---|---|---|---|---|---|---|---|
| New Worldtetett | 7490535728224015589 | overworld | 5315 | 1360640 / 0 bad | 0 / 4082398 bad | 1779 (33.5%) | 0.212% |
| New Worldtetett | 7490535728224015589 | nether | 523 | 133888 / 0 bad | 0 / 802901 bad | 178 (34.0%) | 0.444% |
| New Worldtetett | 7490535728224015589 | end | 1712 | 438272 / 0 bad | 63 / 73 (the exit portal) | 1525 (89.1%) | 0.018% |
| New Worldtest- | -629113658467158560 | overworld | 1576 | 403456 / 0 bad | 9 / 1210379 bad | 276 (17.5%) | 0.662% |
| New Worlddsadsa | 444526517861560597 | overworld | 25 | 6400 / 0 bad | 0 / 19231 bad | 2 (8.0%) | 0.651% |
| New Worldt2 (flat) | -6973213801566863191 | overworld | 14 | 3584 / 0 bad | 0 / 3584 bad | 13 (92.9%) | 0.002% |

With `--any-writer` (counting the chunks SlopCraft re-saved, whose content it read back from vanilla's files but
did not prove it preserved) New Worldtesta adds 1574 chunks at 39.1% identical, 0.216% of blocks differing and
0 / 1208037 bedrock wrong, and New Worldt2 grows to 168 chunks at 99.4% identical with the same 21 differing
blocks. Both agree with the worlds vanilla wrote last, which is the expected result if the round trip is faithful.

The biome-only pass is cheap enough to run over every chunk of every world, including the ones genverify will not
compare block for block: **2 469 120 biome cells over 9645 chunks in New Worldtetett, 998 400 over 3903 in New
Worldtest-, 630 784 over 2464 in New Worldtesta, 267 008 over 1043 in New Worldt2 and 22 784 over 110 in New
Worlddsadsa all match vanilla exactly** — the whole layer stack, the zoom and edge rules, the biome cache and
`BiomeProvider.getBiomes`, at every coordinate those five worlds cover. Bedrock, which pins the chunk-seeded
terrain Random and the surface builder, matches at 6.1 million candidate cells with 12 exceptions (3 in New
Worldtetett's overworld, 9 in one chunk of New Worldtest- whose bedrock layer a dungeon's
`WorldGenDungeons.setBlockToAir` carved into) plus the End's exit portal, which `DragonFightManager`, not the
chunk generator, places (the End has no other bedrock, hence 63 of its 73 candidate cells).
Solid-versus-air disagreement anywhere in the terrain — the number no fluid tick and no falling block can
explain — is 0.0023% in New Worldtetett's overworld and 0.0094% in its nether.

### What the residual difference is
No generator bug was found this way (the headless comparison in the next section found some). Each class of
remaining difference was traced:
- **World simulation, not generation.** Water and lava springs spread over hundreds of blocks after the chunk is
  generated (`WorldGenLiquids` places one source block), lava meeting water becomes obsidian or cobblestone, sand
  and gravel fall, grass spreads onto dirt and dies under trees, farmland takes on moisture, nether fire burns out
  (the census for the nether shows vanilla with 2 fire blocks where our generator output has 776). genverify
  normalises the cheap cases and reports the rest; none of it is the generator's output.
- **`WorldGenBigTree.heightLimit` is JVM-global state in vanilla.** `Biome.BIG_TREE_FEATURE` is one
  `protected static final` instance, `generate` only draws `5 + rand.nextInt(12)` when `heightLimit == 0`, and
  nothing ever resets it, so every big oak in a session inherits the height of the first one. src/gen_features.c
  reproduces the mechanism exactly (`BT.height_limit`), but the value depends on the session's history, not on the
  seed. Forcing it to 16 for New Worldtesta and to a smaller value for New Worldtetett makes the oak-leaf and
  horizontal-branch-log counts line up with vanilla in each; the sign of the difference flips between worlds,
  which is what a session-global field predicts and a generator bug could not.
- **`ChunkGeneratorHell.populate` never reseeds its Random.** Unlike the overworld it has no
  `this.rand.setSeed(...)`; the populate draws continue from wherever `generateChunk` left the shared Random. Nether
  decoration is therefore a function of the order chunks were generated in, and the magma and quartz blobs come out
  displaced (about 39 000 and 27 000 blocks in each direction, symmetrically). src/gen_hell.c matches vanilla here;
  the position simply cannot be reproduced from a save.
- **Cross-chunk populate order.** A blob or tree from chunk A's populate and one from chunk B's can overlap; which
  wins depends on which chunk was populated first, which is the player's walking order in vanilla. Running
  genverify with `--tile 4` / `--tile 16` / `--tile 32` moves the whole-chunk-identical count by about 4%.

## Checked against vanilla's own code, run headless
`tests/oracle` (usage in `tests/oracle/run.sh`) runs Mojang's unpatched 1.12.2 client jar, remapped to MCP names,
with a real `WorldServer`, `ChunkProviderServer` and `MapStorage` and no window, and compares what it generates with
what the engine generates from the same seed, settings and chunk order: `generateChunk` stage by stage (noise field,
surface, caves, ravines, the Nether's caves), the structure data files (`MapGenStructureData`, every start of every
structure type), and whole populated areas loaded through `provideChunk` in the same order as the engine's
`world_get_chunk`, with the spawn search first on both sides. Unlike the saves above, nothing but the generator has
touched either side, so every difference is a bug. Results after the fixes below:
- `generateChunk`: 289 chunks each (the 15x15 around the origin and four 4x4 patches out to x = 1874990) for seeds
  12345, 0, -1, 1234567890123 and -4172144997902289642 (default), 42 (amplified), 777 (largeBiomes), three customized
  presets, 12345, -4172144997902289642 and 5 in the Nether and 12345 and 99 in the End: identical. Ravines carve 49
  of seed 12345's chunks.
- Structure starts: every start within about 10 000 blocks of the origin for two seeds (6682 mineshafts, 323
  villages, 233 temples, 111 monuments and 27 strongholds for seed 12345), amplified, 215 Nether fortresses, 611 End
  cities, and the woodland mansions of three seeds: data files identical byte for byte.
- Population: 1844 interior chunks over six seeds, all three dimensions and three world types, including a village,
  desert temple and ocean monument cluster, a woodland mansion, a stronghold, a witch hut, Nether fortresses and End
  cities: identical block for block, leaf `CHECK_DECAY` and fluid flow state included.
- `SC_GEN_WORKERS` 0 and 3, with the PlayerChunkMap's prefetch, give identical worlds.
- The debug world (`sh tests/oracle/run.sh debug`): vanilla's own ChunkGeneratorDebug.ALL_VALID_STATES (5485 states,
  grid width 75) laid out cell by cell against the engine's debug chunks -1..10 x -1..10, floor included: 36864 cells,
  0 differ. (Vanilla's records cannot be used for this world: its Chunk.getBlockState recomputes a debug world's
  state from the coordinates it is given, which the oracle passes chunk-local.)
- `Oracle find SEED DIM TYPE NAME X Z [OPTIONS [FEATURES]]` (what /locate asks, or the exception it hits), seed
  1234567890123: a customized world with useVillages, useStrongholds and useMansions false still locates the village
  at -776, 824 and the mansion at -1032, 632, and its stronghold search throws a NullPointerException on
  MapGenStronghold.world; with map features off the overworld and a flat world naming villages answer null and the
  Nether's fortress search throws. The engine gives the same answers (tests/test_gen.c `test_sweep_worldgen`).

Bugs it found, all fixed and pinned by `test_vanilla_fixtures` in tests/test_gen.c with values taken from the oracle:
`ChunkPrimer.findGroundBlockIdx` reads the column one z along and one block down in vanilla (End cities and mansions
stood a block low, and some End cities were dropped below y 60); `Template.getZeroPositionWithTransform` takes 1 off
both sizes whatever the mirror (rotated fossils and mansion rooms were a block off); `WorldGenBigTree`'s first
foliage node is `basePos.up(heightLimit - leafDistanceLimit)`, not the trunk top; `BlockAnvil` turns but does not
mirror; `BlockMushroom.canBlockStay` asks `World.getLight(pos)`, under which the Nether's roof is dark; a placed
template's second pass notifies the neighbours of every block (a mansion room's mushrooms come off there); and the
population's springs (`World.immediateBlockTick`) now run on the World's own block logic under
`scheduledUpdatesAreImmediate`, as vanilla's do, instead of an emulation beside it. The Forge layer's carvers were
run the same way (`InitMapGenEvent` through the terraintest mod): they carve what the engine's do, apart from
Forge's own patch to `MapGenCaves`/`MapGenRavine`, now that the chunks of a world's spawn search see the world being
created (world.h `g_world_creating`; before, the mods' `World` answered seed 0 there and such a chunk was left
uncarved).

## Not covered by the user's saves
- **Superflat with a non-default preset**, `largeBiomes`, `amplified`, `customized`, `default_1_1` and the debug
  world: none of the saves uses them, so the only superflat evidence is the default preset in New Worldt2.
- **Structures that do not appear in the compared chunks**: no woodland mansion, ocean monument, stronghold,
  igloo, desert well, desert or jungle temple or end city fell inside a chunk genverify could use, so their piece
  layout and loot are still only checked against the Java source and by tests/test_gen.c's own pins. Nether
  fortresses and mineshafts and villages do appear.
- **The Nether's decoration**, for the reason above: only its terrain, surface and bedrock are verifiable.
- **Leaf `CHECK_DECAY`, fluid flow state, farmland moisture, block-falling positions and grass spread** are
  decided after generation and were deliberately excluded.
- **`New Worldtest`**: its `level.dat` is not NBT any more and `level.dat_old` holds a player entity, so the seed
  is unknown and its 4204 vanilla-written chunks cannot be used at all.
- **`halloween - SolidState backup`** has a `level.dat_mcr`, i.e. it predates the Anvil format, so most of it was
  generated by a Minecraft older than 1.7 with a different layer stack: 43939 of its 131134 overworld chunks match
  our biomes (those are the parts explored in 1.12.2) and the rest do not, which is expected and not a parity
  result. Its nether and end (640655 and 48236 chunks) match on biomes trivially, since those dimensions have one.
- Generating fresh, untouched vanilla worlds would close the first three gaps. `tools/vanilla-ref` is the harness
  for that and is blocked on missing Windows LWJGL natives.

## Verified by
tests/test_gen.c (build command in its header; links only the generator plus a fake in-memory world and reads
templates from the client jar as data): java.util.Random reference values; biome table and colours; biome ids at 81
points and along the z = 0 line (pinned); chunk determinism by hash; surface heights at six named coordinates
(pinned, including a mesa and a mesa plateau); population determinism across two regenerations; the spawn search;
ore histogram and hash of a populated chunk (pinned); `/locate` results for village, temple, monument, mansion,
stronghold and mineshaft (pinned) with vanilla-derived invariants (grid-cell offsets < 24 chunks, monument in deep
ocean, first stronghold ring 88..168 chunks); a mesa chunk whose tops must be clay or sand; each structure type
populated around its location with checks on loot-table tile entities, villagers, the witch, exactly three elder
guardians, illagers, rails/cobwebs and the 12 portal frames; ten End spikes with ten ender crystals; Nether blocks;
every world type and dimension. Scripted runs from build/ with seed 1234567890123
(`--new-world wgaudit1 1234567890123 --script tests/scripts/worldgen1.txt` / `worldgen2.txt`, spectator fly-overs) produced
screenshots of a village (houses, farms, well, villagers), a swamp hut with its witch, mesa bands and bryce
spires, a mesa plateau, an ocean monument and a woodland mansion. `make` compiles every src/gen_*.c without
warnings.

`test_sweep_worldgen` in tests/test_gen.c pins the parity sweep's fixes: generator options through the strict reader
(15 malformed strings that must give the defaults, 13 integer conversions, wrong-kind values stopping or not
stopping the reading, keyword case, duplicate keys, escapes), getNearestStructurePos per generator kind (the values
the oracle gave above), getPossibleCreatures off for worlds without map features, template entities (an item frame
rotated clockwise faces east from its new block with yaw -90; a villager with Rotation 450 mirrored left-right and
turned 180 gets yaw -270; every placement draws a fresh version-4 UUID), and the save's TemplateManager (the
world's `structures/` folder first, path-keyed cache, put/remove, another save rebinding the cache). Headless runs
(build/gd_worldgen, seed 1234567890123): a structure block saving a 3x3x3 box with an item frame and another loading
it rotated clockwise put the copy's frame on the east face of the rotated plank (marked with gold blocks by
`/execute @e[type=item_frame]`); the same world with its level.dat switched to customized with
`{"useVillages":false,"useStrongholds":false,"useMansions":false}` answered `/locate Village` -776 824,
`/locate Mansion` -1032 632 and `/locate Stronghold` with "An unknown error occurred while attempting to perform this
command", and with `"seaLevel":"70"` added before them located the stronghold, since the reading stops at seaLevel.

tests/test_gen.c also carries a `VANILLA[]` table of 20 chunks read straight out of the region files vanilla
1.12.2 wrote (three seeds, all three dimensions; produced with `genverify --emit-oracle`). For each it pins the
hash of the chunk's `Biomes` array and of the bedrock mask at y 0..4 — the two things a saved chunk records that
nothing after generation can change — plus one hash over the whole unpopulated terrain of those 20 chunks. A
change to the layer stack, the chunk seeding of the terrain Random, the noise field, the surface builder, the
carvers or the structure pieces written into the primer moves one of them; re-pinning is only correct after
`genverify` still reports the numbers above against those saves.

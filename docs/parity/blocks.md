# Blocks and tile entities parity

## Coverage
Every class under `net.minecraft.block` (177 files, plus the `material`, `properties`, `state` and `state.pattern`
subpackages) and `net.minecraft.tileentity` (31 files) in the decompiled 1.12.2 client (`tools/src-mcp`) is listed
below exactly once. The list was enumerated with `ls` over those directories. Each block class was matched to our
`BlockClass` table through its `java_name` field, the four crop classes through `CROPS_CLASS` in
`src/blocks_plants.c`, and our merged slab and banner tables (`BlockSlabStone`, `BlockSlabStoneNew`, `BlockSlabWood`,
`BlockSlabPurpur`, `BlockBannerStanding`, `BlockBannerHanging`) back to the vanilla slab and banner hierarchies.
Method coverage was checked mechanically: a helper dumped which of the 53 `BlockClass` slots each of our classes
overrides, and a script collected every `@Override` on each vanilla class's inheritance chain up to `Block`. Every
vanilla override with no counterpart was then either ported, explained (for example `BlockContainer.breakBlock` maps
to the tile removal in `tileentity.c`), or listed under Simplified. Behaviour without a `BlockClass` slot
(`dropBlockAsItemWithChance`, `harvestBlock`, `getSilkTouchDrop`, `getPushReaction`, `getMapColor`) is dispatched
from `block_drop_as_item_with_chance` (`src/blocks_terrain.c:135`, also used by explosions), `player.c` (silk touch and shears, owned by the player
domain), the push-reaction table (`src/blocks_redstone.c`) and `maps.c` (map colours, owned by the maps domain).
Tile entities keep their data as the NBT compounds of `Chunk.tile_entities_nbt` (`src/tileentity.c`), so any field
we do not interpret still round-trips through a save untouched. Transient Java fields (lid angles, `numPlayersUsing`,
piston progress, shulker animation) live in a position-keyed runtime cache in `src/tile_tick.c`.
"Exact" entries say how they were checked. "test" means a headless test (`tests/test_blocks.c`,
`tests/test_tiles.c`, `tests/test_dispense.c`, `tests/test_physics.c`). "reviewed" means a line-by-line comparison
with the decompiled Java. "coverage" means every Java override has a port, and the ports were spot-read.

## Exact
- `net.minecraft.block.Block` — src/block.c:369 — base defaults (`BLOCK_BASE`), registration, `fullBlock` and `lightOpacity` latching, state and meta tables and `Block.spawnAsEntity` incl. the `doTileDrops` rule; test (meta round-trip for all 4064 metas, `fullBlock` invariant, doTileDrops).
- `net.minecraft.block.BlockAir` — src/blocks_terrain.c:221 — invisible, replaceable, no collision, drops nothing; reviewed.
- `net.minecraft.block.BlockAnvil` — src/blocks_shapes.c:1000 — falling, damage states, repair GUI, landing sound (event 1031) and break sound (event 1029) through the falling-block callbacks, which `entity.c` calls; reviewed.
- `net.minecraft.block.BlockBanner` — src/blocks_containers.c:1209 — standing and wall banners. Drops, explosions and `harvestBlock` give `TileEntityBanner.getItem` (base colour, patterns and custom name; the player harvest skips the statistic and exhaustion, src/player.c:963), and middle-click pick adds getItem's patterns and name through the `pick_tag` hook (src/player.c:1349); test (test_blocks).
- `net.minecraft.block.BlockBarrier` — src/blocks_terrain.c:867 — invisible, full collision, AO light 1.0, never drops; reviewed.
- `net.minecraft.block.BlockBasePressurePlate` — src/blocks_redstone.c:1176 — shared plate logic (20 and 10-tick rates, click sounds, neighbour updates, 1/16 vs 1/32 box when pressed); reviewed.
- `net.minecraft.block.BlockBeacon` — src/blocks_containers.c:817 — the item's display name becomes the tile's custom name while it is loaded (a named beacon broken by a player drops renamed through `BlockContainer.harvestBlock`), and `TileEntityBeacon.writeToNBT` writes no `CustomName`, so it is gone after a reload (src/tileentity.c:579); test (test_blocks).
- `net.minecraft.block.BlockBed` — src/blocks_containers.c:1044 — occupancy, sleeping, nether and end explosion, head-only drop coloured from `TileEntityBed` (also when the head is mined directly); test (colour of a mined head).
- `net.minecraft.block.BlockBeetroot` — src/blocks_plants.c:596 — age 0-3, growth skipped on 1 tick in 3, bonemeal adds getInt(2,5)/3 ages, seed and beetroot drops with the crop seed rolls; test (drop path), reviewed.
- `net.minecraft.block.BlockBone` — src/blocks_terrain.c:558 — rotated pillar; reviewed.
- `net.minecraft.block.BlockBookshelf` — src/blocks_terrain.c:820 — drops 3 books; reviewed.
- `net.minecraft.block.BlockBreakable` — src/blocks_terrain.c:705 — side culling incl. the glass and stained-glass same-state rule; reviewed.
- `net.minecraft.block.BlockBrewingStand` — src/blocks_containers.c:620 — bottle properties, lock and loot-checked GUI, contents dropped on break, comparator output; coverage + test_tiles.
- `net.minecraft.block.BlockBush` — src/blocks_plants.c:268 — `canSustainBush` and `canBlockStay` per subclass and pop-off with drops; reviewed.
- `net.minecraft.block.BlockButton` — src/blocks_redstone.c:947 — placement rules, 20 or 30-tick press, arrow detection for wooden buttons, strong power into the attached block; test (arrow), reviewed.
- `net.minecraft.block.BlockButtonStone` — src/blocks_redstone.c:1087 — stone click sounds, 20-tick press; reviewed.
- `net.minecraft.block.BlockButtonWood` — src/blocks_redstone.c:1088 — wood click sounds, 30-tick press, arrows keep it pressed; test.
- `net.minecraft.block.BlockCactus` — src/blocks_plants.c:741 — collision, damage, growth, and the `getSelectedBoundingBox` outline (CACTUS_AABB, drawn through the `selected_box` hook by render_world.c) while the ray trace keeps the full cube; test (test_blocks).
- `net.minecraft.block.BlockCake` — src/blocks_shapes.c:1028 — bites, eating when hungry, comparator output and `stat.cakeSlicesEaten`; reviewed.
- `net.minecraft.block.BlockCarpet` — src/blocks_shapes.c:825 — 1/16 slab, needs a non-air block below; reviewed.
- `net.minecraft.block.BlockCarrot` — src/blocks_plants.c:594 — carrot crop and seed; test (drop mean 2.71).
- `net.minecraft.block.BlockCauldron` — src/blocks_containers.c:700 — levels, buckets, bottles, banners, armour washing, extinguishing and `fillWithRain` match, with the `cauldronFilled`, `cauldronUsed`, `armorCleaned` and `bannerCleaned` statistics counted where vanilla counts them (bottles only in survival); test (cauldrons fill in a plains chunk, not in a desert).
- `net.minecraft.block.BlockChorusFlower` — src/blocks_plants.c:1464 — growth and branching incl. the consumed `nextInt(1)`, drops itself; reviewed.
- `net.minecraft.block.BlockChorusPlant` — src/blocks_plants.c:1368 — connections, collision, chorus fruit drops; reviewed.
- `net.minecraft.block.BlockClay` — src/blocks_terrain.c:834 — 4 clay balls; reviewed.
- `net.minecraft.block.BlockCocoa` — src/blocks_plants.c:1203 — growth on jungle logs, 1 or 3 brown dye when mined; test.
- `net.minecraft.block.BlockColored` — src/blocks_terrain.c:300 — wool and concrete colour variants; test (meta round-trip).
- `net.minecraft.block.BlockCompressedPowered` — src/blocks_terrain.c:864 — redstone block: weak power 15 on every side, no strong power; reviewed.
- `net.minecraft.block.BlockConcretePowder` — src/blocks_terrain.c:421 — hardens next to water on add and neighbour change and when it lands in water, falls like sand; reviewed.
- `net.minecraft.block.BlockContainer` — src/blocks_containers.c:137 — `eventReceived` to `TileEntity.receiveClientEvent`, cactus-neighbour check, tile removed with the block, and `harvestBlock` for a custom-named chest, furnace, dispenser, dropper, hopper, brewing stand, beacon or enchanting table: statistic, exhaustion and a renamed `getItemDropped` stack instead of the normal drops (src/player.c:963); test (test_blocks).
- `net.minecraft.block.BlockCrops` — src/blocks_plants.c:593 — growth chance from farmland, moisture and neighbour rows, bonemeal, the mined-crop seed rolls, and the stay check with `World.getLight(pos)` (stored light without the night-time subtraction, src/blocks_plants.c:226); test (wheat 1 wheat + mean 1.71 seeds).
- `net.minecraft.block.BlockDaylightDetector` — src/blocks_redstone.c:1803 — sky light times cos(celestial angle) with float `Math.round`, inversion toggle, 20-tick update; reviewed + test_tiles.
- `net.minecraft.block.BlockDeadBush` — src/blocks_plants.c:425 — soil rules, 0-2 sticks, shears drop; reviewed.
- `net.minecraft.block.BlockDirectional` — src/block.c:88 — `PROP_FACING` (six directions); test (state strings).
- `net.minecraft.block.BlockDirt` — src/blocks_terrain.c:253 — dirt, coarse dirt and podzol, podzol snowy actual state, podzol drops dirt; reviewed.
- `net.minecraft.block.BlockDoor` — src/blocks_shapes.c:649 — two-half state, hinge, powered and open propagation, iron doors redstone-only, creative harvest, `isTopSolid` floor rule; reviewed.
- `net.minecraft.block.BlockDoublePlant` — src/blocks_plants.c:1300 — two halves, variant from lower half, shearing either half of grass or fern gives 2 tall grass; test (upper half + shears).
- `net.minecraft.block.BlockDoubleStoneSlab` — src/blocks_shapes.c:266 — seamless bit, drops 2 half slabs; test (meta round-trip).
- `net.minecraft.block.BlockDoubleStoneSlabNew` — src/blocks_shapes.c:267 — red sandstone double slab; test.
- `net.minecraft.block.BlockDoubleWoodSlab` — src/blocks_shapes.c:268 — wooden double slab; test.
- `net.minecraft.block.BlockDynamicLiquid` — src/blocks_liquids.c:468 — flow, slope finding, infinite sources, lava tick rates per dimension (shared `liquid_tick_rate`), lava and water mixing; coverage + test_physics.
- `net.minecraft.block.BlockEmptyDrops` — src/blocks_terrain.c:305 — bedrock-style block with no drops; reviewed.
- `net.minecraft.block.BlockEnchantmentTable` — src/blocks_containers.c:571 — GUI, bookshelf particles, keeps an item name as CustomName; coverage.
- `net.minecraft.block.BlockEndGateway` — src/blocks_liquids.c:965 — invisible, no collision, portal particles (one per visible face); the beam is drawn by the tile entity renderer; coverage.
- `net.minecraft.block.BlockEndPortalFrame` — src/blocks_liquids.c:1007 — eye property, boxes, comparator 15, placement facing the placer; an inserted eye updates comparators and the ring is matched by the vanilla `portalShape` BlockPattern (src/block_patterns.c:112, all twelve frames facing the centre, any orientation in `BlockPos.getAllInBox` order from the clicked frame, fill at `getFrontTopLeft() - (3, 0, 3)`), so a stronghold ring lights and an outward-facing ring does not; test (inward ring lights, outward ring does not) + scripted run (12 frames placed with /setblock metas 4/6/7/5, the last eye inserted by right click, /testforblock found end_portal at the centre and corners, the player fell through to the End).
- `net.minecraft.block.BlockEndRod` — src/blocks_shapes.c:933 — facing placement flip onto another rod, particles, normal push reaction; coverage.
- `net.minecraft.block.BlockEnderChest` — src/blocks_containers.c:359 — obsidian drop (8), silk touch, particles, GUI, lid and sounds through `tile_container_use`; coverage.
- `net.minecraft.block.BlockEventData` — src/world.c:1447 — `WorldServer.addBlockEvent` queues events (an equal one already queued is dropped) and `sendQueuedBlockEvents` (src/world.c:1469) runs them at the end of the world tick after the random ticks (game.c), double-buffered so events raised meanwhile run in the next batch, skipping an event whose block changed; a remote world runs them at once. Pistons, note blocks, chests, shulker boxes, beacons and gateways all go through it; a pulse that starts and ends inside one tick no longer moves a piston; test (test_blocks piston and shulker checks).
- `net.minecraft.block.BlockFalling` — src/blocks_terrain.c:355 — falling, instant fall in unloaded areas, dust particles, and the `onEndFalling` and `onBroken` callbacks (`block_falling_on_end`, `block_falling_on_broken`), which the falling-block entity calls; reviewed.
- `net.minecraft.block.BlockFarmland` — src/blocks_plants.c:673 — moisture from water within 4 or rain, drying to dirt, trampling, and `turnToDirt` pushing every non-spectator entity in the top slice up (src/blocks_plants.c:619); test (test_dispense).
- `net.minecraft.block.BlockFence` — src/blocks_shapes.c:314 — connection rules, 1.5-high collision, right-click ties the player's leashed mobs to the fence whatever is held; reviewed.
- `net.minecraft.block.BlockFenceGate` — src/blocks_shapes.c:392 — in-wall lowering, open toward the player, redstone open and close, events 1008 and 1014; reviewed.
- `net.minecraft.block.BlockFire` — src/blocks_liquids.c:685 — age, spread and burn odds tables, rain extinguishing, portal lighting; coverage.
- `net.minecraft.block.BlockFlower` — src/blocks_plants.c:452 — XZ offset in the bounding box, flower types; reviewed.
- `net.minecraft.block.BlockFlowerPot` — src/blocks_containers.c:1333 — legacy data round-trip (metadata and numeric `Item`), plant insert and remove, drops contents; coverage.
- `net.minecraft.block.BlockFrostedIce` — src/blocks_terrain.c:790 — age 0-3 melting with 20-40 tick reschedule and neighbour melt; reviewed.
- `net.minecraft.block.BlockFurnace` — src/blocks_containers.c:456 — lit and unlit swap keeping contents (crafting.c), facing, particles, lock and loot GUI; coverage.
- `net.minecraft.block.BlockGlass` — src/blocks_terrain.c:716 — no drops, cutout layer; reviewed.
- `net.minecraft.block.BlockGlazedTerracotta` — src/blocks_terrain.c:915 — faces the placer, push-only; reviewed.
- `net.minecraft.block.BlockGlowstone` — src/blocks_terrain.c:845 — 2-4 dust, fortune clamped to 4; reviewed.
- `net.minecraft.block.BlockGrass` — src/blocks_terrain.c:301 — spread to dirt with the vanilla light rules, dying under opaque cover, the snowy actual state, and `IGrowable`: `canGrow` is always true, so bone meal is used up and a dispenser succeeds, and `grow` (src/blocks_plants.c:1478) makes the 128 random walks with vanilla RNG order, planting tall grass or, 1 in 8, the biome's `pickRandomFlower` (src/gen_features.c:2017) where it can stay; test (plants on grass only, covered grass still uses the bone meal) + scripted run (two bone meals used on a grass platform).
- `net.minecraft.block.BlockGrassPath` — src/blocks_shapes.c:1091 — 15/16 height, turns to dirt under a solid block; reviewed.
- `net.minecraft.block.BlockGravel` — src/blocks_terrain.c:404 — flint chance 1/(10-3·fortune); reviewed.
- `net.minecraft.block.BlockHalfStoneSlab` — src/blocks_shapes.c:266 — top and bottom placement from the hit point, culling; test (meta round-trip).
- `net.minecraft.block.BlockHalfStoneSlabNew` — src/blocks_shapes.c:267 — red sandstone slab; test.
- `net.minecraft.block.BlockHalfWoodSlab` — src/blocks_shapes.c:268 — wooden slabs; test.
- `net.minecraft.block.BlockHardenedClay` — src/blocks_terrain.c:309 — plain terracotta; reviewed.
- `net.minecraft.block.BlockHay` — src/blocks_terrain.c:557 — pillar, fall damage × 0.2; reviewed.
- `net.minecraft.block.BlockHopper` — src/blocks_redstone.c:1881 — facing, enabled by redstone, lock and loot GUI, comparator; test (test_tiles hopper suite).
- `net.minecraft.block.BlockHorizontal` — src/block.c:89 — `PROP_HFACING`; test (state strings).
- `net.minecraft.block.BlockHugeMushroom` — src/blocks_plants.c:802 — all 16 meta shapes, 0-2 mushrooms; reviewed.
- `net.minecraft.block.BlockIce` — src/blocks_terrain.c:752 — melts at block light > 11 − opacity, becomes water (vaporises in the Nether); reviewed.
- `net.minecraft.block.BlockJukebox` — src/blocks_containers.c:515 — insert and eject, `RecordItem`, the legacy int `Record` of old saves (read like `readFromNBT`, rewritten as RecordItem on save, src/tileentity.c:419), comparator = record index; reviewed.
- `net.minecraft.block.BlockLadder` — src/blocks_shapes.c:788 — attach rules, N, E, S, W fallback placement, pop-off; reviewed.
- `net.minecraft.block.BlockLeaves` — src/blocks_terrain.c:572 — decay search (radius 4), sapling 1/20 (jungle 1/40) and apple 1/200 with fortune, rain drip particles; reviewed.
- `net.minecraft.block.BlockLever` — src/blocks_redstone.c:1155 — eight orientations, strong power into the attached block; coverage.
- `net.minecraft.block.BlockLilyPad` — src/blocks_plants.c:1042 — soil rules; a boat breaks a pad it touches, and pads have no collision box for boats (`world_get_collision_boxes` publishes the moving entity in `g_block_collision_entity`); reviewed.
- `net.minecraft.block.BlockLiquid` — src/blocks_liquids.c:84 — levels, heights, flow vector, entity acceleration, lava and water mixing; coverage + test_physics.
- `net.minecraft.block.BlockLog` — src/blocks_terrain.c:536 — axis from the clicked face, starts leaf decay in radius 4 when broken; reviewed.
- `net.minecraft.block.BlockMagma` — src/blocks_terrain.c:892 — hot-floor damage unless fire-immune or Frost Walker on the feet (`hasFrostWalkerEnchantment`), water above extinguished; reviewed.
- `net.minecraft.block.BlockMelon` — src/blocks_terrain.c:860 — 3-7 slices, fortune, max 9; reviewed.
- `net.minecraft.block.BlockMobSpawner` — src/blocks_containers.c:528 — no drop, 15 + 0-14 + 0-14 XP (blocks_terrain.c); test (XP range).
- `net.minecraft.block.BlockMushroom` — src/blocks_plants.c:511 — spread, huge-mushroom bonemeal, mycelium and podzol rules, and the light < 13 stay rule with `World.getLight(pos)` (no night-time subtraction); reviewed.
- `net.minecraft.block.BlockMycelium` — src/blocks_terrain.c:292 — spread without the loaded check, town-aura particles; reviewed.
- `net.minecraft.block.BlockNetherBrick` — src/blocks_terrain.c:307 — plain block; reviewed.
- `net.minecraft.block.BlockNetherWart` — src/blocks_plants.c:1068 — 1/10 growth, mined wart drops 1 or 2-4 (+fortune); test (mean 2.94).
- `net.minecraft.block.BlockNetherrack` — src/blocks_terrain.c:306 — plain block; reviewed.
- `net.minecraft.block.BlockNewLeaf` — src/blocks_terrain.c:645 — acacia and dark oak leaves, dark oak apples; reviewed.
- `net.minecraft.block.BlockNewLog` — src/blocks_terrain.c:540 — acacia and dark oak logs; the unused variant values of a hand-made item damage fall back to acacia where vanilla throws; test (meta round-trip).
- `net.minecraft.block.BlockNote` — src/blocks_redstone.c:1583 — instrument from the block below, pitch 0-24, the powered flag, tile NBT `note` and `powered`, the queued note event and `noteblockPlayed` / `noteblockTuned`; test.
- `net.minecraft.block.BlockObserver` — src/blocks_redstone.c:1749 — observes state changes in front, 2-tick pulse; coverage.
- `net.minecraft.block.BlockObsidian` — src/blocks_terrain.c:308 — plain block; reviewed.
- `net.minecraft.block.BlockOldLeaf` — src/blocks_terrain.c:641 — oak, spruce, birch and jungle leaves, oak apples; reviewed.
- `net.minecraft.block.BlockOldLog` — src/blocks_terrain.c:536 — four wood variants; test (meta round-trip).
- `net.minecraft.block.BlockOre` — src/blocks_terrain.c:449 — drops, lapis 4-8, fortune bonus, XP when mined (coal 0-2, diamond and emerald 3-7, lapis and quartz 2-5); test (XP ranges).
- `net.minecraft.block.BlockPackedIce` — src/blocks_terrain.c:310 — no drops, slipperiness 0.98; reviewed.
- `net.minecraft.block.BlockPane` — src/blocks_shapes.c:523 — pane attach exceptions, thin collision boxes, glass panes drop nothing; reviewed.
- `net.minecraft.block.BlockPistonExtension` — src/blocks_redstone.c:2724 — head boxes incl. the short arm, breaks with the base; coverage.
- `net.minecraft.block.BlockPlanks` — src/blocks_terrain.c:297 — six wood types; reviewed.
- `net.minecraft.block.BlockPotato` — src/blocks_plants.c:595 — potatoes plus the 1/50 poisonous potato when mined ripe; test (drop path), reviewed.
- `net.minecraft.block.BlockPressurePlate` — src/blocks_redstone.c:1308 — stone plates react to players and mobs, wooden ones to any entity, bats never; test (6 sensitivity cases).
- `net.minecraft.block.BlockPressurePlateWeighted` — src/blocks_redstone.c:1309 — ceil(15·min(n, max)/max) over all non-spectator entities; reviewed.
- `net.minecraft.block.BlockPrismarine` — src/blocks_terrain.c:303 — three variants; reviewed.
- `net.minecraft.block.BlockPumpkin` — src/blocks_terrain.c:918 — faces the placer, completes golems, placement asks the material's `isReplaceable` (water, lava, fire, snow) as vanilla does, and `canDispenserPlace` (snow / iron golem base, src/block_patterns.c); reviewed.
- `net.minecraft.block.BlockPurpurSlab` — src/blocks_shapes.c:269 — purpur half and double slab; test.
- `net.minecraft.block.BlockQuartz` — src/blocks_terrain.c:337 — pillar axis placement from the clicked face; reviewed.
- `net.minecraft.block.BlockRail` — src/blocks_redstone.c:3100 — ten shapes, curve and slope connection logic; coverage.
- `net.minecraft.block.BlockRailBase` — src/blocks_redstone.c:2836 — `Rail` helper (connect, remove soft connections, place), pop-off on slopes; coverage.
- `net.minecraft.block.BlockRailPowered` — src/blocks_redstone.c:3101 — powered and activator propagation up to 8 rails; coverage.
- `net.minecraft.block.BlockRedFlower` — src/blocks_plants.c:462 — nine red-flower types; reviewed.
- `net.minecraft.block.BlockRedSandstone` — src/blocks_terrain.c:299 — three variants; reviewed.
- `net.minecraft.block.BlockRedstoneComparator` — src/blocks_redstone.c:654 — compare and subtract, reading through one solid block, item frames behind the block (rotation % 8 + 1), output kept in tile NBT `OutputSignal`; test (double chest reads 8, OutputSignal stored).
- `net.minecraft.block.BlockRedstoneDiode` — src/blocks_redstone.c:359 — shared delay, locking, tick priorities (repeater −1, −2, −3; comparator −1 or 0), strong output; `isBlockTickPending` is `WorldServer`'s check of the entries of the running tick batch not yet ticked (src/world.c:1020), and ticks of the powered / unpowered block are equal (`Block.isEqualTo`) when scheduled and run; test (test_blocks).
- `net.minecraft.block.BlockRedstoneLight` — src/blocks_redstone.c:937 — lamp on immediately, off after 4 ticks; reviewed.
- `net.minecraft.block.BlockRedstoneOre` — src/blocks_terrain.c:496 — lights on touch, click and walk, goes out on a random tick, 4-5 dust (+fortune), 1-5 XP; test (XP), reviewed.
- `net.minecraft.block.BlockRedstoneRepeater` — src/blocks_redstone.c:602 — delay 1-4, locking by side diodes; coverage.
- `net.minecraft.block.BlockRedstoneTorch` — src/blocks_redstone.c:886 — inversion, burnout after 8 turn-offs within 60 ticks, 160-tick recheck; coverage.
- `net.minecraft.block.BlockRedstoneWire` — src/blocks_redstone.c:337 — power propagation with the Java `HashSet` notification order, connection shapes, particles; reviewed.
- `net.minecraft.block.BlockReed` — src/blocks_plants.c:775 — growth to 3 high, sand, dirt or grass next to water or frosted ice; reviewed.
- `net.minecraft.block.BlockRotatedPillar` — src/blocks_terrain.c:556 — axis meta bits; reviewed.
- `net.minecraft.block.BlockSand` — src/blocks_terrain.c:396 — sand and red sand, falling; reviewed.
- `net.minecraft.block.BlockSandStone` — src/blocks_terrain.c:298 — three variants; reviewed.
- `net.minecraft.block.BlockSapling` — src/blocks_plants.c:364 — two-stage growth, 2×2 mega-tree search, bonemeal 45 %; reviewed.
- `net.minecraft.block.BlockSeaLantern` — src/blocks_terrain.c:852 — 2-3 crystals, fortune clamp 5; reviewed.
- `net.minecraft.block.BlockShulkerBox` — src/blocks_containers.c:884 — animation, lid box, sounds, `shouldDrop`. Middle-click pick gives a plain box, as in vanilla: `getItem` reads the client world's tile entity, which only ever received id and position; Ctrl+pick copies that client view (src/tileentity.c:614); test (test_blocks).
- `net.minecraft.block.BlockSign` — src/blocks_containers.c:1102 — right-click is always consumed and `clickEvent` `run_command` lines run through `g_sign_command_hook`; the style searched is the line's top-level one, for an array its first element (src/tileentity.c:209); reviewed.
- `net.minecraft.block.BlockSilverfish` — src/blocks_terrain.c:317 — infested block releases a silverfish instead of drops, silk touch gives the disguise block; test.
- `net.minecraft.block.BlockSkull` — src/blocks_containers.c:1147 — rotations, the nodrop flag, the wither check (block_patterns.c) and the drop in `breakBlock`: a player head gets a copy of the tile's profile as `SkullOwner` (`tile_skull_owner`, src/tileentity.c:395, returns a clone), so the dropped item no longer points at the freed tile entity; test (the head keeps Name and Id after the tile is freed and the heap reused).
- `net.minecraft.block.BlockSlab` — src/blocks_shapes.c:184 — shared half and double logic; test.
- `net.minecraft.block.BlockSlime` — src/blocks_terrain.c:814 — bounce (0.8 for non-living), sneaking cancels, walk slowdown, no fall damage; reviewed.
- `net.minecraft.block.BlockSnow` — src/blocks_shapes.c:881 — 1-8 layers, collision one layer lower, melting, replaceable at one layer; reviewed.
- `net.minecraft.block.BlockSnowBlock` — src/blocks_terrain.c:831 — 4 snowballs, melts at block light > 11; reviewed.
- `net.minecraft.block.BlockSoulSand` — src/blocks_terrain.c:838 — 7/8 collision, ×0.4 horizontal motion; reviewed.
- `net.minecraft.block.BlockSourceImpl` — src/dispense.c:112 — the `Src` structure (world, position, state, facing) passed to every behaviour, with `getDispensePosition` (centre plus 0.7 along the facing); test (test_dispense).
- `net.minecraft.block.BlockSponge` — src/blocks_terrain.c:699 — breadth-first absorption to depth 6, stopping once more than 64 blocks are absorbed, turns wet, drip particles; reviewed.
- `net.minecraft.block.BlockStainedGlass` — src/blocks_terrain.c:736 — colours, beacon beam refresh on add and break; reviewed.
- `net.minecraft.block.BlockStainedGlassPane` — src/blocks_shapes.c:535 — coloured panes, beacon refresh; reviewed.
- `net.minecraft.block.BlockStainedHardenedClay` — src/blocks_terrain.c:301 — colours; reviewed.
- `net.minecraft.block.BlockStairs` — src/blocks_shapes.c:172 — shape (straight, inner, outer), collision from 18 fixed boxes (2 or 3 per state), face shapes, placement half from the hit point; reviewed.
- `net.minecraft.block.BlockStandingSign` — src/blocks_containers.c:1108 — see BlockSign.
- `net.minecraft.block.BlockStaticLiquid` — src/blocks_liquids.c:475 — becomes flowing on neighbour change, lava fire spread; coverage.
- `net.minecraft.block.BlockStem` — src/blocks_plants.c:859 — growth, fruit placement, stem seed drops (3 rolls of nextInt(15) ≤ age); test (mean 1.63).
- `net.minecraft.block.BlockStone` — src/blocks_terrain.c:231 — seven variants, stone drops cobblestone; reviewed.
- `net.minecraft.block.BlockStoneBrick` — src/blocks_terrain.c:302 — four variants; reviewed.
- `net.minecraft.block.BlockStoneSlab` — src/blocks_shapes.c:266 — eight stone slab variants; test.
- `net.minecraft.block.BlockStoneSlabNew` — src/blocks_shapes.c:267 — red sandstone slab family; test.
- `net.minecraft.block.BlockStructure` — src/blocks_terrain.c:945 — modes and NBT; onBlockActivated opens the structure editor through TileEntityStructure.usedBy (canUseCommandBlock), onBlockPlacedBy sets the author (createdBy), neighborChanged triggers the mode on a rising redstone edge (SAVE without writing the file, LOAD, CORNER drops the cached template, DATA nothing); test_mobs hooks (redstone save, command permission).
- `net.minecraft.block.BlockStructureVoid` — src/blocks_terrain.c:873 — invisible, 0.3-0.7 box, no collision, destroyed by pistons; reviewed.
- `net.minecraft.block.BlockTallGrass` — src/blocks_plants.c:405 — 1/8 seed drop, shears, bonemeal to double plant; reviewed.
- `net.minecraft.block.BlockTorch` — src/blocks_redstone.c:779 — attach rules, fence, wall and glass tops, particles; coverage.
- `net.minecraft.block.BlockTrapDoor` — src/blocks_shapes.c:729 — placement half and facing, redstone, iron trapdoors redstone-only; reviewed.
- `net.minecraft.block.BlockTripWire` — src/blocks_redstone.c:1540 — any non-spectator entity except bats, disarm with shears, hook notification; reviewed.
- `net.minecraft.block.BlockTripWireHook` — src/blocks_redstone.c:1430 — up to 40-block line, attach and click sounds; coverage.
- `net.minecraft.block.BlockVine` — src/blocks_plants.c:1017 — spread in all four growth branches, crowding count, shears; reviewed.
- `net.minecraft.block.BlockWall` — src/blocks_shapes.c:454 — post and `UP` rule, 16 boxes, 1.5-high collision; reviewed.
- `net.minecraft.block.BlockWallSign` — src/blocks_containers.c:1115 — see BlockSign.
- `net.minecraft.block.BlockWeb` — src/blocks_plants.c:379 — entity web slowdown, string drop, shears and silk touch (player.c); reviewed.
- `net.minecraft.block.BlockWoodSlab` — src/blocks_shapes.c:268 — six wood slabs; test.
- `net.minecraft.block.BlockWorkbench` — src/blocks_containers.c:384 — opens the crafting GUI; reviewed.
- `net.minecraft.block.BlockYellowFlower` — src/blocks_plants.c:452 — dandelion; reviewed.
- `net.minecraft.block.IGrowable` — src/blocks_plants.c:1503 — bonemeal dispatch (`canGrow`, `canUseBonemeal`, `grow`) with vanilla RNG use for saplings, mushrooms, tall grass, crops, stems, cocoa, double plants and grass blocks; the caller consumes the item and plays event 2005; test (grass) + reviewed.
- `net.minecraft.block.ITileEntityProvider` — src/tileentity.c:15 — block to tile entity id and slot table (all 25 vanilla ids); test.
- `net.minecraft.block.SoundType` — src/soundtype.c:7 — all twelve sound types, volumes and pitches; reviewed.
- `net.minecraft.block.material.EnumPushReaction` — src/blocks_redstone.c:2152 — normal, destroy, block, ignore and push-only reactions with every vanilla `getPushReaction` override (beds, doors, plates, shulker boxes, structure void, end rods, ice, rails, glazed terracotta); reviewed.
- `net.minecraft.block.material.MapColor` — src/maps.c:17 — the 52 map colours and every `getMapColor` override (dye colours, plank types, dead bush, huge mushroom stems and insides, chorus, ...), owned by the maps domain; coverage.
- `net.minecraft.block.material.Material` — src/block.c:28 — the 36 materials and their flags (water and lava: see MaterialLiquid); reviewed.
- `net.minecraft.block.material.MaterialLiquid` — src/block.c:35 — liquid, not solid, replaceable, destroyed by pistons, and `blocksLight` true (inherited from `Material`), so water and lava are not `translucent`; water keeps `setLightOpacity(3)` and no `useNeighborBrightness`, lava keeps opacity 0 (vanilla never sets it) and gets `useNeighborBrightness`. Water faces are now lit from their own position as in vanilla, so the surface seen from under water is up to three levels darker than before and smooth lighting next to water matches; test (flags of all four liquid blocks) + test_render_chunks and test_gen unchanged.
- `net.minecraft.block.material.MaterialLogic` — src/block.c:44 — circuits, plants, vine and snow style non-solid materials; reviewed.
- `net.minecraft.block.material.MaterialPortal` — src/block.c:58 — portal material (push BLOCK); reviewed.
- `net.minecraft.block.material.MaterialTransparent` — src/block.c:28 — air and fire style materials; reviewed.
- `net.minecraft.block.properties.IProperty` — src/block.h:26 — `Property` (name, value count, value names); test (all 5485 states).
- `net.minecraft.block.properties.PropertyBool` — src/block.c:88 — boolean properties; test.
- `net.minecraft.block.properties.PropertyDirection` — src/block.c:88 — facing properties; test.
- `net.minecraft.block.properties.PropertyEnum` — src/block.c:88 — enum properties with vanilla value names; test.
- `net.minecraft.block.properties.PropertyHelper` — src/block.c:143 — value lookup and naming shared by all properties; test.
- `net.minecraft.block.properties.PropertyInteger` — src/block.c:88 — integer ranges (age, level, power, ...); test.
- `net.minecraft.block.state.BlockFaceShape` — src/block.h:76 — the eight face shapes used for attachment; reviewed.
- `net.minecraft.block.state.BlockPistonStructureHelper` — src/blocks_redstone.c:2187 — 12-block limit, slime branches, destroy list; test (pistons).
- `net.minecraft.block.state.BlockStateBase` — src/block.c:143 — `withProperty`, `cycleProperty`, `toString`; test.
- `net.minecraft.block.state.BlockStateContainer` — src/block.c:455 — valid states as the name-sorted cartesian product (last property fastest), which also fixes the `BLOCK_STATE_IDS` last-put order (src/block.c:526). `PropertyBool`'s allowed values are `ImmutableSet.of(true, false)`, so the chunk table iterates booleans in that order and every unstored boolean loads as false: the upper half of a door (metas 8 to 11) has open=false, a loaded fence has no connections, grass is not snowy until `getActualState`; `block_state_from_meta` keeps the `getStateFromMeta` defaults; tripwire metas 0-14 are filled from `getStateFromMeta` as vanilla special-cases it; test (state strings, chunk table last-put incl. the upper door half).
- `net.minecraft.block.state.BlockWorldState` — src/block_patterns.c:37 — no cached wrapper: each cell's state (and a skull's tile entity type) is read directly when it is tested; see BlockPattern for unloaded cells; reviewed.
- `net.minecraft.block.state.IBlockBehaviors` — src/block.h:88 — `BlockClass` event slots (`eventReceived`, `neighborChanged`); coverage.
- `net.minecraft.block.state.IBlockProperties` — src/block.h:88 — `BlockClass` query slots; coverage.
- `net.minecraft.block.state.IBlockState` — src/block.h:15 — `BState` (block id + state index); test.
- `net.minecraft.block.state.pattern.BlockMatcher` — src/block_patterns.c:37 — block-id cells of the patterns (`cell_matches`); reviewed.
- `net.minecraft.block.state.pattern.BlockMaterialMatcher` — src/block_patterns.c:37 — air-material cells; reviewed.
- `net.minecraft.block.state.pattern.BlockStateMatcher` — src/block_patterns.c:37 — the pumpkin head and wither-skeleton-skull cells (the skull check reads the tile entity); the End portal frame ring is checked in item.c (see BlockEndPortalFrame); reviewed.
- `net.minecraft.block.state.pattern.FactoryBlockPattern` — src/block_patterns.c:107 — the snow golem, iron golem, wither and End portal ring patterns as fixed tables (no builder; the ring's '?' cells are written '.' to avoid C trigraphs); the dispenser's base patterns (`canDispenserPlace`) are not built (see BlockDispenser); reviewed.
- `net.minecraft.tileentity.BannerPattern` — src/tileentity.c:350 — the `Patterns` list is carried between item and tile unchanged; coverage.
- `net.minecraft.tileentity.IHopper` — src/tile_tick.c:629 — hopper inventory access used by hoppers; test.
- `net.minecraft.tileentity.TileEntity` — src/tileentity.c:50 — create, get and remove, NBT kept verbatim, removed when the block changes, `receiveClientEvent` default false; test.
- `net.minecraft.tileentity.TileEntityBanner` — src/tileentity.c:461 — `setItemValues` on placement (base from the metadata, only `BlockEntityTag.Patterns`, display name as CustomName, no general BlockEntityTag merge) and `getItem` (EnumDyeColor.byDyeDamage, patterns, custom name as display name); test (test_blocks).
- `net.minecraft.tileentity.TileEntityBeacon` — src/tile_tick.c:673 — 80-tick pyramid scan, levels, primary and secondary effects, event 1 re-scan; test (test_tiles beacon suite).
- `net.minecraft.tileentity.TileEntityBed` — src/tileentity.c:345 — `color` NBT; test.
- `net.minecraft.tileentity.TileEntityBrewingStand` — src/tile_tick.c:283 — 400-tick brew, blaze fuel 20, ingredient and filled-slot resets; test.
- `net.minecraft.tileentity.TileEntityComparator` — src/blocks_redstone.c:389 — `OutputSignal` int in the tile NBT; test.
- `net.minecraft.tileentity.TileEntityDaylightDetector` — src/tile_tick.c:871 — power update every 20 ticks; test.
- `net.minecraft.tileentity.TileEntityDropper` — src/dispense.c:800 — dropper inventory; test.
- `net.minecraft.tileentity.TileEntityEnchantmentTable` — src/render_tile.c:866 — book animation (render domain), `CustomName` kept from the placed item; coverage.
- `net.minecraft.tileentity.TileEntityEndPortal` — src/tileentity.c:20 — marker tile (render only); reviewed.
- `net.minecraft.tileentity.TileEntityEnderChest` — src/tile_tick.c:972 — viewer count, lid angle, open and close sounds through `tile_container_use`; contents live in the player's `EnderItems`; coverage.
- `net.minecraft.tileentity.TileEntityFlowerPot` — src/tileentity.c:366 — `Item` and `Data` incl. legacy numeric ids; coverage.
- `net.minecraft.tileentity.TileEntityFurnace` — src/crafting.c:934 — burn and cook times, fuel table and smelting, ticked by the crafting domain; coverage.
- `net.minecraft.tileentity.TileEntityLockable` — src/tileentity.c:172 — `Lock` check with the "container.isLocked" action-bar message and `block.chest.locked`, custom names; test.
- `net.minecraft.tileentity.TileEntityNote` — src/blocks_redstone.c:1582 — `note` byte clamped to 0-24 and `powered` flag in NBT; test.
- `net.minecraft.tileentity.TileEntityPiston` — src/blocks_redstone.c:2447 — NBT keys `blockId`, `blockData`, `facing`, `progress`, `extending` and `source`; progress 0, 0.5, 1, then placed on the third tile tick; entity pushing with the ±0.51 per-tick clamp of `MoverType.PISTON` (entity.c), slime launching, pull-out of the base, `clearPistonTileEntity` for short pulses, moving-block collision; test (timing, cow pushed 0.96, short pulse).
- `net.minecraft.tileentity.TileEntitySkull` — src/tileentity.c:563 — type (signed byte), rotation and the GameProfile: on placement (ItemSkull / dispenser) metadata 3 takes `SkullOwner` as a compound through `readGameProfileFromNBT` (Id rewritten by UUID.toString, unknown keys dropped, no profile without a valid Id or non-blank Name) or a non-blank string as the name, any other metadata `setType` without a profile; Owner is only read for type 3, the legacy `ExtraType` is converted, and the chunk save writes Owner as `writeGameProfile` would (src/tileentity.c:579). A name-only profile is never completed with Id and skin textures, as that needs Mojang's profile service (online, out of scope); test (test_blocks).
- `net.minecraft.world.Explosion` (block drops) — src/explosion.c:149 — `doExplosionB` calls each block's own `dropBlockAsItemWithChance(1 / size, 0)` (`block_drop_as_item_with_chance`, src/blocks_terrain.c:135) except for TNT (`canDropFromExplosion`), then sets air with flags 3, so exploded crops and stems add their seed rolls, leaves use their sapling and apple rules, beds and banners drop their tile items, ores and spawners drop experience and infested blocks release silverfish; skulls, shulker boxes, jukeboxes and flower pots drop from `breakBlock`; test (ripe wheat and diamond ore under a power-4 explosion: wheat, seeds and XP).
- `net.minecraft.world.WorldServer.updateBlockTick` / `scheduleBlockUpdate` / `tickUpdates` — src/world.c:1048 — a tick is scheduled when the block's own chunk is loaded (neighbouring unloaded chunks no longer drop it), the chunk loader's TileTicks are added unchecked, entries equal by `Block.isEqualTo` are not added twice and run on either variant, `isUpdateScheduled` and `isBlockTickPending` keep their separate meanings; test (test_blocks).
- `net.minecraft.world.WorldServer.updateBlocks` (light passes) — src/world.c:1182 — the two passes that run per ticked chunk before the weather roll. `checkNextLight` is `Chunk.enqueueRelightChecks`: eight of the chunk's 4096 positions per tick, re-running `World.checkLight` on every air block and on any light-emitting neighbour of one. The queue starts full and only `ChunkGeneratorHell.generateChunk`'s `resetRelightChecks` (src/gen_hell.c) empties it, which is the only way Nether terrain lava, fire and glowstone are ever lit — `Chunk.checkLight` returns at once without sky light, and Nether terrain comes from the chunk primer rather than through `setBlockState`. `tickChunk` is `Chunk.onTick`: a terrain-populated chunk whose `checkLight` never finished runs it again, which matters because `checkLight` gives up whenever the surrounding area is not loaded, routine while population cascades. Measured: exposed lava blocks lighting the air above them went from 968/5245 at generation to 5243/5245 after 600 ticks. Both passes were missing.
- `net.minecraft.world.WorldServer.updateBlocks` (precipitation) — src/world.c:1051 — per ticked chunk: the thunder roll (src/mobs_misc.c:297), then `rand.nextInt(16) == 0` picks one column with an update-LCG step at `getPrecipitationHeight` (src/world.c:1001); `canBlockFreezeNoWater` below it turns still water with a non-water side into ice in any weather, `canSnowAt` lays a snow layer while raining, and a cauldron below fills (`fillWithRain`) while raining where `Biome.canRain`; then the random ticks, which still run with `randomTickSpeed` 0 skipped. Temperatures use `Biome.getTemperature(pos)` with the height noise; test (ice only from the rim of a water sheet without rain, snow only while raining, cauldrons in plains but not desert).

## Simplified
- `net.minecraft.block.BlockChest` — src/blocks_containers.c:302 — pairing, placement rules, blocking, the double-chest comparator, `Lock`, loot and trapped-chest power are ported, and viewers are counted through `tile_container_use` from the container screens. The 200-tick resync of `numPlayersUsing` against players' open containers is not modelled.
- `net.minecraft.block.BlockCommandBlock` — src/blocks_redstone.c:2134 — impulse, repeating and chain modes, conditional chains, `maxCommandChainLength`, `SuccessCount` comparator output and one trigger per game tick are ported; commands run through `g_command_block_hook`, which `commands_init` registers. Right-clicking needs `canUseCommandBlock` (creative and cheats) and opens the editor. A new chain command block tile entity is `auto` (`createNewTileEntity`, src/tileentity.c:77), also when made by /setblock or /fill. The tile NBT differences of CommandBlockBaseLogic remain.
- `net.minecraft.block.BlockDispenser` — src/blocks_redstone.c:1974 — facing placement, 4-tick trigger with quasi-connectivity and every registered behaviour are ported. Dispensed items have no pickup delay and dispensed arrows are `ALLOWED` pickups (src/dispense.c:331); skulls and pumpkins are only placed where `canDispenserPlace` finds the wither / golem base (src/dispense.c:556, src/block_patterns.c), else `ItemArmor.dispenseArmor` runs (drop chance 2.0 on EntityLiving, failure when the returned stack is empty). Remaining: spawn eggs with extra NBT skip `onInitialSpawn` and accept any entity id; shulker boxes are blocked by any entity; nested default fallbacks play the sound once instead of twice; test (test_dispense).
- `net.minecraft.block.BlockDragonEgg` — src/blocks_plants.c:1140 — falls, and teleports on click with vanilla RNG order, but in single player the trail of portal particles is not shown (vanilla draws it on the client's world).
- `net.minecraft.block.BlockDropper` — src/blocks_redstone.c:1975 — inserts into the facing block inventory, else ejects. Minecarts with chests or hoppers are not targets; a dropper facing a beacon ejects the item instead of doing nothing; inserting into an empty hopper does not set that hopper's transfer cooldown; test.
- `net.minecraft.block.BlockEndPortal` — src/blocks_liquids.c:921 — box, particles and rendering match; touching it sends only the player to the End (other entities never change dimension, see the world chapter), and the riding, being-ridden and boss checks are left out.
- `net.minecraft.block.BlockPistonBase` — src/blocks_redstone.c:2639 — see TileEntityPiston. `canPush` does not check the world border, so pistons push blocks across a border set with /worldborder.
- `net.minecraft.block.BlockPistonMoving` — src/blocks_redstone.c:2807 — collision, drops and activation follow the tile entity. Spectators and marker armour stands are pushed and slime-launched (vanilla excludes both), and one moving block pushes at most 128 entities.
- `net.minecraft.block.BlockPortal` — src/blocks_liquids.c:883 — frame validation and portal creation, pigmen spawning and particles match; only the player travels through (see the world chapter), and the riding, being-ridden and boss checks of entity collision are left out.
- `net.minecraft.block.BlockRailDetector` — src/blocks_redstone.c:3145 — 20-tick recheck and power output match, but any entity (not only minecarts) powers it, and its comparator output is always 0 instead of the minecart's inventory level or command success count.
- `net.minecraft.block.BlockTNT` — src/blocks_redstone.c:1682 — primes on power, flint and steel, fire charge, fire and burning arrows. TNT set off by an explosion gets the full 80-tick fuse and the priming sound (vanilla: 10-29 ticks, silent); other priming plays the sound twice; the igniter is not kept, so the explosion is not credited to the player or shooter; coverage + test_dispense.
- `net.minecraft.block.state.pattern.BlockPattern` — src/block_patterns.c:67 — every forwards and up orientation, `translateOffset` and the candidate corners in `BlockPos.getAllInBox` order (x fastest, then y, then z) match. Cells in unloaded chunks read as air instead of failing (for the End portal ring the result is the same, a missing frame); golems and the wither are spawned through the summoning path, which gives them a random yaw and calls `onInitialSpawn`.
- `net.minecraft.tileentity.CommandBlockBaseLogic` — src/blocks_redstone.c:2014 — `Command`, `SuccessCount`, `LastOutput`, `TrackOutput`, `UpdateLastExecution`, `LastExecution` and the "Searge" easter egg are ported and commands run through `g_command_block_hook`. Commands are cut at 511 bytes; `LastOutput` is not cleared before a run and is stored as plain text with the time stamp; the Searge answer ignores `TrackOutput` and updates `LastExecution`; `LastExecution` is written as -1 when not updated; `CustomName` is not used as the sender name; `CommandStats` are stored but never applied to the scoreboard.
- `net.minecraft.tileentity.MobSpawnerBaseLogic` — src/tile_tick.c:779 — delays, ranges, potentials, max-nearby and spawning match; a new tile entity is written with `spawnDelay` 20 and the constructor defaults (src/tileentity.c `tile_spawner_defaults`, and gen.c for generated spawners) while NBT without `Delay` starts at 0 like `readFromNBT`; test (test_tiles). Passengers are placed in NBT order instead of through `readWorldEntityPos`, and the nearby count matches the exact entity type rather than the Java class hierarchy.
- `net.minecraft.tileentity.TileEntityChest` — src/tile_tick.c:972 — viewer count, lid angle and sounds (driven by `tile_container_use` from the container screens) match; the 200-tick viewer recount is not modelled.
- `net.minecraft.tileentity.TileEntityCommandBlock` — src/blocks_redstone.c:2003 — `powered`, `conditionMet`, `auto` and the mode logic are ported; see BlockCommandBlock and CommandBlockBaseLogic.
- `net.minecraft.tileentity.TileEntityDispenser` — src/dispense.c:142 — `getDispenseSlot` reservoir choice and loot rolled on use match; the slot generator is seeded with a fixed value at start-up instead of from the clock, so the sequence of choices repeats between sessions; test.
- `net.minecraft.tileentity.TileEntityEndGateway` — src/tile_tick.c:877 — `Age`, 40-tick cooldown every 2400 ticks, teleport via `end_gateway.c` incl. `ExitPortal` and `ExactTeleport`, event 1 cooldown; `end_gateway_teleport_entity` (src/end_gateway.c:168) serves ender pearls with the same cooldown. A teleported entity loses its motion and fall distance, which `setPositionAndUpdate` keeps; test (test_tiles, test_mobs hooks).
- `net.minecraft.tileentity.TileEntityHopper` — src/tile_tick.c:629 — 8-tick cooldown, `tickedGameTime` rule, pull and push incl. double chests and sided inventories, item pickup, redstone lock, loot rolled on access match; minecarts with chests or hoppers are neither sources nor targets, and a beacon's payment slot is not a target; test.
- `net.minecraft.tileentity.TileEntityLockableLoot` — src/tileentity.c:138 — `LootTable` and `LootTableSeed` are rolled on open, break, hopper, dispenser and comparator access; a loot table on a furnace, brewing stand or beacon is rolled too, where vanilla ignores it; test.
- `net.minecraft.tileentity.TileEntityMobSpawner` — src/tile_tick.c:779 — see MobSpawnerBaseLogic.
- `net.minecraft.tileentity.TileEntityShulkerBox` — src/tile_tick.c:1040 — open count, animation, lid collision and pushing (started by `tile_container_use`) match; marker armour stands are pushed by the lid (vanilla ignores them, only area-effect clouds are skipped here).
- `net.minecraft.tileentity.TileEntitySign` — src/tileentity.c:118 — `Text1` to `Text4` round-trip and are edited through gui_sign.c; click commands run through `g_sign_command_hook`, see BlockSign; a `BlockEntityTag` is applied for non-operators too, and then the editor does not open.
- `net.minecraft.tileentity.TileEntityStructure` — src/structure_block.c:269 — save (takeBlocksFromWorld, palette, DataVersion 1343, gzip to the world's structures folder), load (author and size copied, "prepare" when the size changed, placement with mirror, rotation, integrity, seed and ignoreEntities, structure blocks placed, then the second loop of `addBlocksToWorld`: `notifyNeighborsRespectDebug` for every template block and `markDirty` with comparator updates, src/structure_block.c:353), templates run through the data fixer, isStructureLoadable, detectSize, unloadStructure, and the TemplateManager cache (one per save directory, shared by its dimensions like SaveHandler's; world folder, then the jar). A new tile entity carries the constructor defaults (position 0,1,0, mode DATA, ignoreEntities) and `readFromNBT` of absent keys gives 0 / false as in vanilla. Seed 0 with integrity < 1 uses the clock, as vanilla's `PlacementSettings.getRandom` does. Difference: the worldgen placement adds the template's entities before the notify pass (vanilla after it); test_mobs hooks, test_blocks.

## Missing

## Verified by
- `tests/test_blocks.c` (62 checks):
  - save-file invariants: `getStateFromMeta`/`getMetaFromState` is a fixed point for all 4064 metas; every one of the 5485 states survives `bs_to_string`/`bs_parse`; `getStateFromMeta` keeps all 1832 unstored properties at their defaults; the chunk table keeps vanilla's last-put states; the `fullBlock` latch, incl. leaves.
  - pressure plates and entities: sensitivity for mobs, bats and items.
  - drops: crop, stem, nether-wart and cocoa yields over 400 trials each; `doTileDrops`; ore, redstone-ore and spawner XP ranges; the silverfish release; double tall grass cut with shears; bed colour when the head is mined.
  - redstone tile NBT: the note block (`note`, `powered`), the double-chest comparator (8) and single chest (15), the comparator's `OutputSignal`.
  - pistons: two-tick timing, entity push, short-pulse block dropping.
  - containers: trapped chest power and shulker box animation, lid box and drop; loot rolled by a comparator read; `Lock` refused and accepted.
  - command blocks: redstone trigger with chain and conditional skip, `SuccessCount`, `LastOutput` and comparator, one trigger per tick.
  - parity fixes: water and lava light flags; a player head's `SkullOwner` survives the tile being freed; an inward End portal ring lights and an outward one does not; bone meal on grass; ice, snow and cauldron filling from `updateBlocks` in cold, plains and desert chunks; explosion drops through each block's `dropBlockAsItemWithChance`.
- `tests/test_tiles.c` (brewing, hoppers, beacon, spawners, daylight detector, end gateway, and the enchanting table and anvil logic of the items domain) and `tests/test_dispense.c` (dispense slot RNG, behaviours, dropper, buttons, farmland push). `tests/test_physics.c` covers slabs, soul sand, ice and ladders.
- Scripted in-game runs in new worlds under `build/testgame/saves`: an End portal ring of twelve frames facing inwards (`/setblock` metas 4, 6, 7, 5), lit by right-clicking an eye of ender into the last frame (`bugs_portal2`); two bone meals used on a grass platform grew grass and flowers (`bugs_bonemeal2`).
- Scripted in-game run on a copy of `flat_test` (`build/testgame/saves/blkscene`): a stone button on a piston's side pushed the stone and a cow one block east and then popped off the extended piston's side. The pop-off is vanilla behaviour, because an extended piston's side is `UNDEFINED`.
- Method-coverage diff between our `BlockClass` slot overrides and every `@Override` in each vanilla class hierarchy, followed by line-by-line review of stairs, slabs, fences, gates, walls, panes, doors, trapdoors, ladders, carpets, snow, the terrain classes, redstone wire, daylight detector, pressure plates, the tripwire and the piston and tile-entity code against the decompiled Java.
- The manual audit for the blocks chapter re-read the code behind every entry against the decompiled Java: world.c block access and ticks, tile_tick.c, tileentity.c, explosion.c, and the redstone, plant, liquid, container, terrain and shape families.

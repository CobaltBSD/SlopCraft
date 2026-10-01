# Items, crafting and loot parity

## Coverage
Every class in `net.minecraft.item` (87 files: the enums, `Item`, `ItemStack` and all `Item*` subclasses),
`net.minecraft.item.crafting` (JSON shaped / shapeless recipes, `Ingredient`, `FurnaceRecipes` and all eleven dynamic
`IRecipe` classes), `net.minecraft.world.storage.loot` (tables, pools, entries, conditions, functions, properties) and the
map / book classes (`ItemMap`, `ItemEmptyMap`, the book items, `GuiScreenBook`) were read one by one and compared with
src/item.c, src/item_use.c, src/item_props.c, src/crafting.c, src/loot.c, src/maps.c and src/gui_book.c. The registry was
diffed against `Item.registerItems`, the tool and armour tables against `ToolMaterial` / `ArmorMaterial`, and the loot
functions used by the 82 vanilla tables were counted from the client jar. Items whose right click or placement spawns an
entity (boats, minecarts, spawn eggs, paintings, item frames, armour stands, end crystals, leads, throwables, fishing
rods, fireworks) are dispatched to the entity system (src/mobs_misc.c:2462, src/projectiles.c:1650); only their item half
is judged here. Names, rarity and tooltip lines come from src/item.c (item_display_name, item_rarity_code,
item_add_information) and are assembled into the tooltip by src/gui.c (GUI chapter).

## Exact
- `net.minecraft.item.EnumAction` — src/item.c:1241 — use actions none/eat/drink/block/bow and the 32 / 72000 tick use durations of ItemFood, ItemPotion, ItemBucketMilk, ItemShield and ItemBow.
- `net.minecraft.item.EnumDyeColor` — src/item.c:104 — meta and dye-damage orders, translation keys and colour values (src/crafting.c DYE_COLOR_VALUE); armour-dye results checked by hand in tests/test_items.c.
- `net.minecraft.item.EnumRarity` — src/item.c:1022 — item_rarity_code gives the vanilla colour per stack (enchanted RARE, golden apple RARE / EPIC, stored enchantments UNCOMMON, records RARE) and src/gui.c colours the tooltip title with it; tested.
- `net.minecraft.item.IItemPropertyGetter` — src/item_props.c:55 — damaged/damage/lefthanded/cooldown and the bow pull/pulling, shield blocking, elytra broken, fishing rod cast, compass angle and clock time model overrides; lefthanded is always 0 for the local player whatever mainHand says, which no vanilla model can show.
- `net.minecraft.item.Item` — src/item.c:622 — registry (411 names in vanilla order), stack sizes, durability and subtypes are exact (57 items tested); the getItemStackDisplayName overrides (item_display_name, src/item.c:953) are used by the GUI; the CooldownTracker is in src/combat.c:479.
- `net.minecraft.item.ItemAir` — src/item.c:140 — id 0 registered as the item of air; empty stacks resolve to it.
- `net.minecraft.item.ItemAnvilBlock` — src/item.c:562 — placement metadata is the damage shifted left by 2, and the intact / slightlyDamaged / veryDamaged names.
- `net.minecraft.item.ItemAppleGold` — src/item.c:410 — 4 hunger, 1.2 saturation, always edible, subtypes; RARE / EPIC rarity (src/item.c:1022); effects in src/potion.c:366, glint in src/render_glint.c:12.
- `net.minecraft.item.ItemArmor` — src/item.c:2004 — material table (durability factor x {13,15,16,11}, reduction, enchantability, toughness) exact; right click equips into an empty armour slot with the material's equip sound; in creative the held piece stays in the hand (PlayerInteractionManager.processRightClick restore, src/player.c:931).
- `net.minecraft.item.ItemArmorStand` — src/mobs_misc.c:2552 — placement on the clicked face (entity half ported with the entity system); max stack 16.
- `net.minecraft.item.ItemArrow` — src/item.c:1996 — arrow, spectral and tipped arrows count as bow ammo; the arrow entity is created in src/projectiles.c.
- `net.minecraft.item.ItemAxe` — src/item.c:1269 — ATTACK_DAMAGES {6,8,8,8,6} / ATTACK_SPEEDS {-3.2,-3.2,-3.1,-3.0,-3.0}, the 11 effective blocks and full speed on wood / plants / vine material.
- `net.minecraft.item.ItemBanner` — src/item.c:1635 — standing / wall placement, the coloured name ("Blue Banner", src/item.c:953) and up to six pattern lines, shown in the tooltip.
- `net.minecraft.item.ItemBed` — src/item.c:1605 — two-block placement facing the player, top-solid check below both halves, bed colour copied into both tile entities.
- `net.minecraft.item.ItemBlock` — src/item.c:1435 — replaceable-block retarget, World.mayPlace with entity collision, getStateForPlacement, setTileEntityNBT (BlockEntityTag) and the place sound at (volume+1)/2, pitch*0.8.
- `net.minecraft.item.ItemBlockSpecial` — src/item.c:1545 — string, reeds, cake, repeater, comparator, brewing stand, cauldron and flower pot place their block.
- `net.minecraft.item.ItemBoat` — src/projectiles.c:1731 — 5 block reach ray trace, entity overlap veto, water offset -0.12, collision check before spawning.
- `net.minecraft.item.ItemBook` — src/item.c:622 — enchantability 1 (was 0; the enchanting table carried a local workaround); an enchanted book comes out of the table.
- `net.minecraft.item.ItemBow` — src/item.c:2067 — right click only starts drawing in creative or with an arrow in the off hand, main hand or inventory (it always drew before); enchantability 1; release in src/projectiles.c:1588.
- `net.minecraft.item.ItemBucket` — src/item.c:1936 — fill from still water/lava, place the contained liquid (nether evaporation with smoke), creative keeps the bucket; the right-click hook now works on the real held stack (buckets never emptied or filled before), checked in-game.
- `net.minecraft.item.ItemBucketMilk` — src/item_use.c:77 — clears effects; the bucket is returned only when the stack is used up (no extra bucket for stacked milk, as vanilla).
- `net.minecraft.item.ItemCarrotOnAStick` — src/item.c:2020 — while riding a pig with at least 7 durability left: boosts the pig, takes 7 damage and turns into a fishing rod keeping the tag when it breaks (pig boosting was never triggered before).
- `net.minecraft.item.ItemChorusFruit` — src/potion.c:392 — up to 16 teleport attempts with the teleport sound at both ends and the 20 tick cooldown (src/potion.c:404).
- `net.minecraft.item.ItemClock` — src/item_props.c:119 — celestial angle in the overworld, random elsewhere, with the 0.9 damped wobble.
- `net.minecraft.item.ItemCloth` — src/item.c:876 — wool, carpet, stained glass/pane/clay, concrete and powder use damage as metadata and colour names.
- `net.minecraft.item.ItemCoal` — src/item.c:876 — coal / charcoal names by damage.
- `net.minecraft.item.ItemColored` — src/item.c:876 — grass, vine, tall grass (shrub / grass / fern names).
- `net.minecraft.item.ItemDoor` — src/item.c:1584 — hinge side from the hit position and neighbouring doors / solid blocks, powered state, both halves.
- `net.minecraft.item.ItemDye` — src/item.c:1767 — bone meal on growables, cocoa on jungle logs, reversed colour names; sheep dyeing is the entity interaction in src/combat.c:772.
- `net.minecraft.item.ItemEgg` — src/projectiles.c:1658 — thrown at velocity 1.5, stack 16.
- `net.minecraft.item.ItemElytra` — src/item.c:2004 — 432 durability, broken property at damage >= 431; right click equips into an empty chest slot with item.armor.equip_elytra; the creative restore (src/player.c:931) keeps it in the hand.
- `net.minecraft.item.ItemEmptyMap` — src/maps.c:687 — creates a scale 0 tracking map at the player (tests/test_maps.c); in creative the empty-map count is restored (src/player.c:931), and a single empty map becomes the new map, as in vanilla.
- `net.minecraft.item.ItemEnchantedBook` — src/item.c:1022 — max stack 1, glint, UNCOMMON when it stores enchantments; loot and fishing now produce real enchanted books.
- `net.minecraft.item.ItemEndCrystal` — src/mobs_misc.c:2573 — placement on obsidian / bedrock with two free blocks above.
- `net.minecraft.item.ItemEnderEye` — src/item.c:1827 — fills an end portal frame (16 smoke particles, portal detection) or flies towards the stronghold; eyes are now actually consumed.
- `net.minecraft.item.ItemEnderPearl` — src/projectiles.c:1671 — thrown at velocity 1.5 with the 20 tick cooldown; an item on cooldown does nothing when right-clicked.
- `net.minecraft.item.ItemExpBottle` — src/projectiles.c:1674 — thrown at a -20 pitch offset, velocity 0.7.
- `net.minecraft.item.ItemFireball` — src/item.c:1744 — lights fire (or a nether portal) on the clicked face, consumed unless creative.
- `net.minecraft.item.ItemFirework` — src/projectiles.c:1721 — elytra boost and rocket placement exact; the Flight / explosion tooltip (src/item.c:1155) is shown.
- `net.minecraft.item.ItemFireworkCharge` — src/item.c:1075 — the star tooltip (shape, colours, fade, trail, twinkle) is generated, tested and shown.
- `net.minecraft.item.ItemFishFood` — src/item.c:1220 — cod / salmon / clownfish / pufferfish heal and saturation and cooked variants; pufferfish effects in src/potion.c:366.
- `net.minecraft.item.ItemFishingRod` — src/projectiles.c:1677 — cast / retract with bobber damage, lure and luck of the sea; enchantability 1 (src/item.c:622, was 0).
- `net.minecraft.item.ItemFlintAndSteel` — src/item.c:1732 — fire or portal on the clicked face, 1 damage per use.
- `net.minecraft.item.ItemFood` — src/item_use.c:77 — FoodStats.addStats (heal, heal * saturation * 2 capped at the food level), burp, eating particles, 32 tick use; effect chances in src/potion.c:366.
- `net.minecraft.item.ItemGlassBottle` — src/item.c:1982 — water filling and dragon's breath bottling from the dragon's clouds (src/projectiles.c:1659, src/mobs_misc.c:425) work; in creative the bottle count is restored (src/player.c:931) and a single bottle turns into a water bottle, as in vanilla.
- `net.minecraft.item.ItemHangingEntity` — src/mobs_misc.c:2528 — painting and item frame placement on the clicked face.
- `net.minecraft.item.ItemHoe` — src/item.c:1696 — tills grass / grass path / dirt and coarse dirt to dirt, 1 damage; attack speed material + 1 - 4, enchantability 0.
- `net.minecraft.item.ItemKnowledgeBook` — src/item.c:2046 — consumed unless creative, fails without a Recipes list or with an unknown recipe name, otherwise unlocks every listed recipe (was a stub).
- `net.minecraft.item.ItemLead` — src/mobs_misc.c:2510 — right click on any fence ties the player's leashed mobs to it (src/leash.c).
- `net.minecraft.item.ItemLeaves` — src/item.c:876 — metadata damage | 4 (no decay) and the oak/spruce/birch/jungle and acacia/big_oak names.
- `net.minecraft.item.ItemLilyPad` — src/item.c:1967 — ray trace onto still water, places the lily pad above.
- `net.minecraft.item.ItemLingeringPotion` — src/projectiles.c:1676 — throw and cloud exact; the "Lingering Potion of X" name and the 1/4 duration tooltip (src/item.c:1155) are shown.
- `net.minecraft.item.ItemMap` — src/maps.c:474 — map data creation, exploration colouring, decorations, scaling / tracking on craft (tests/test_maps.c).
- `net.minecraft.item.ItemMapBase` — src/maps.h:83 — filled maps update from the inventory tick.
- `net.minecraft.item.ItemMinecart` — src/mobs_misc.c:2516 — all six minecart items place on rails with the ascending-rail offset.
- `net.minecraft.item.ItemMonsterPlacer` — src/mobs_misc.c:2467 — spawning with EntityTag merge exact; the "Spawn Zombie" name (src/item.c:953) is shown.
- `net.minecraft.item.ItemMultiTexture` — src/item.c:115 — every Mapper name table (stone, dirt, planks, saplings, sand, logs, sponge, sandstone, flowers, silverfish, stone bricks, walls, quartz, double plants, prismarine, anvil).
- `net.minecraft.item.ItemNameTag` — src/combat.c:772 — names living entities other than players and makes mobs persistent (entity side).
- `net.minecraft.item.ItemPickaxe` — src/item.c:1294 — harvest levels per block (obsidian 3; diamond / emerald / gold / redstone 2; iron / lapis 1), rock / iron / anvil materials, the 27 effective blocks.
- `net.minecraft.item.ItemPiston` — src/item.c:562 — placement metadata 7.
- `net.minecraft.item.ItemPotion` — src/item_use.c:77 — drinking exact (a full inventory loses the bottle like vanilla); the name and effect / When Applied tooltip (src/item.c:1155) are generated, tested and shown.
- `net.minecraft.item.ItemRecord` — src/item.c:1849 — "C418 - cat" line and RARE colour; onItemUse puts the record into an empty jukebox (copy of the stack), plays event 1010 with the item id, shrinks the stack and counts stat.recordPlayed; checked in a scripted run (/testforblock RecordItem).
- `net.minecraft.item.ItemRedstone` — src/item.c:1757 — places redstone wire where it can stay.
- `net.minecraft.item.ItemSaddle` — src/combat.c:772 — saddles adult unsaddled pigs with the saddle sound (entity side).
- `net.minecraft.item.ItemSeedFood` — src/item.c:1679 — carrot and potato plant on farmland (flag 11) and are food.
- `net.minecraft.item.ItemSeeds` — src/item.c:1679 — wheat, pumpkin, melon and beetroot seeds on farmland, nether wart on soul sand.
- `net.minecraft.item.ItemShield` — src/crafting.c:574 — decoration recipe exact; the "Blue Shield" name and pattern lines are shown.
- `net.minecraft.item.ItemShulkerBox` — src/item.c:632 — sixteen coloured boxes with max stack 1.
- `net.minecraft.item.ItemSign` — src/item.c:1635 — standing sign with 16 rotations or wall sign, opens the editor unless BlockEntityTag was applied.
- `net.minecraft.item.ItemSimpleFoiled` — src/render_glint.c:12 — the nether star always has the glint.
- `net.minecraft.item.ItemSkull` — src/item.c:1659 — placement, rotation, the wither check, "Notch's Head" names and the SkullOwner handling of `onItemUse` (string or compound, see TileEntitySkull in the blocks chapter); `updateItemStackNBT` is a no-op in vanilla (it is handed the item compound, not its tag) and here; test (test_blocks).
- `net.minecraft.item.ItemSlab` — src/item.c:1475 — merging into double slabs from either side, variant match, canPlaceBlockOnSide override.
- `net.minecraft.item.ItemSnow` — src/item.c:1498 — stacking snow layers up to 8 with the collision check.
- `net.minecraft.item.ItemSnowball` — src/projectiles.c:1657 — thrown, stack 16.
- `net.minecraft.item.ItemSoup` — src/item_use.c:77 — 6 / 10 / 6 hunger stews; the held stack becomes one bowl like vanilla (stacked soups no longer hand out extra bowls).
- `net.minecraft.item.ItemSpade` — src/item.c:1712 — grass path from grass (item.shovel.flatten), 12 effective blocks, harvests snow.
- `net.minecraft.item.ItemSpectralArrow` — src/projectiles.c:1588 — spectral arrow entity via the bow.
- `net.minecraft.item.ItemSplashPotion` — src/projectiles.c:1675 — throw exact; name and tooltip shown like ItemPotion.
- `net.minecraft.item.ItemSword` — src/item.c:1269 — 15x on web, 1.5x on plants / vine / coral / leaves / gourd, 2 damage per block with hardness, 1 per hit.
- `net.minecraft.item.ItemTippedArrow` — src/item.c:953 — arrow behaviour exact; the "Arrow of X" name and 1/8 duration tooltip are generated, tested and shown.
- `net.minecraft.item.ItemTool` — src/item.c:1359 — tool materials {level, uses, efficiency, damage, enchantability}, 2 damage per hit, 1 per block with non-zero hardness.
- `net.minecraft.item.crafting.CraftingManager` — src/crafting.c:642 — registration order armordye, bookcloning, mapcloning, mapextending, fireworks, repairitem, tippedarrow, bannerduplicate, banneraddpattern, shielddecoration, shulkerboxcoloring, then JSON; getRecipe by name (src/crafting.c:962).
- `net.minecraft.item.crafting.FurnaceRecipes` — src/crafting.c:719 — every smelting entry (67) and experience value compared line by line with the Java table.
- `net.minecraft.item.crafting.IRecipe` — src/crafting.c:667 — matches / getCraftingResult / getRemainingItems (container items: buckets, dragon's breath bottle; the banner kept by bannerduplicate; the book kept by bookcloning).
- `net.minecraft.item.crafting.Ingredient` — src/crafting.c:178 — item + metadata with the 32767 wildcard and arrays of alternatives.
- `net.minecraft.item.crafting.RecipeBookCloning` — src/maps.c:742 — written book + writable books, generation below 2, the original stays in the grid (tests/test_maps.c).
- `net.minecraft.item.crafting.RecipeFireworks` — src/crafting.c:350 — rockets (Flight, Explosions), stars (Colors, Type, Trail, Flicker) and fade colours; four cases in tests/test_items.c (was missing).
- `net.minecraft.item.crafting.RecipeRepairItem` — src/crafting.c:235 — two identical damageable items plus a 5% bonus; iron pickaxe case tested.
- `net.minecraft.item.crafting.RecipesArmorDyes` — src/crafting.c:297 — leather armour colour mixing with the Java float / int rounding; 0xB02E26 and 0xD78331 checked by hand (was missing).
- `net.minecraft.item.crafting.RecipesBanners` — src/crafting.c:465 — RecipeDuplicatePattern (the patterned banner stays in the grid) and RecipeAddPattern (all 38 BannerPattern shapes / items, 6 pattern limit, item patterns also in a 2x2 grid as in vanilla); tested (was missing).
- `net.minecraft.item.crafting.RecipesMapCloning` — src/maps.c:742 — filled map + empty maps (tests/test_maps.c).
- `net.minecraft.item.crafting.RecipesMapExtending` — src/maps.c:742 — 3x3 paper around a map below scale 4 without mansion / monument markers (tests/test_maps.c).
- `net.minecraft.item.crafting.ShapedRecipes` — src/crafting.c:79 — pattern shrink, key parsing, subtype items need data, mirrored matching (stone axe and its mirror tested).
- `net.minecraft.item.crafting.ShapelessRecipes` — src/crafting.c:208 — first-fit ingredient removal like the Java list walk.
- `net.minecraft.item.crafting.ShieldRecipes` — src/crafting.c:574 — Decoration copies the banner's BlockEntityTag plus Base and refuses decorated shields (was missing).
- `net.minecraft.item.crafting.ShulkerBoxRecipes` — src/crafting.c:602 — ShulkerBoxColoring keeps the box's NBT (its contents) and picks the box by dye damage (was missing).
- `net.minecraft.tileentity.TileEntityLockableLoot` — src/loot.c:446 — fillWithLoot consumes LootTable / LootTableSeed and fills Items; called on open, hopper / dispenser / dropper / comparator access and block break (src/tileentity.c:138), and world generation writes the seeds (src/gen.c:483). An unseeded table draws its seed from the world Random instead of new Random().
- `net.minecraft.world.storage.loot.ILootContainer` — src/loot.c:446 — LootTable / LootTableSeed tile NBT keys.
- `net.minecraft.world.storage.loot.LootEntry` — src/loot.c:318 — weight + quality * luck, floored at 0.
- `net.minecraft.world.storage.loot.LootEntryEmpty` — src/loot.c:287 — empty entries use up a roll and add nothing.
- `net.minecraft.world.storage.loot.LootEntryItem` — src/loot.c:287 — functions with their own conditions in order; stacks above the max size are split.
- `net.minecraft.world.storage.loot.LootEntryTable` — src/loot.c:287 — nested tables; a table already being generated is skipped with the vanilla warning (src/loot.c:331).
- `net.minecraft.world.storage.loot.LootPool` — src/loot.c:331 — conditions, rolls + floor(bonus_rolls * luck), weighted pick with one nextInt(total); igloo chest matched against an independent java.util.Random over 300 seeds.
- `net.minecraft.world.storage.loot.LootTable` — src/loot.c:395 — generateLootForPools and fillInventory (randomized empty slots, splitting of multi-item stacks, Collections.shuffle) (fillInventory was missing).
- `net.minecraft.world.storage.loot.LootTableList` — src/loot.c:14 — built-in table names resolve to assets/minecraft/loot_tables/<name>.json on demand.
- `net.minecraft.world.storage.loot.LootTableManager` — src/loot.c:33 — tables from `<world>/data/loot_tables/<namespace>/<path>.json` first, then the default resources; a name with a period or a missing table is the empty table; one cache per save directory (`loot_set_world_dir`, installed through item_init); test (test_items). Malformed JSON is tolerated where vanilla rejects the table (unknown enchantment names skipped, missing rolls = 1, a bad set_attributes modifier skips the function).
- `net.minecraft.world.storage.loot.RandomValueRange` — src/loot.c:30 — generateInt = getInt(floor(min), floor(max)), generateFloat = nextFloat range.
- `net.minecraft.world.storage.loot.conditions.EntityHasProperty` — src/loot.c:59 — entity_properties with on_fire for this / killer / killer_player.
- `net.minecraft.world.storage.loot.conditions.EntityHasScore` — src/loot.c:121 — entity_scores: every objective must exist, the entity (players by name, others by UUID) must have a score in it within the RandomValueRange; through the integrated server scoreboard (scoreboard.c) (test_commands: a world loot table with a score range).
- `net.minecraft.world.storage.loot.conditions.KilledByPlayer` — src/loot.c:59 — including inverse.
- `net.minecraft.world.storage.loot.conditions.LootCondition` — src/loot.c:86 — all conditions of a list must pass (testAllConditions).
- `net.minecraft.world.storage.loot.conditions.LootConditionManager` — src/loot.c:59 — condition names with and without the minecraft: prefix.
- `net.minecraft.world.storage.loot.conditions.RandomChance` — src/loot.c:59 — one nextFloat.
- `net.minecraft.world.storage.loot.conditions.RandomChanceWithLooting` — src/loot.c:59 — chance + looting level * multiplier.
- `net.minecraft.world.storage.loot.functions.EnchantRandomly` — src/loot.c:208 — random applicable enchantment (any for books) with a random level, books become enchanted books; dungeon books tested (was ignored).
- `net.minecraft.world.storage.loot.functions.EnchantWithLevels` — src/loot.c:235 — the EnchantmentHelper addRandomEnchantment port in src/gui_enchant.c; fishing treasure bows, rods and books are enchanted now (was ignored, which also shifted every later random draw).
- `net.minecraft.world.storage.loot.functions.LootFunction` — src/loot.c:287 — per-function conditions.
- `net.minecraft.world.storage.loot.functions.LootFunctionManager` — src/loot.c:235 — function names with and without the minecraft: prefix.
- `net.minecraft.world.storage.loot.functions.LootingEnchantBonus` — src/loot.c:235 — Math.round(level * count) with the limit.
- `net.minecraft.world.storage.loot.functions.SetAttributes` — src/loot.c:309 — every modifier: its `id` UUID or a fresh random one (off the loot Random), `random.nextInt(slots.length)` (drawn also for a single slot), `amount.generateFloat`, appended by `addAttributeModifier` (Name, Amount, Operation, UUIDMost/Least, AttributeName, Slot); test (test_items, against a java.util.Random reference).
- `net.minecraft.world.storage.loot.functions.SetCount` — src/loot.c:235 — count range.
- `net.minecraft.world.storage.loot.functions.SetDamage` — src/loot.c:235 — floor((1 - f) * maxDamage), only on damageable stacks; fishing treasure durability tested.
- `net.minecraft.world.storage.loot.functions.SetMetadata` — src/loot.c:235 — refused on damageable stacks; fishing/fish checked against java.util.Random over 200 seeds.
- `net.minecraft.world.storage.loot.functions.Smelt` — src/loot.c:235 — furnace result with the original count.
- `net.minecraft.world.storage.loot.properties.EntityOnFire` — src/loot.c:59 — burning test.
- `net.minecraft.world.storage.loot.properties.EntityProperty` — src/loot.c:69 — property objects keyed by name.
- `net.minecraft.world.storage.loot.properties.EntityPropertyManager` — src/loot.c:69 — on_fire is the only property in 1.12.2.
- `net.minecraft.item.ItemWritableBook` — src/maps.c:687 — opens the book editor; the edit is sent as the MC|BEdit / MC|BSign payload, which the server validates and applies (`processCustomPayload`, src/server_play.c), single player included.

## Simplified
- `net.minecraft.client.gui.GuiScreenBook` — src/gui_book.c:596 — editing, signing and reading work; written books resolve text components without selectors or scores (book_resolve, src/gui_book.c:129); a book signed in single player gets the author "Player".
- `net.minecraft.item.ItemCompass` — src/item_props.c:102 — held compasses are exact; compasses in item frames always point at angle 0 because frames are drawn without a holder.
- `net.minecraft.item.ItemShears` — src/item.c:1269 — speeds, harvesting and 1 damage per block exact; shears are registered as a tool, so the tooltip shows "1 Attack Damage" / "4 Attack Speed" lines (src/gui.c:816) that vanilla's ItemShears does not have.
- `net.minecraft.item.ItemStack` — src/item.c:815 — NBT load/save, damage with Unbreaking (armour skips 60%), Unbreakable, merging and the break sound / particles are exact; `getAttributeModifiers` (src/item.c:763: the AttributeModifiers list filtered by Slot, else the item's weapon / armour modifiers with their fixed UUIDs) feeds the entity's attributes (src/entity_living.c:93) with all three operations; CanDestroy and CanPlaceOn are honoured in adventure mode at the positions each item passes to `canPlayerEdit` (src/item.c:1484, src/player.c, src/mobs_misc.c); test (test_items, test_blocks). Unbreaking rolls use the world Random instead of the entity's; numeric ids are accepted on load; the tooltip's attribute lines still come from the item table (gui.c).
- `net.minecraft.item.ItemWrittenBook` — src/maps.c:846 — title as display name, generation tooltip, copy tiers; resolveContents does not evaluate selectors or scores.
- `net.minecraft.item.crafting.CraftingManager.parseJsonRecipes` — src/crafting.c:169 — recipes load in the jar's listing order instead of Files.walk order; only recipes with overlapping inputs could resolve differently; the doLimitedCrafting game rule is not applied.
- `net.minecraft.item.crafting.RecipeTippedArrow` — src/crafting.c:438 — 8 arrows around a lingering potion in a 3x3 grid give 8 tipped arrows with its Potion (was missing); the Potion string and CustomPotionEffects are copied as stored instead of being normalised and re-serialized, which a save file could show.
- `net.minecraft.world.storage.loot.LootContext` — src/loot.c:331 — luck, looted entity, killer and killer player; entity_scores reads the integrated server scoreboard instead of a world reference.
- `net.minecraft.world.storage.loot.functions.SetNBT` — src/loot.c:235 — NBTTagCompound.merge is recursive now; the SNBT parser is minimal (no typed arrays such as [I;1,2]), enough for the two vanilla uses.

## Missing

## Verified by
- tests/test_items.c (54 checks): item table values for 57 items, enchantability and food values; JSON shaped (incl.
  mirrored) and shapeless recipes; every dynamic recipe with hand-computed results and negative cases (armour dye
  0xB02E26 / 0xD78331, rockets, stars, fade colours, tipped arrows, banner duplicate with the remaining banner, banner
  patterns by shape and by item in a 2x2 grid, shield decoration, shulker colouring, repair); the loot tables
  gameplay/fishing/fish (200 seeds) and chests/igloo_chest (300 seeds, including the number of random draws) against an
  independent java.util.Random anchored on `new Random(42).nextInt() == -1170105035`; enchant_with_levels on fishing
  treasure, enchant_randomly on dungeon books, fillInventory invariants and loot_fill_tile; display names, rarity and
  tooltips against the en_us language file.
- tests/test_maps.c (38 checks): map colours, map updates, map NBT, empty map use, map cloning / extending, book cloning
  and book NBT.
- Scripted run (`--new-world itemtest1 777`, script tests/scripts/items1.txt): a water bucket used on the ground places
  water and turns into an empty bucket, and right-clicking an iron chestplate in the hotbar equips it
  (screenshots).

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
rods, fireworks) are dispatched to the entity system (src/mobs_misc.c:3041, src/projectiles.c:1970); only their item half
is judged here. Names, rarity and tooltip lines come from src/item.c (item_display_name, item_rarity_code,
item_add_information) and are assembled into the tooltip by src/gui.c (GUI chapter).

## Exact
- `net.minecraft.advancements.critereon.ConsumeItemTrigger` — src/item_use.c:154 — fired from the onItemUseFinish of ItemFood and ItemBucketMilk before their shrink(1) and of ItemPotion after it, so the last potion of a stack is seen emptied and an `item`-conditioned criterion does not match it while a `potion` one, read from the tag the emptied stack keeps, does (test_advancements).
- `net.minecraft.advancements.critereon.ItemPredicate` — src/advancements.c:245 — item, data, count, durability, nbt, enchantments and potion; a stack shrink() emptied answers as vanilla's does (getItem() air, count 0, not damageable) while its metadata, tag, enchantments and potion are still its own (test_advancements).
- `net.minecraft.advancements.critereon.PlacedBlockTrigger` — src/item.c:1677 — fired inside the item classes vanilla fires it from (ItemBlock, ItemBlockSpecial, ItemSlab after its shrink, ItemSnow with the clicked position, ItemBed, ItemSign, ItemBanner, ItemSkull, ItemSeeds, ItemRedstone, ItemFlintAndSteel, ItemBucket, ItemLilyPad) with the stack as it is then (test_advancements).
- `net.minecraft.client.gui.GuiScreenBook` — src/gui_book.c:852 — editing, signing and reading; the signing screen and a book signed without a server use the player's own name (`editingPlayer.getName()`), a server-signed one the profile name. With a right-to-left font (getBidiFlag) the editing cursor is a plain "_". [forgegui5] buttonList as initGui fills it - sign 3, done 0, finalize 5, cancel 4 (or done 0 alone), then the NextPageButtons 1 and 2 (23 x 13 at (width - 192) / 2 + 120 and + 38, 156), drawn as NextPageButton - every one in the list the mods see and pressed in GuiScreen.mouseClicked's loop (ActionPerformedEvent Pre / Post, setButton, the mods' after them); updateButtons sets the fields' buttons by identity (a mod may move them or change their ids), so one press acts on each button its loop finds, as vanilla's: Sign then the Finalize it shows (with a title kept from an earlier signing) signs the book. Done is displayGuiScreen(null) then sendBookToServer(false), vanilla's order (the screen lives until the press is over). A signed book's page is kept as its components (cachedComponents, src/gui_book.c:490): a valid book's page through jsonToComponent (src/net_protocol.c net_text_components: the components as ITextComponent's iterator yields them - a TextComponentTranslation's children, empty ones too - each with Style.getFormattingCode and its click / hover events, inherited) and GuiUtilRenderComponents.splitText(component, 116, font, true, true) (src/gui_book.c:352: a newline ends the line, a component that does not fit cut at its last space with that space dropped, moved whole when it has none and the line is not empty, the rest a component of its own; each piece's text its style's code and its text), drawn as each line's getUnformattedText (so a component whose style has no code goes on in the codes of the one before it, as vanilla's does), at most 14 lines; an invalid tag is the one "* Invalid book tag *" line, a page that is not a component's JSON drawSplitString of its raw text. getClickedComponentAt (src/gui_book.c:520) - the line under the pointer (one past the drawn ones too, as vanilla's bound allows), the first piece whose summed widths pass x - drives handleComponentHover after the lines and before the buttons (show_text, show_item, show_entity: src/gui_chat.c gui_component_hover) and mouseClicked: a left press on a piece whose handleComponentClick (src/gui_book.c:573) is used returns before super.mouseClicked (game.c screen_press_consumed: no button of the list, nor a mod's, is pressed) - no click event: not used; CHANGE_PAGE turns to that page (Integer.parseInt - 1, another page of the book: updateButtons), else not used; the rest GuiScreen.handleComponentClick (src/gui_chat.c gui_component_click: OPEN_URL with Web Links on, through GuiConfirmOpenLink with Prompt on Links, whose answer shows the book again at its page; OPEN_FILE; SUGGEST_COMMAND GuiScreen.setText, nothing; RUN_COMMAND sendChatMessage(value, false)), a RUN_COMMAND used closing the book (test_gui test_book_components).
- `net.minecraft.client.renderer.RenderItem` (renderEffect) — src/render_glint.c:64 — the glint blended with GL_SRC_COLOR, GL_ONE and colour 0x8040CC (armour 0.38, 0.19, 0.608) on drivers with OpenGL 1.4 or GL_NV_blend_square; GL 1.1 draws the squared texture and colour with GL_ONE, GL_ONE, which differs only where the blurred texture interpolates between texels.
- `net.minecraft.entity.item.EntityItemFrame` (maps) — src/maps.c:785 — removeFrameFromMap on a creative break and for the dropped copy; EntityTrackerEntry's every-tenth-update framed-map pass (src/server_progress.c, sv_frame_maps) updates MapData for every player of the world and adds the green `frame-<id>` marker.
- `net.minecraft.inventory.SlotFurnaceOutput` — src/crafting.c:1516 — onCrafting: stat.craftItem, then floor(n * xp) plus the fraction's chance by Math.random as EntityXPOrb.getXPSplit orbs at the player (server side only).
- `net.minecraft.item.EnumAction` — src/item.c:1666 — use actions none/eat/drink/block/bow and the 32 / 72000 tick use durations of ItemFood, ItemPotion, ItemBucketMilk, ItemShield and ItemBow.
- `net.minecraft.item.EnumDyeColor` — src/item.c:111 — meta and dye-damage orders, translation keys and colour values (src/crafting.c DYE_COLOR_VALUE); armour-dye results checked by hand in tests/test_items.c.
- `net.minecraft.item.EnumRarity` — src/item.c:1436 — item_rarity_code gives the vanilla colour per stack (enchanted RARE, golden apple RARE / EPIC, stored enchantments UNCOMMON, records RARE) and src/gui.c colours the tooltip title with it; tested.
- `net.minecraft.item.IItemPropertyGetter` — src/item_props.c:57 — damaged/damage/lefthanded/cooldown and the bow pull/pulling, shield blocking, elytra broken, fishing rod cast, compass angle and clock time model overrides; lefthanded follows the Main Hand option for the local player and the metadata for others; the getters see an EntityLivingBase or null, a framed stack its frame.
- `net.minecraft.item.Item` — src/item.c:632 — registry (411 names in vanilla order), stack sizes, durability and subtypes are exact (57 items tested); the getItemStackDisplayName overrides (item_display_name, src/item.c:1362) are used by the GUI; the CooldownTracker is in src/combat.c:765. `Item.rayTrace` (src/glue.c:80) reaches five blocks from the eyes in every game mode (the 4.5 of survival is only the client's block selection) and, without liquids, passes through blocks that have no collision box (rayTraceBlocks(start, end, useLiquids, !useLiquids, false)); buckets, bottles, lily pads, spawn eggs and the eye of ender aim with it.
- `net.minecraft.item.ItemAir` — src/item.c:147 — id 0 registered as the item of air; empty stacks resolve to it.
- `net.minecraft.item.ItemAnvilBlock` — src/item.c:569 — placement metadata is the damage shifted left by 2, and the intact / slightlyDamaged / veryDamaged names.
- `net.minecraft.item.ItemAppleGold` — src/item.c:417 — 4 hunger, 1.2 saturation, always edible, subtypes; RARE / EPIC rarity (src/item.c:1436); effects in src/potion.c:568, glint in src/render_glint.c:14.
- `net.minecraft.item.ItemArmor` — src/item.c:2566 — material table (durability factor x {13,15,16,11}, reduction, enchantability, toughness) exact; right click equips into an empty armour slot with the material's equip sound; in creative the held piece stays in the hand (PlayerInteractionManager.processRightClick restore, src/player.c:1440).
- `net.minecraft.item.ItemArmorStand` — src/mobs_misc.c:3214 — placement on the clicked face (entity half ported with the entity system); max stack 16.
- `net.minecraft.item.ItemArrow` — src/item.c:2558 — arrow, spectral and tipped arrows count as bow ammo; the arrow entity is created in src/projectiles.c.
- `net.minecraft.item.ItemAxe` — src/item.c:1701 — ATTACK_DAMAGES {6,8,8,8,6} / ATTACK_SPEEDS {-3.2,-3.2,-3.1,-3.0,-3.0}, the 11 effective blocks and full speed on wood / plants / vine material.
- `net.minecraft.item.ItemBanner` — src/item.c:2123 — standing / wall placement, the coloured name ("Blue Banner", src/item.c:1362) and up to six pattern lines, shown in the tooltip.
- `net.minecraft.item.ItemBed` — src/item.c:2089 — two-block placement facing the player, top-solid check below both halves, bed colour copied into both tile entities.
- `net.minecraft.item.ItemBlock` — src/item.c:1915 — replaceable-block retarget, World.mayPlace with entity collision, getStateForPlacement, setTileEntityNBT (BlockEntityTag) and the place sound at (volume+1)/2, pitch*0.8.
- `net.minecraft.item.ItemBlockSpecial` — src/item.c:2028 — string, reeds, cake, repeater, comparator, brewing stand, cauldron and flower pot place their block.
- `net.minecraft.item.ItemBoat` — src/projectiles.c:2071 — 5 block reach ray trace, entity overlap veto, water offset -0.12, collision check before spawning.
- `net.minecraft.item.ItemBook` — src/item.c:632 — enchantability 1 (was 0; the enchanting table carried a local workaround); an enchanted book comes out of the table.
- `net.minecraft.item.ItemBow` — src/item.c:2637 — right click only starts drawing in creative or with an arrow in the off hand, main hand or inventory (it always drew before); enchantability 1; release in src/projectiles.c:1896.
- `net.minecraft.item.ItemBucket` — src/item.c:2470 — fill from still water/lava, place the contained liquid (nether evaporation with smoke), creative keeps the bucket; the right-click hook now works on the real held stack (buckets never emptied or filled before), checked in-game.
- `net.minecraft.item.ItemBucket.tryPlaceContainedLiquid` (vaporising water) — src/item.c, src/dispense.c — the eight large smokes take Math.random offsets, not World.rand, on the player's and the dispenser's path alike.
- `net.minecraft.item.ItemBucketMilk` — src/item_use.c:122 — clears effects; the bucket is returned only when the stack is used up (no extra bucket for stacked milk, as vanilla).
- `net.minecraft.item.ItemCarrotOnAStick` — src/item.c:2582 — while riding a pig with at least 7 durability left: boosts the pig, takes 7 damage and turns into a fishing rod keeping the tag when it breaks (pig boosting was never triggered before).
- `net.minecraft.item.ItemChorusFruit` — src/potion.c:594 — up to 16 teleport attempts with the teleport sound at both ends and the 20 tick cooldown (src/potion.c:608).
- `net.minecraft.item.ItemClock` — src/item_props.c:134 — celestial angle in the overworld, random elsewhere, with the 0.9 damped wobble.
- `net.minecraft.item.ItemCloth` — src/item.c:1281 — wool, carpet, stained glass/pane/clay, concrete and powder use damage as metadata and colour names.
- `net.minecraft.item.ItemCoal` — src/item.c:1281 — coal / charcoal names by damage.
- `net.minecraft.item.ItemColored` — src/item.c:1281 — grass, vine, tall grass (shrub / grass / fern names).
- `net.minecraft.item.ItemCompass` — src/item_props.c:104 — held compasses with the wobble; in an item frame the frame's facing (`getFrameRotation`, no wobble); a dropped compass reads 0; Math.random outside the overworld (tests: scripted).
- `net.minecraft.item.ItemDoor` — src/item.c:2068 — hinge side from the hit position and neighbouring doors / solid blocks, powered state, both halves.
- `net.minecraft.item.ItemDye` — src/item.c:2263 — bone meal on growables, cocoa on jungle logs, reversed colour names; sheep dyeing is the entity interaction in src/combat.c:1069.
- `net.minecraft.item.ItemEgg` — src/projectiles.c:1985 — thrown at velocity 1.5, stack 16.
- `net.minecraft.item.ItemElytra` — src/item.c:2566 — 432 durability, broken property at damage >= 431; right click equips into an empty chest slot with item.armor.equip_elytra; the creative restore (src/player.c:1440) keeps it in the hand.
- `net.minecraft.item.ItemEmptyMap` — src/maps.c:924 — creates a scale 0 tracking map at the player (tests/test_maps.c); in creative the empty-map count is restored (src/player.c:1440), and a single empty map becomes the new map, as in vanilla.
- `net.minecraft.item.ItemEnchantedBook` — src/item.c:1436 — max stack 1, glint, UNCOMMON when it stores enchantments; loot and fishing now produce real enchanted books.
- `net.minecraft.item.ItemEndCrystal` — src/mobs_misc.c:3238 — placement on obsidian / bedrock with two free blocks above.
- `net.minecraft.item.ItemEnderEye` — src/item.c:2342 — fills an end portal frame (16 smoke particles, portal detection) or flies towards the stronghold; eyes are now actually consumed. The frame's sixteen smokes come from Item.itemRand, not World.rand, and show nothing (ServerWorldEventHandler).
- `net.minecraft.item.ItemEnderPearl` — src/projectiles.c:1998 — thrown at velocity 1.5 with the 20 tick cooldown; an item on cooldown does nothing when right-clicked.
- `net.minecraft.item.ItemExpBottle` — src/projectiles.c:2002 — thrown at a -20 pitch offset, velocity 0.7.
- `net.minecraft.item.ItemFireball` — src/item.c:2239 — lights fire (or a nether portal) on the clicked face, consumed unless creative.
- `net.minecraft.item.ItemFirework` — src/projectiles.c:2052 — elytra boost and rocket placement exact; the Flight / explosion tooltip (src/item.c:1577) is shown.
- `net.minecraft.item.ItemFireworkCharge` — src/item.c:1489 — the star tooltip (shape, colours, fade, trail, twinkle) is generated, tested and shown.
- `net.minecraft.item.ItemFishFood` — src/item.c:1645 — cod / salmon / clownfish / pufferfish heal and saturation and cooked variants; pufferfish effects in src/potion.c:568.
- `net.minecraft.item.ItemFishingRod` — src/projectiles.c:2005 — cast / retract with bobber damage, lure and luck of the sea; enchantability 1 (src/item.c:632, was 0).
- `net.minecraft.item.ItemFlintAndSteel` — src/item.c:2226 — fire or portal on the clicked face, 1 damage per use.
- `net.minecraft.item.ItemFood` — src/item_use.c:122 — FoodStats.addStats (heal, heal * saturation * 2 capped at the food level), burp, eating particles, 32 tick use; effect chances in src/potion.c:568.
- `net.minecraft.item.ItemGlassBottle` — src/item.c:2543 — water filling and dragon's breath bottling from the dragon's clouds (src/projectiles.c:1986, src/mobs_misc.c:460) work; in creative the bottle count is restored (src/player.c:1440) and a single bottle turns into a water bottle, as in vanilla.
- `net.minecraft.item.ItemHangingEntity` — src/mobs_misc.c:3122 — painting and item frame placement on the clicked face.
- `net.minecraft.item.ItemHoe` — src/item.c:2186 — tills grass / grass path / dirt and coarse dirt to dirt, 1 damage; attack speed material + 1 - 4, enchantability 0.
- `net.minecraft.item.ItemKnowledgeBook` — src/item.c:2610 — consumed unless creative, fails without a Recipes list or with an unknown recipe name, otherwise unlocks every listed recipe (was a stub).
- `net.minecraft.item.ItemLead` — src/mobs_misc.c:3104 — right click on any fence ties the player's leashed mobs to it (src/leash.c).
- `net.minecraft.item.ItemLeaves` — src/item.c:1281 — metadata damage | 4 (no decay) and the oak/spruce/birch/jungle and acacia/big_oak names.
- `net.minecraft.item.ItemLilyPad` — src/item.c:2525 — ray trace onto still water, places the lily pad above.
- `net.minecraft.item.ItemLingeringPotion` — src/projectiles.c:2004 — throw and cloud exact; the "Lingering Potion of X" name and the 1/4 duration tooltip (src/item.c:1577) are shown.
- `net.minecraft.item.ItemMap` — src/maps.c:668 — map data creation, exploration colouring through World.getChunk (a server world loads or generates what the map reaches), MapData.updateVisiblePlayers over every MapInfo in playersArrayList order, decorations, onCreated (map_scale_direction, map_tracking_position) when a crafted map is taken (src/maps.c:837) (test_maps).
- `net.minecraft.item.ItemMapBase` — src/maps.h:97 — filled maps update from the inventory tick (ItemMap.onUpdate).
- `net.minecraft.item.ItemMinecart` — src/mobs_misc.c:3110 — all six minecart items place on rails with the ascending-rail offset.
- `net.minecraft.item.ItemMonsterPlacer` — src/mobs_misc.c:3036 — spawning with EntityTag merge exact; onItemUse on a mob spawner (after canPlayerEdit) is `MobSpawnerBaseLogic.setEntityId` with the egg's id as a ResourceLocation - written into spawnData's compound alone, which is one of SpawnPotentials' entries after a resetTimer, an object of its own after a read from NBT (the next resetTimer picks a potential again) and the only potential of a spawner never read (src/tile_tick.c:1080) - the egg used up and the tile sent to clients (src/mobs_misc.c:3073); onItemRightClick spawns the mob in the middle of a water or lava block the ray hits (src/mobs_misc.c:3103; PASS on a client and for no liquid, FAIL outside the border or where the player may not edit); an egg naming nothing still succeeds and is kept; the "Spawn Zombie" name (src/item.c:1362) is shown (test_advancements).
- `net.minecraft.item.ItemMultiTexture` — src/item.c:122 — every Mapper name table (stone, dirt, planks, saplings, sand, logs, sponge, sandstone, flowers, silverfish, stone bricks, walls, quartz, double plants, prismarine, anvil).
- `net.minecraft.item.ItemNameTag` — src/combat.c:1069 — names living entities other than players and makes mobs persistent (entity side).
- `net.minecraft.item.ItemPickaxe` — src/item.c:1726 — harvest levels per block (obsidian 3; diamond / emerald / gold / redstone 2; iron / lapis 1), rock / iron / anvil materials, the 27 effective blocks.
- `net.minecraft.item.ItemPiston` — src/item.c:569 — placement metadata 7.
- `net.minecraft.item.ItemPotion` — src/item_use.c:122 — drinking exact (a full inventory loses the bottle like vanilla, consume_item after the shrink); the name and effect / When Applied tooltip (src/item.c:1577) are generated, tested and shown.
- `net.minecraft.item.ItemRecord` — src/item.c:2373 — "C418 - cat" line and RARE colour; onItemUse puts the record into an empty jukebox (copy of the stack), plays event 1010 with the item id, shrinks the stack and counts stat.recordPlayed; checked in a scripted run (/testforblock RecordItem).
- `net.minecraft.item.ItemRedstone` — src/item.c:2252 — places redstone wire where it can stay.
- `net.minecraft.item.ItemSaddle` — src/combat.c:1069 — saddles adult unsaddled pigs with the saddle sound (entity side).
- `net.minecraft.item.ItemSeedFood` — src/item.c:2168 — carrot and potato plant on farmland (flag 11) and are food.
- `net.minecraft.item.ItemSeeds` — src/item.c:2168 — wheat, pumpkin, melon and beetroot seeds on farmland, nether wart on soul sand.
- `net.minecraft.item.ItemShears` — src/item.c:1573 — speeds, harvesting, 1 damage per block on the server, the use statistic for leaves / web / grass / vine / tripwire / wool; no attribute lines (getAttributeModifiers is empty) (test).
- `net.minecraft.item.ItemShield` — src/crafting.c:1300 — decoration recipe exact; the "Blue Shield" name and pattern lines are shown.
- `net.minecraft.item.ItemShulkerBox` — src/item.c:646 — sixteen coloured boxes with max stack 1.
- `net.minecraft.item.ItemSign` — src/item.c:2123 — standing sign with 16 rotations or wall sign, opens the editor unless BlockEntityTag was applied.
- `net.minecraft.item.ItemSimpleFoiled` — src/render_glint.c:14 — the nether star always has the glint.
- `net.minecraft.item.ItemSkull` — src/item.c:2148 — placement, rotation, the wither check, "Notch's Head" names and the SkullOwner handling of `onItemUse` (string or compound, see TileEntitySkull in the blocks chapter); `updateItemStackNBT` is a no-op in vanilla (it is handed the item compound, not its tag) and here; test (test_blocks).
- `net.minecraft.item.ItemSlab` — src/item.c:1957 — merging into double slabs from either side, variant match, canPlaceBlockOnSide override.
- `net.minecraft.item.ItemSnow` — src/item.c:1980 — stacking snow layers up to 8 with the collision check.
- `net.minecraft.item.ItemSnowball` — src/projectiles.c:1984 — thrown, stack 16.
- `net.minecraft.item.ItemSoup` — src/item_use.c:122 — 6 / 10 / 6 hunger stews; the held stack becomes one bowl like vanilla (stacked soups no longer hand out extra bowls).
- `net.minecraft.item.ItemSpade` — src/item.c:2206 — grass path from grass (item.shovel.flatten), 12 effective blocks, harvests snow.
- `net.minecraft.item.ItemSpectralArrow` — src/projectiles.c:1896 — spectral arrow entity via the bow.
- `net.minecraft.item.ItemSplashPotion` — src/projectiles.c:2003 — throw exact; name and tooltip shown like ItemPotion.
- `net.minecraft.item.ItemStack` — src/item.c:1544 — NBT load/save, damageItem with Unbreaking from the holder's own Random (armour skips 60%), Unbreakable, the break effect, stat.breakItem, onBlockDestroyed / hitEntity per item class with their stat.useItem, onItemUse's stat.useItem for `this.item` when the item answered SUCCESS - in creative too, a mod's item included (src/player.c:1584), merging; getAttributeModifiers (src/item.c:861) in HashMultimap order feeds the entity's attributes and the tooltip's modifier lines (base values, Sharpness, reference-compared weapon UUIDs, plus / take / equals keys for all three operations, src/gui.c:980); CanDestroy / CanPlaceOn in adventure mode; the active item compared by identity (`ItemStack.uid`, src/item_use.c:156) (tests: test_items, test_blocks).
- `net.minecraft.item.ItemSword` — src/item.c:1701 — 15x on web, 1.5x on plants / vine / coral / leaves / gourd, 2 damage per block with hardness, 1 per hit.
- `net.minecraft.item.ItemTippedArrow` — src/item.c:1362 — arrow behaviour exact; the "Arrow of X" name and 1/8 duration tooltip are generated, tested and shown.
- `net.minecraft.item.ItemTool` — src/item.c:1806 — tool materials {level, uses, efficiency, damage, enchantability}, 2 damage per hit, 1 per block with non-zero hardness.
- `net.minecraft.item.ItemWritableBook` — src/maps.c:924 — opens the book editor; the edit is sent as the MC|BEdit / MC|BSign payload, which the server validates and applies (`processCustomPayload`, src/server_play.c), single player included.
- `net.minecraft.item.ItemWrittenBook` — src/maps.c:923 — title as display name, generation tooltip, copy tiers; onItemRightClick on the server resolves the pages (fromJsonLenient, processComponent with the player, componentToJson with Gson's HTML-safe escapes, src/commands.c:4021), sends the slot and MC|BOpen, which opens the screen (test_maps, scripted).
- `net.minecraft.item.crafting.CraftingManager` — src/crafting.c:1372 — registration order armordye, bookcloning, mapcloning, mapextending, fireworks, repairitem, tippedarrow, bannerduplicate, banneraddpattern, shielddecoration, shulkerboxcoloring, then JSON; getRecipe by name (src/crafting.c:1846).
- `net.minecraft.item.crafting.CraftingManager.parseJsonRecipes` — src/crafting.c:178 — recipes in JDK 8 ZipFileSystem's reversed directory order (the REGISTRY ids vanilla clients use); doLimitedCrafting withholds a non-dynamic recipe the player's book lacks on the server's grids, the 2x2 inventory grid's and the crafting table's alike (src/server_window.c:418, through slotChangedCraftingGrid after a take and a recipe placement too); a client's container computes no result at all (`Container.slotChangedCraftingGrid` returns on a remote world, src/gui_inventory.c:583) - the result shown is the one the server's `SPacketSetSlot` sends every time the grid changes, so the client never needs to know the rule, as vanilla's never does (test_gui, test_server, test_advancements); the recipe unlocked by crafting is the one used (SlotCrafting.onCrafting).
- `net.minecraft.item.crafting.FurnaceRecipes` — src/crafting.c:1484 — every smelting entry (67) and experience value compared line by line with the Java table.
- `net.minecraft.item.crafting.IRecipe` — src/crafting.c:1413 — matches / getCraftingResult / getRemainingItems (container items: buckets, dragon's breath bottle; the banner kept by bannerduplicate; the book kept by bookcloning).
- `net.minecraft.item.crafting.Ingredient` — src/crafting.c:204 — item + metadata with the 32767 wildcard and arrays of alternatives.
- `net.minecraft.item.crafting.RecipeBookCloning` — src/maps.c:993 — written book + writable books, generation below 2, the original stays in the grid (tests/test_maps.c).
- `net.minecraft.item.crafting.RecipeFireworks` — src/crafting.c:1057 — rockets (Flight, Explosions), stars (Colors, Type, Trail, Flicker) and fade colours; four cases in tests/test_items.c (was missing).
- `net.minecraft.item.crafting.RecipeRepairItem` — src/crafting.c:942 — two identical damageable items plus a 5% bonus; iron pickaxe case tested.
- `net.minecraft.item.crafting.RecipeTippedArrow` — src/crafting.c:1143 — 8 arrows around a lingering potion; the Potion through PotionType's registry (lower-cased, unknown names dropped) and CustomPotionEffects re-serialized by readCustomPotionEffectFromNBT / writeCustomPotionEffectToNBT (test).
- `net.minecraft.item.crafting.RecipesArmorDyes` — src/crafting.c:1004 — leather armour colour mixing with the Java float / int rounding; 0xB02E26 and 0xD78331 checked by hand (was missing).
- `net.minecraft.item.crafting.RecipesBanners` — src/crafting.c:1191 — RecipeDuplicatePattern (the patterned banner stays in the grid) and RecipeAddPattern (all 38 BannerPattern shapes / items, 6 pattern limit, item patterns also in a 2x2 grid as in vanilla); tested (was missing).
- `net.minecraft.item.crafting.RecipesMapCloning` — src/maps.c:993 — filled map + empty maps (tests/test_maps.c).
- `net.minecraft.item.crafting.RecipesMapExtending` — src/maps.c:993 — 3x3 paper around a map below scale 4 without mansion / monument markers (tests/test_maps.c).
- `net.minecraft.item.crafting.ShapedRecipes` — src/crafting.c:90 — pattern shrink, key parsing, subtype items need data, mirrored matching (stone axe and its mirror tested).
- `net.minecraft.item.crafting.ShapelessRecipes` — src/crafting.c:915 — first-fit ingredient removal like the Java list walk.
- `net.minecraft.item.crafting.ShieldRecipes` — src/crafting.c:1300 — Decoration copies the banner's BlockEntityTag plus Base and refuses decorated shields (was missing).
- `net.minecraft.item.crafting.ShulkerBoxRecipes` — src/crafting.c:1328 — ShulkerBoxColoring keeps the box's NBT (its contents) and picks the box by dye damage (was missing).
- `net.minecraft.stats.StatList.getObjectUseStats` — src/stats.c:352 — stat.useItem is added where vanilla adds it and nowhere else: `ItemStack.onItemUse` on SUCCESS; on a right click in the air ItemSnowball / ItemEgg / ItemEnderPearl / ItemExpBottle / ItemSplashPotion / ItemLingeringPotion after the throw (src/projectiles.c:1916), ItemFishingRod on a cast only, ItemBoat on a placed boat, ItemGlassBottle on filling (water or dragon's breath), ItemBucket for the empty bucket that fills and the full one that empties (src/item.c:2375), ItemLilyPad, ItemEnderEye for a launched eye, ItemKnowledgeBook after the unlock, ItemCarrotOnAStick when it does not boost a pig (its PASS), ItemEmptyMap only when maps are left over (the last one returns the new map first, src/maps.c:924), the writable and written books, ItemMonsterPlacer into a liquid; ItemBow when a shot leaves (src/projectiles.c:1858); ItemFood, ItemPotion and ItemBucketMilk in onItemUseFinish (src/item_use.c:122, which a shield or bow held for 72000 ticks never reaches); the totem in EntityLivingBase. A client's world counts nothing (EntityPlayerSP.addStat) (test_advancements: 20 cases).
- `net.minecraft.tileentity.TileEntityLockableLoot` — src/loot.c:864 — fillWithLoot consumes LootTable / LootTableSeed and fills Items; called on open, hopper / dispenser / dropper / comparator access and block break (src/tileentity.c:424), and world generation writes the seeds (src/gen.c:757). An unseeded table draws its seed from the world Random instead of new Random().
- `net.minecraft.world.storage.loot.ILootContainer` — src/loot.c:864 — LootTable / LootTableSeed tile NBT keys.
- `net.minecraft.world.storage.loot.LootContext` — src/loot.c:434 — luck, looted entity, killer and killer player; entity_scores reads the server scoreboard.
- `net.minecraft.world.storage.loot.LootEntry` — src/loot.c:733 — weight + quality * luck, floored at 0.
- `net.minecraft.world.storage.loot.LootEntryEmpty` — src/loot.c:700 — empty entries use up a roll and add nothing.
- `net.minecraft.world.storage.loot.LootEntryItem` — src/loot.c:700 — functions with their own conditions in order; stacks above the max size are split.
- `net.minecraft.world.storage.loot.LootEntryTable` — src/loot.c:700 — nested tables; a table already being generated is skipped with the vanilla warning (src/loot.c:746).
- `net.minecraft.world.storage.loot.LootPool` — src/loot.c:746 — conditions, rolls + floor(bonus_rolls * luck), weighted pick with one nextInt(total); igloo chest matched against an independent java.util.Random over 300 seeds.
- `net.minecraft.world.storage.loot.LootTable` — src/loot.c:813 — generateLootForPools and fillInventory (randomized empty slots, splitting of multi-item stacks, Collections.shuffle) (fillInventory was missing).
- `net.minecraft.world.storage.loot.LootTableList` — src/loot.c:363 — built-in table names resolve to assets/minecraft/loot_tables/<name>.json on demand.
- `net.minecraft.world.storage.loot.LootTableManager` — src/loot.c:363 — tables from `<world>/data/loot_tables/<namespace>/<path>.json` first, then the default resources; a name with a period or a missing table is the empty table; one cache per save directory (`loot_set_world_dir`, installed through item_init); test (test_items). Malformed JSON is tolerated where vanilla rejects the table (unknown enchantment names skipped, missing rolls = 1, a bad set_attributes modifier skips the function).
- `net.minecraft.world.storage.loot.RandomValueRange` — src/loot.c:427 — generateInt = getInt(floor(min), floor(max)), generateFloat = nextFloat range.
- `net.minecraft.world.storage.loot.conditions.EntityHasProperty` — src/loot.c:456 — entity_properties with on_fire for this / killer / killer_player.
- `net.minecraft.world.storage.loot.conditions.EntityHasScore` — src/loot.c:485 — entity_scores: every objective must exist, the entity (players by name, others by UUID) must have a score in it within the RandomValueRange; through the integrated server scoreboard (scoreboard.c) (test_commands: a world loot table with a score range).
- `net.minecraft.world.storage.loot.conditions.KilledByPlayer` — src/loot.c:456 — including inverse.
- `net.minecraft.world.storage.loot.conditions.LootCondition` — src/loot.c:506 — all conditions of a list must pass (testAllConditions).
- `net.minecraft.world.storage.loot.conditions.LootConditionManager` — src/loot.c:456 — condition names with and without the minecraft: prefix.
- `net.minecraft.world.storage.loot.conditions.RandomChance` — src/loot.c:456 — one nextFloat.
- `net.minecraft.world.storage.loot.conditions.RandomChanceWithLooting` — src/loot.c:456 — chance + looting level * multiplier.
- `net.minecraft.world.storage.loot.functions.EnchantRandomly` — src/loot.c:545 — random applicable enchantment (any for books) with a random level, books become enchanted books; dungeon books tested (was ignored).
- `net.minecraft.world.storage.loot.functions.EnchantWithLevels` — src/loot.c:642 — the EnchantmentHelper addRandomEnchantment port in src/gui_enchant.c; fishing treasure bows, rods and books are enchanted now (was ignored, which also shifted every later random draw).
- `net.minecraft.world.storage.loot.functions.LootFunction` — src/loot.c:700 — per-function conditions.
- `net.minecraft.world.storage.loot.functions.LootFunctionManager` — src/loot.c:642 — function names with and without the minecraft: prefix.
- `net.minecraft.world.storage.loot.functions.LootingEnchantBonus` — src/loot.c:642 — Math.round(level * count) with the limit.
- `net.minecraft.world.storage.loot.functions.SetAttributes` — src/loot.c:599 — every modifier: its `id` UUID or a fresh random one (off the loot Random), `random.nextInt(slots.length)` (drawn also for a single slot), `amount.generateFloat`, appended by `addAttributeModifier` (Name, Amount, Operation, UUIDMost/Least, AttributeName, Slot); test (test_items, against a java.util.Random reference).
- `net.minecraft.world.storage.loot.functions.SetCount` — src/loot.c:642 — count range.
- `net.minecraft.world.storage.loot.functions.SetDamage` — src/loot.c:642 — floor((1 - f) * maxDamage), only on damageable stacks; fishing treasure durability tested.
- `net.minecraft.world.storage.loot.functions.SetMetadata` — src/loot.c:642 — refused on damageable stacks; fishing/fish checked against java.util.Random over 200 seeds.
- `net.minecraft.world.storage.loot.functions.SetNBT` — src/loot.c:618 — JsonToNBT.getTagFromJson (commands.c: typed arrays and every other tag) and the recursive NBTTagCompound.merge (test).
- `net.minecraft.world.storage.loot.functions.Smelt` — src/loot.c:642 — furnace result with the original count.
- `net.minecraft.world.storage.loot.properties.EntityOnFire` — src/loot.c:456 — burning test.
- `net.minecraft.world.storage.loot.properties.EntityProperty` — src/loot.c:469 — property objects keyed by name.
- `net.minecraft.world.storage.loot.properties.EntityPropertyManager` — src/loot.c:469 — on_fire is the only property in 1.12.2.

## Simplified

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
- tests/test_items.c (68 checks) also: the tooltip's modifier lines (HashMultimap order, Sharpness, shears without
  lines, an NBT modifier with the weapon UUID), tipped arrow tag normalisation, every built-in loot table through the
  strict Gson read and the deserializers' checks, and malformed world tables (unknown item, trailing comma, missing
  rolls / max / type, unknown function, bad SNBT) loading as the empty table.
- build/tmp gsonchk (not committed): json_parse_gson against the real gson-2.8.0 jar on 38,000 generated documents,
  strict and lenient - identical trees and error messages.
- tests/test_advancements.c (items follow-ups): stat.useItem at each vanilla call point - seeds on farmland and a failed
  use, thrown snowballs (creative too), a fishing rod cast and retraction, a carrot on a stick off a pig, the empty
  map's last-map quirk, bucket filling and emptying, a glass bottle, nothing hit, an apple counted when eaten, a
  shield finished, a bow's short draw and shot, a sword in the air, spawn eggs (no id, on a spawner, into water)
  and a client's world; doLimitedCrafting off / locked / unlocked / dynamic. tests/test_gui.c: a client's 2x2 grid
  computes nothing, a world no server serves does, window 0's slots 0..4 are the screen's. tests/test_server.c: the
  2x2 result over SPacketSetSlot, sent again for an identical second batch, the grid returned on close, and
  /replaceitem's beacon payment reaching the open beacon window. tests/test_mobs.c (items2_active_hand): a mob's
  active item by identity. tests/test_commands.c: /replaceitem on a beacon and on a loot chest.
- Scripted run (`--new-world w1 12345`): eating with the active item tracked by identity, /tellraw with a selector and a
  click event, /title through SPacketTitle, a written book with a selector page opened through MC|BOpen and resolved
  to the player's name (screenshots).

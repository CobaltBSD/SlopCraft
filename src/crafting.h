/* crafting.h - CraftingManager (JSON recipes from assets/minecraft/recipes + repair recipe), FurnaceRecipes smelting
 * table, TileEntityFurnace fuel burn times and furnace ticking. */
#ifndef SC_CRAFTING_H
#define SC_CRAFTING_H

#include "item.h"
#include "world.h"

/* Loads recipes lazily on first use; safe to call repeatedly. Returns number of recipes. */
int  crafting_init(void);

/* CraftingManager.findMatchingRecipe over a w x h grid (w,h <= 3, grid[row * w + col]).
 * Returns the recipe index (>= 0) and writes a fresh copy of the result into *out (caller frees),
 * or -1 with *out empty. */
int  crafting_find(const ItemStack *grid, int w, int h, ItemStack *out);

/* CraftingManager.getRemainingItems: writes w*h stacks into remaining (container items such as empty buckets;
 * when no recipe matches, copies of the grid). Caller frees the stacks. */
void crafting_remaining(const ItemStack *grid, int w, int h, ItemStack *remaining);

/* FurnaceRecipes.getSmeltingResult: returns a fresh stack (count from the recipe) or an empty stack. */
ItemStack furnace_smelting_result(const ItemStack *input);
float     furnace_smelting_xp(const ItemStack *output);
/* TileEntityFurnace.getItemBurnTime / isItemFuel */
int  furnace_burn_time(const ItemStack *s);
int  furnace_is_fuel(const ItemStack *s);
/* Item.getContainerItem id (bucket for water/lava/milk bucket, glass bottle for dragon breath) or 0 */
int  item_container_item(int item_id);
/* BrewingRecipeRegistry.isValidIngredient (approximate item list) */
int  brewing_is_ingredient(const ItemStack *s);

/* TileEntityFurnace.update for every furnace tile entity in loaded chunks; call once per world tick.
 * Works directly on the chunk tile entity NBT (Items / BurnTime / CookTime / CookTimeTotal) and toggles
 * lit/unlit furnace blocks. */
void tile_furnaces_tick(World *w);
/* currentItemBurnTime of the furnace at x,y,z as tracked by tile_furnaces_tick (fallback: fuel slot burn time) */
int  tile_furnace_current_item_burn_time(World *w, int x, int y, int z);

/* --- recipe book agent: read-only access to the loaded recipe list (gui_recipebook.c) --- */
int  crafting_recipe_count(void);
const char *crafting_recipe_name(int index);              /* asset path, e.g. "recipes/stick.json" */
int  crafting_recipe_result(int index, ItemStack *out);   /* fresh copy (caller frees); 0 for a bad index */
int  crafting_recipe_shape(int index, int *w, int *h);    /* 1 = shaped (w x h), 0 = shapeless (w = count, h = 1) */
int  crafting_recipe_ingredient_count(int index);
/* one accepted stack of ingredient slot `slot` (Ingredient.getMatchingStacks); returns the number of options */
int  crafting_recipe_ingredient(int index, int slot, int option, ItemStack *out);

/* Tile entity "Items" list helpers (ItemStackHelper.loadAllItems / saveAllItems) */
void tile_items_load(const Nbt *tile, ItemStack *slots, int count);
void tile_items_save(World *w, Nbt *tile, const ItemStack *slots, int count);

/* ---- loot.c: container loot (LootTable.fillInventory / TileEntityLockableLoot.fillWithLoot) ----
 * loot_fill_slots rolls `table` ("minecraft:chests/simple_dungeon") with `rand` and luck (player luck, 0 without a
 * player), then distributes the stacks over the EMPTY entries of slots[count] exactly like vanilla (randomized empty
 * slot list, stack splitting, Collections.shuffle).
 * loot_fill_tile does the whole TileEntityLockableLoot.fillWithLoot on a tile entity compound: if it has a
 * "LootTable" string it removes LootTable/LootTableSeed, seeds a Random with LootTableSeed (0 = unseeded, taken from
 * w->rand), fills its "Items" list (slot_count = inventory size: 27 chest/shulker, 9 dispenser/dropper, 5 hopper)
 * and marks the chunk modified. Returns 1 if loot was rolled. Call it where vanilla calls fillWithLoot: on container
 * open, on block break (dropping contents), and when a hopper/comparator reads the inventory. */
void loot_fill_slots(const char *table, JRandom *rand, float luck, ItemStack *slots, int count);
int  loot_fill_tile(World *w, Nbt *tile, int slot_count, float luck);

#endif

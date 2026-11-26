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
/* SlotFurnaceOutput.onCrafting: the craft statistic and the experience orbs for n items of out taken (server side) */
void      furnace_output_taken(Entity *player, const ItemStack *out, int n);
/* TileEntityFurnace.getItemBurnTime / isItemFuel */
int  furnace_burn_time(const ItemStack *s);
int  furnace_is_fuel(const ItemStack *s);
/* Item.getContainerItem id (bucket for water/lava/milk bucket, glass bottle for dragon breath) or 0 */
int  item_container_item(int item_id);
/* BrewingRecipeRegistry.isValidIngredient: PotionHelper's reagents (and a mod's brewing recipes) */
int  brewing_is_ingredient(const ItemStack *s);

/* TileEntityFurnace.update of the furnace at x,y,z; tile_entities_tick (tile_tick.c) calls it in its place in
 * World.tickableTileEntities. Works directly on the chunk tile entity NBT (Items / BurnTime / CookTime /
 * CookTimeTotal) and toggles lit/unlit furnace blocks. */
void tile_furnace_update(World *w, int x, int y, int z);
/* currentItemBurnTime of the furnace at x,y,z as tracked by tile_furnace_update (fallback: fuel slot burn time) */
int  tile_furnace_current_item_burn_time(World *w, int x, int y, int z);

/* --- recipe book agent: read-only access to the loaded recipe list (gui_recipebook.c) --- */
int  crafting_recipe_count(void);
const char *crafting_recipe_name(int index);              /* asset path, e.g. "recipes/stick.json" */
int  crafting_recipe_registry_name(int index, char *out, size_t n);   /* "minecraft:stick"; 0 for a dynamic recipe */
struct Player;
/* doLimitedCrafting: 0 when the grid's (non-dynamic) recipe is not in the player's recipe book */
int  crafting_result_allowed(const ItemStack *grid, int w, int h, World *world, struct Player *p);
int  crafting_recipe_result(int index, ItemStack *out);   /* fresh copy (caller frees); 0 for a bad index */
int  crafting_recipe_shape(int index, int *w, int *h);    /* 1 = shaped (w x h), 0 = shapeless (w = count, h = 1) */
int  crafting_recipe_ingredient_count(int index);
/* one accepted stack of ingredient slot `slot` (Ingredient.getMatchingStacks); returns the number of options */
int  crafting_recipe_ingredient(int index, int slot, int option, ItemStack *out);
/* gui sweep: 1 when that option takes any metadata (a mod's item named without @meta; vanilla's JSON never does) */
int  crafting_recipe_ingredient_wildcard(int index, int slot, int option);

/* ---- what a mod adds (sc.recipes and sc.oredict, mod_lua.c; Forge's GameRegistry.addShapedRecipe,
 * FurnaceRecipes.addSmelting and OreDictionary) ----
 * Items are named - "minecraft:stick", "coppercraft:copper_ingot", "minecraft:wool@14" for one damage value (none
 * means any), "ore:ingotCopper" for every item registered under that ore name - and resolved when the recipe
 * table is first used, by which time every item, a mod's included, exists. Mod recipes go after vanilla's, so no
 * vanilla recipe's position, and so no vanilla match or recipe id, moves. Each returns 0 for an unusable
 * definition (the reason is in *err); a name that does not resolve later is logged and its recipe dropped. */
int  crafting_add_shaped(const char *result, int count, int w, int h, const char *const *cells, const char **err);
int  crafting_add_shapeless(const char *result, int count, const char *const *ingredients, int n, const char **err);
int  crafting_add_smelting(const char *input, const char *output, int count, float xp, const char **err);
/* the i-th of them as it was added (the Forge layer puts them in FurnaceRecipes); 0 past the end */
int  crafting_smelting_at(int i, const char **input, const char **output, int *count, float *xp);
/* the i-th crafting recipe a mod added, as it was added (the Forge layer stands an IRecipe for each in Forge's recipe
 * registry, slopcraft.forge.Recipes.Lua*): shaped w x h (n = w * h cells, "" for an empty one) or shapeless (n
 * ingredients); 0 past the end */
int  crafting_mod_recipe_at(int i, int *shaped, int *w, int *h, int *n, const char **result, int *count,
                            const char *const **cells);
/* that recipe alone against a w x h grid (at most 3 x 3): 1 and a fresh result when it matches; 0 when it does
 * not, or its names did not resolve */
int  crafting_mod_recipe_match(int i, const ItemStack *grid, int w, int h, ItemStack *out);
void oredict_register(const char *ore, const char *item);
int  oredict_count(const char *ore);                          /* how many items are registered under the name */
const char *oredict_entry(const char *ore, int i);            /* the i-th, as it was registered */
int  oredict_names_of(const char *item, const char **out, int max);   /* the ore names an item is under */
int  oredict_size(void);                                      /* every entry, in registration order: */
int  oredict_at(int i, const char **ore, const char **item);  /* 0 past the end */
/* called for every new entry (the Forge layer hands it to Forge's OreDictionary); NULL without one */
extern void (*g_oredict_added_hook)(const char *ore, const char *item);
void crafting_mods_clear(void);                               /* mods_shutdown: forget every mod addition */
/* [luaevents] the rest of Forge's recipe surface for the Lua mods:
 * - the output of the recipe crafting_add_shaped / _shapeless last added carries this NBT (taken over);
 * - IForgeRegistryModifiable.remove: a recipe by its registry name ("minecraft:stick"), or every recipe making an item
 *   (by_output 1, "mod:item[@meta]"); a removed recipe keeps its place (no id moves) and never matches. Before the
 *   table is built it waits (-1), after it the count removed;
 * - an IRecipe of a Lua mod's own (sc.recipes.custom): asked after the table, before the Forge layer's, through
 *   g_crafting_custom_hook (1: it matches, *out its result; 2: and remaining is what getRemainingItems left);
 * - a mod's JSON recipes as CraftingHelper.loadRecipes reads them: crafting_json_constants (_constants.json of the
 *   mod, NULL for none) and crafting_add_json for each recipes/<name>.json (1 added, 0 left out by its conditions,
 *   -1 with *err); g_crafting_json_hook (mods.c) feeds them at the end of crafting_init, and the hooks below answer a
 *   condition or a recipe type of a Lua mod's own (-1: unknown) and whether a mod is loaded (forge:mod_loaded) */
void crafting_last_result_nbt(Nbt *tag);
int  crafting_remove(const char *spec, int by_output);
int  crafting_add_custom(const char *name, int handle);
extern int (*g_crafting_custom_hook)(int handle, const ItemStack *grid, int w, int h, ItemStack *out, ItemStack *remaining);
int  crafting_json_constants(const char *modid, const char *text, const char **err);
int  crafting_add_json(const char *modid, const char *name, const char *text, const char **err);
extern void (*g_crafting_json_hook)(void);
extern int (*g_crafting_condition_hook)(const char *modid, const char *type, const char *json);
extern int (*g_crafting_factory_hook)(const char *modid, const char *type, const char *name, const char *json);
extern int (*g_crafting_mod_loaded_hook)(const char *modid);

/* A front end's own recipe book (Forge's recipe registry and FurnaceRecipes: slopcraft.forge.Recipes), asked after
 * the engine's. craft: 1 and a fresh *out when a recipe matches the grid, and - when remaining is given - the w*h
 * stacks it leaves (IRecipe.getRemainingItems); smelt: a fresh result (empty: none); smelt_xp: the experience of a
 * smelted stack (< 0: not one of its recipes); burn: a burn time, -1 for no answer. NULL without the mod layer. */
typedef struct CraftingModHooks {
    int (*craft)(const ItemStack *grid, int w, int h, ItemStack *out, ItemStack *remaining);
    ItemStack (*smelt)(const ItemStack *in);
    float (*smelt_xp)(const ItemStack *out);
    int (*burn)(const ItemStack *s);
} CraftingModHooks;
extern const CraftingModHooks *g_crafting_mod_hooks;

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

/* defined in crafting.c and used elsewhere (they had no prototype) */
int crafting_recipe_exists(const char *name);

/* loot.c */
void loot_set_world_dir(const char *save_dir);

#endif

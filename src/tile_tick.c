/* tile_tick.c - ITickable tile entities of the integrated server, working directly on the chunk tile entity NBT:
 *   TileEntityBrewingStand   (BrewTime / Fuel, PotionHelper recipes incl. splash / lingering conversion)
 *   TileEntityHopper         (TransferCooldown, pull from the inventory above or item entities, push into the facing
 *                             inventory: chests incl. double chests, furnaces (ISidedInventory rules), dispensers,
 *                             droppers, hoppers, brewing stands, shulker boxes; disabled while powered)
 *   TileEntityBeacon         (every 80 ticks: beam / pyramid check -> Levels, primary / secondary effects on players)
 *   MobSpawnerBaseLogic      (server branch: Delay, SpawnData / SpawnPotentials, range, max nearby, spawning)
 *   TileEntityDaylightDetector (updatePower every 20 ticks)
 *   TileEntityEndGateway     (Age and teleport cooldown counters only)
 *   TileEntityChest / TileEntityEnderChest (numPlayersUsing, lid angle, open / close sounds, trapped chest updates)
 *   TileEntityShulkerBox     (openCount, animation status / progress, pushing entities out of the opening lid)
 * Transient Java fields that are not saved (hopper tickedGameTime, brewing ingredientID / filledSlots, gateway
 * teleportCooldown, chest numPlayersUsing / lidAngle, shulker animation) are kept in a small position-keyed runtime
 * cache.
 *
 * Hoppers and droppers reach the chest and hopper minecarts too, and a beacon's payment slot, which lives in the
 * beacon's compound while it is loaded and is never saved (TileEntityBeacon.payment). */
#include "entity_internal.h"
#include "crafting.h"
#include "tile_tick.h"
#include "mods.h"       /* luareg: PotionBrewEvent */
#include "mods_reg.h"   /* the Lua mods' brewing, potion types and enchantments */
#include "dragon_fight.h"
#include "advancements.h"
#include <stdlib.h>
#include <string.h>

enum { IT_REDSTONE = 331, IT_GLOWSTONE_DUST = 348, IT_FISH = 349, IT_SUGAR = 353, IT_GHAST_TEAR = 370,
       IT_NETHER_WART = 372, IT_POTION = 373, IT_GLASS_BOTTLE = 374, IT_SPIDER_EYE = 375, IT_FERMENTED_EYE = 376,
       IT_BLAZE_POWDER = 377, IT_MAGMA_CREAM = 378, IT_SPECKLED_MELON = 382, IT_GOLDEN_CARROT = 396,
       IT_RABBIT_FOOT = 414, IT_DRAGON_BREATH = 437, IT_SPLASH_POTION = 438, IT_LINGERING_POTION = 441,
       IT_GUNPOWDER = 289, IT_BUCKET = 325, IT_WATER_BUCKET = 326 };
enum { B_BEDROCK = 7, B_GOLD_BLOCK = 41, B_IRON_BLOCK = 42, B_DIAMOND_BLOCK = 57, B_EMERALD_BLOCK = 133,
       B_MOB_SPAWNER = 52, B_DISPENSER = 23, B_DROPPER = 158, B_CHEST = 54, B_TRAPPED_CHEST = 146,
       B_ENDER_CHEST = 130, B_BEACON = 138, B_SHULKER_FIRST = 219, B_SHULKER_LAST = 234 };
enum { SHULKER_CLOSED, SHULKER_OPENING, SHULKER_OPENED, SHULKER_CLOSING };

/* ================================================================== runtime cache */
typedef struct {
    World *w;
    int x, y, z, used;
    int64_t last_seen;
    int64_t hopper_ticked;      /* TileEntityHopper.tickedGameTime */
    int brew_ingredient;        /* TileEntityBrewingStand.ingredientID (item id, -1 = null) */
    int brew_filled;            /* filledSlots bit mask, -1 = null */
    int gateway_cooldown;       /* TileEntityEndGateway.teleportCooldown */
    int players_using;          /* TileEntityChest/EnderChest.numPlayersUsing, TileEntityShulkerBox.openCount */
    float lid, lid_prev;        /* TileEntityChest/EnderChest.lidAngle / prevLidAngle */
    int shulker_status;         /* TileEntityShulkerBox.animationStatus: CLOSED, OPENING, OPENED, CLOSING */
    float shulker_progress, shulker_progress_old;
    int shulker_creative;       /* TileEntityShulkerBox.destroyedByCreativePlayer */
    float piston_progress, piston_last;   /* TileEntityPiston.progress / lastProgress (NBT keeps lastProgress) */
    int piston_init;
    BState piston_actual;       /* TileEntityPiston.pistonState as doMove captured it (getActualState) */
    int piston_has_actual;
    int ticks_since_sync;       /* TileEntityChest / TileEntityEnderChest.ticksSinceSync */
    uint32_t te_key;            /* the order key of the tile entity these fields belong to (rt_sync) */
} TileRt;

/* [simperf] one ITickable tile entity of World.tickableTileEntities: its position, what it is and its order key
 * (tileentity.c), parsed once when it joins the list rather than every tick */
typedef struct { int x, y, z, kind; uint32_t key; } TickRef;
typedef struct { TickRef *v; int n, cap; } TickList;

/* One table per World (World.tile_rt): a World is ticked by one thread - the client's by the game thread, the
 * server's by the server thread - and the fields belong to that World's tile entity objects, as vanilla's do. The
 * World's tickable list lives here too (tile_entities_tick). */
typedef struct TileRtTable {
    TileRt *tab; int cap, count;
    TickList ticks;      /* the tickable tile entities of a vanilla kind (a client's: pistons, shulker boxes), key order */
    TickList others;     /* a server's other tile entities that have a key, while a mod may tick one (TK_MOD) */
    TickList found;      /* scratch: what a chunk scan found */
    TickList snap;       /* scratch: this pass */
    TickList found_others;
    void *hook_seen;     /* g_mods_tile_record_hook as of the last scan */
} TileRtTable;

static TileRtTable *rt_table(World *w) {
    if (!w->tile_rt) w->tile_rt = xcalloc(1, sizeof(TileRtTable));
    return w->tile_rt;
}

static unsigned rt_hash(World *w, int x, int y, int z) {
    uintptr_t p = (uintptr_t)w;
    return (unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)z * 83492791u ^ (unsigned)(p >> 4);
}

static void rt_insert_raw(TileRt *tab, int cap, const TileRt *e) {
    unsigned h = rt_hash(e->w, e->x, e->y, e->z) & (unsigned)(cap - 1);
    while (tab[h].used) h = (h + 1) & (unsigned)(cap - 1);
    tab[h] = *e;
}

static TileRt *rt_get(World *w, int x, int y, int z) {
    TileRtTable *t = rt_table(w);
    int64_t now = w->info.total_time;
    if (t->cap) {
        unsigned h = rt_hash(w, x, y, z) & (unsigned)(t->cap - 1);
        while (t->tab[h].used) {
            TileRt *e = &t->tab[h];
            if (e->x == x && e->y == y && e->z == z) { e->last_seen = now; return e; }
            h = (h + 1) & (unsigned)(t->cap - 1);
        }
    }
    if ((t->count + 1) * 2 > t->cap) {
        /* grow (dropping entries not seen for a while: their tile entities are gone or unloaded) */
        int cap = t->cap ? t->cap : 256;
        int live = 0;
        for (int i = 0; i < t->cap; i++)
            if (t->tab[i].used && now - t->tab[i].last_seen < 1200) live++;
        while ((live + 1) * 2 > cap) cap *= 2;
        TileRt *tab = xcalloc((size_t)cap, sizeof *tab);
        int count = 0;
        for (int i = 0; i < t->cap; i++) {
            if (!t->tab[i].used || now - t->tab[i].last_seen >= 1200) continue;
            rt_insert_raw(tab, cap, &t->tab[i]);
            count++;
        }
        free(t->tab);
        t->tab = tab;
        t->cap = cap;
        t->count = count;
    }
    TileRt e = {0};
    e.w = w; e.x = x; e.y = y; e.z = z; e.used = 1; e.last_seen = now;
    e.hopper_ticked = 0; e.brew_ingredient = -1; e.brew_filled = -1; e.gateway_cooldown = 0;
    rt_insert_raw(t->tab, t->cap, &e);
    t->count++;
    return rt_get(w, x, y, z);
}

/* The fields above belong to one TileEntity object: a tile entity made anew at the same position - a reloaded chunk
 * makes every one anew - starts from the constructor's values. tile_entities_tick hands each tile's order key
 * (tileentity.c) in before the update, which tells the objects apart. */
static void rt_clear(TileRt *e) {
    TileRt keep = *e;
    memset(e, 0, sizeof *e);
    e->w = keep.w; e->x = keep.x; e->y = keep.y; e->z = keep.z; e->used = 1; e->last_seen = keep.last_seen;
    e->brew_ingredient = -1; e->brew_filled = -1;
}
static void rt_sync(World *w, int x, int y, int z, uint32_t key) {
    TileRt *e = rt_get(w, x, y, z);
    if (e->te_key != key) {
        if (e->te_key) rt_clear(e);
        e->te_key = key;
    }
}
/* rt_get for the tile entity at the position now, outside its own update: the fields a piston's doMove (or a
 * neighbour) sets, or reads, before the new object's first tick belong to it, not to whatever ticked there before
 * (without this a pushed fence kept its connected shape only until that first tick wiped the entry) */
static TileRt *rt_get_current(World *w, int x, int y, int z) {
    uint32_t key = tile_order_key(tile_get(w, x, y, z), x, y, z);
    if (key) rt_sync(w, x, y, z, key);
    return rt_get(w, x, y, z);
}

/* ================================================================== small helpers */
static void mark_modified(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
}

/* TileEntity.markDirty: chunk dirty + World.updateComparatorOutputLevel */
static void tile_mark_dirty(World *w, int x, int y, int z) {
    mark_modified(w, x, z);
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) != 0) world_update_comparator_output(w, x, y, z, bs_block(s));
}

static int stack_can_combine(const ItemStack *a, const ItemStack *b) {   /* TileEntityHopper.canCombine */
    if (a->id != b->id || a->damage != b->damage) return 0;
    if (a->count > stack_max_size(a)) return 0;
    return stack_tags_equal(a, b);
}

/* InventoryHelper.spawnItemStack (tileentity.c: InventoryHelper's own Random, not the world's) */
static void spawn_item_stack(World *w, double x, double y, double z, ItemStack s) { inventory_helper_spawn_item_stack(w, x, y, z, s); }

/* ================================================================== PotionHelper */
static const char *const POTION_TYPE_NAMES[] = {
    "empty", "water", "mundane", "thick", "awkward", "night_vision", "long_night_vision", "invisibility",
    "long_invisibility", "leaping", "long_leaping", "strong_leaping", "fire_resistance", "long_fire_resistance",
    "swiftness", "long_swiftness", "strong_swiftness", "slowness", "long_slowness", "water_breathing",
    "long_water_breathing", "healing", "strong_healing", "harming", "strong_harming", "poison", "long_poison",
    "strong_poison", "regeneration", "long_regeneration", "strong_regeneration", "strength", "long_strength",
    "strong_strength", "weakness", "long_weakness", "luck",
};

/* PotionUtils.getPotionFromItem -> registry name without namespace ("empty" for missing / unknown); a mod's type
 * (mods_reg.c) by its own "mod:name", which no vanilla mix names */
static const char *potion_type_of(const ItemStack *s) {
    const char *name = s->tag ? nbt_string(s->tag, "Potion", "") : "";
    char buf[64];
    size_t n = 0;
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    else if (strchr(name, ':')) {
        const ModPotionTypeDef *t = mods_reg_potion_type_by_name(name);
        return t ? t->full : "empty";
    }
    for (; name[n] && n < sizeof buf - 1; n++) buf[n] = (char)(name[n] >= 'A' && name[n] <= 'Z' ? name[n] + 32 : name[n]);
    buf[n] = 0;
    for (size_t i = 0; i < sizeof POTION_TYPE_NAMES / sizeof POTION_TYPE_NAMES[0]; i++)
        if (!strcmp(POTION_TYPE_NAMES[i], buf)) return POTION_TYPE_NAMES[i];
    return "empty";
}

typedef struct { const char *in; int item, meta; const char *out; } TypeMix;
static const TypeMix TYPE_MIXES[] = {   /* PotionHelper.init order */
    {"water", IT_SPECKLED_MELON, 0, "mundane"}, {"water", IT_GHAST_TEAR, 0, "mundane"},
    {"water", IT_RABBIT_FOOT, 0, "mundane"}, {"water", IT_BLAZE_POWDER, 0, "mundane"},
    {"water", IT_SPIDER_EYE, 0, "mundane"}, {"water", IT_SUGAR, 0, "mundane"},
    {"water", IT_MAGMA_CREAM, 0, "mundane"}, {"water", IT_GLOWSTONE_DUST, 0, "thick"},
    {"water", IT_REDSTONE, 0, "mundane"}, {"water", IT_NETHER_WART, 0, "awkward"},
    {"awkward", IT_GOLDEN_CARROT, 0, "night_vision"}, {"night_vision", IT_REDSTONE, 0, "long_night_vision"},
    {"night_vision", IT_FERMENTED_EYE, 0, "invisibility"}, {"long_night_vision", IT_FERMENTED_EYE, 0, "long_invisibility"},
    {"invisibility", IT_REDSTONE, 0, "long_invisibility"}, {"awkward", IT_MAGMA_CREAM, 0, "fire_resistance"},
    {"fire_resistance", IT_REDSTONE, 0, "long_fire_resistance"}, {"awkward", IT_RABBIT_FOOT, 0, "leaping"},
    {"leaping", IT_REDSTONE, 0, "long_leaping"}, {"leaping", IT_GLOWSTONE_DUST, 0, "strong_leaping"},
    {"leaping", IT_FERMENTED_EYE, 0, "slowness"}, {"long_leaping", IT_FERMENTED_EYE, 0, "long_slowness"},
    {"slowness", IT_REDSTONE, 0, "long_slowness"}, {"swiftness", IT_FERMENTED_EYE, 0, "slowness"},
    {"long_swiftness", IT_FERMENTED_EYE, 0, "long_slowness"}, {"awkward", IT_SUGAR, 0, "swiftness"},
    {"swiftness", IT_REDSTONE, 0, "long_swiftness"}, {"swiftness", IT_GLOWSTONE_DUST, 0, "strong_swiftness"},
    {"awkward", IT_FISH, 3, "water_breathing"}, {"water_breathing", IT_REDSTONE, 0, "long_water_breathing"},
    {"awkward", IT_SPECKLED_MELON, 0, "healing"}, {"healing", IT_GLOWSTONE_DUST, 0, "strong_healing"},
    {"healing", IT_FERMENTED_EYE, 0, "harming"}, {"strong_healing", IT_FERMENTED_EYE, 0, "strong_harming"},
    {"harming", IT_GLOWSTONE_DUST, 0, "strong_harming"}, {"poison", IT_FERMENTED_EYE, 0, "harming"},
    {"long_poison", IT_FERMENTED_EYE, 0, "harming"}, {"strong_poison", IT_FERMENTED_EYE, 0, "strong_harming"},
    {"awkward", IT_SPIDER_EYE, 0, "poison"}, {"poison", IT_REDSTONE, 0, "long_poison"},
    {"poison", IT_GLOWSTONE_DUST, 0, "strong_poison"}, {"awkward", IT_GHAST_TEAR, 0, "regeneration"},
    {"regeneration", IT_REDSTONE, 0, "long_regeneration"}, {"regeneration", IT_GLOWSTONE_DUST, 0, "strong_regeneration"},
    {"awkward", IT_BLAZE_POWDER, 0, "strength"}, {"strength", IT_REDSTONE, 0, "long_strength"},
    {"strength", IT_GLOWSTONE_DUST, 0, "strong_strength"}, {"water", IT_FERMENTED_EYE, 0, "weakness"},
    {"weakness", IT_REDSTONE, 0, "long_weakness"},
};
typedef struct { int in, reagent, out; } ItemMix;
static const ItemMix ITEM_MIXES[] = {{IT_POTION, IT_GUNPOWDER, IT_SPLASH_POTION}, {IT_SPLASH_POTION, IT_DRAGON_BREATH, IT_LINGERING_POTION}};
#define N_TYPE_MIXES ((int)(sizeof TYPE_MIXES / sizeof TYPE_MIXES[0]))
#define N_ITEM_MIXES ((int)(sizeof ITEM_MIXES / sizeof ITEM_MIXES[0]))

/* Ingredient.apply: Ingredient.fromItems is fromStacks(new ItemStack(item)), metadata 0 - only 32767 (meta < 0
 * here) would take any; a reagent or a potion item with another damage value brews nothing */
static int ingredient_match(int item, int meta, const ItemStack *s) {
    return !stack_empty(s) && s->id == item && (meta < 0 || s->damage == meta);
}

/* PotionHelper.IS_POTION_ITEM: the three containers, each Ingredient.fromItems */
static int is_potion_item(const ItemStack *s) {
    return ingredient_match(IT_POTION, 0, s) || ingredient_match(IT_SPLASH_POTION, 0, s) || ingredient_match(IT_LINGERING_POTION, 0, s);
}

/* PotionHelper.isReagent, and with a mod's brewing Forge's BrewingRecipeRegistry.isValidIngredient: any recipe's
 * ingredient - PotionHelper's own mixes (vanilla's, and those mods added to it), then the mods' BrewingRecipes */
int potion_helper_is_reagent(const ItemStack *s) {
    for (int i = 0; i < N_ITEM_MIXES; i++) if (ingredient_match(ITEM_MIXES[i].reagent, 0, s)) return 1;
    for (int i = 0; i < N_TYPE_MIXES; i++) if (ingredient_match(TYPE_MIXES[i].item, TYPE_MIXES[i].meta, s)) return 1;
    return mods_reg_brew_any() && mods_reg_brew_is_reagent(s);
}

int potion_helper_has_conversions(const ItemStack *potion, const ItemStack *ingredient) {
    if (!is_potion_item(potion)) return 0;
    for (int i = 0; i < N_ITEM_MIXES; i++)
        if (ITEM_MIXES[i].in == potion->id && ingredient_match(ITEM_MIXES[i].reagent, 0, ingredient)) return 1;
    const char *type = potion_type_of(potion);
    for (int i = 0; i < N_TYPE_MIXES; i++)
        if (!strcmp(TYPE_MIXES[i].in, type) && ingredient_match(TYPE_MIXES[i].item, TYPE_MIXES[i].meta, ingredient)) return 1;
    if (mods_reg_brew_any()) {
        ItemStack out = {0};
        int r = mods_reg_brew_container_output(potion, ingredient, &out) || mods_reg_brew_type_output(potion, ingredient, &out);
        stack_free(&out);
        return r;
    }
    return 0;
}

/* PotionUtils.addPotionToItemStack on a fresh stack */
static ItemStack potion_stack(int item, const char *type) {
    ItemStack s = stack_make(item, 1, 0);
    if (strcmp(type, "empty")) {
        char buf[160];
        snprintf(buf, sizeof buf, "%s%s", strchr(type, ':') ? "" : "minecraft:", type);
        s.tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(s.tag, "Potion", buf);
    }
    return s;
}

ItemStack potion_helper_do_reaction(const ItemStack *ingredient, const ItemStack *potion) {
    if (!stack_empty(potion)) {
        const char *type = potion_type_of(potion);
        ItemStack out = {0};
        for (int i = 0; i < N_ITEM_MIXES; i++)
            if (ITEM_MIXES[i].in == potion->id && ingredient_match(ITEM_MIXES[i].reagent, 0, ingredient))
                return potion_stack(ITEM_MIXES[i].out, type);
        if (mods_reg_brew_any() && mods_reg_brew_container_output(potion, ingredient, &out)) return out;
        for (int i = 0; i < N_TYPE_MIXES; i++)
            if (!strcmp(TYPE_MIXES[i].in, type) && ingredient_match(TYPE_MIXES[i].item, TYPE_MIXES[i].meta, ingredient))
                return potion_stack(potion->id, TYPE_MIXES[i].out);
        if (mods_reg_brew_any() && mods_reg_brew_type_output(potion, ingredient, &out)) return out;
    }
    return stack_copy(potion);
}

/* Forge's BrewingRecipeRegistry.getOutput(input, ingredient) once a mod added brewing: an input of count 1, then
 * VanillaBrewingRecipe (PotionHelper.doReaction when it changes the input), then each BrewingRecipe a mod added.
 * 1 and a fresh *out when something brews. */
static int brew_output(const ItemStack *input, const ItemStack *ingredient, ItemStack *out) {
    if (stack_empty(input) || input->count != 1 || stack_empty(ingredient)) return 0;
    if (potion_helper_is_reagent(ingredient) && potion_helper_has_conversions(input, ingredient)) {
        *out = potion_helper_do_reaction(ingredient, input);
        return 1;
    }
    return mods_reg_brew_recipe_output(input, ingredient, out);
}

/* ================================================================== TileEntityBrewingStand */
static int brewing_can_brew(const ItemStack *items) {
    if (stack_empty(&items[3]) || !potion_helper_is_reagent(&items[3])) return 0;
    for (int i = 0; i < 3; i++) {
        if (stack_empty(&items[i])) continue;
        if (potion_helper_has_conversions(&items[i], &items[3])) return 1;
        if (mods_reg_brew_any()) {   /* BrewingRecipeRegistry.canBrew: hasOutput of a mod's recipe */
            ItemStack o = {0};
            int r = brew_output(&items[i], &items[3], &o);
            stack_free(&o);
            if (r) return 1;
        }
    }
    return 0;
}

static void brewing_brew(World *w, int x, int y, int z, ItemStack *items) {
    /* ForgeEventFactory.onPotionAttemptBrew: a PotionBrewEvent.Pre handler may stop it */
    if (!mods_event_potion_brew_pre(w, x, y, z, items, 5)) return;
    for (int i = 0; i < 3; i++) {
        ItemStack r = {0};
        /* BrewingRecipeRegistry.brewPotions: the slot becomes its output when there is one (doReaction's own
         * answer for the rest is the input unchanged) */
        if (mods_reg_brew_any()) {
            if (!brew_output(&items[i], &items[3], &r)) continue;
        } else {
            r = potion_helper_do_reaction(&items[3], &items[i]);
        }
        stack_free(&items[i]);
        items[i] = r;
        if (stack_empty(&items[i])) stack_free(&items[i]);
    }
    /* itemStack.shrink(1), then itemStack.getItem().hasContainerItem(): the item of a stack that just became empty is
     * air, so the last dragon's breath leaves no bottle; otherwise the bottle is spawned beside the stand (the
     * "slot is empty" branch can never be taken) */
    if (--items[3].count <= 0) stack_free(&items[3]);
    int cont = stack_empty(&items[3]) ? 0 : item_container_item(items[3].id);   /* Item.getContainerItem */
    if (cont) spawn_item_stack(w, x, y, z, stack_make(cont, 1, 0));
    world_play_event(w, NULL, 1035, x, y, z, 0);
    mods_event_potion_brew_post(w, x, y, z, items, 5);   /* ForgeEventFactory.onPotionBrewed */
}

static void brewing_update(World *w, int x, int y, int z) {
    if (BS_ID(world_get_state(w, x, y, z)) != 117) return;
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    TileRt *rt = rt_get(w, x, y, z);
    ItemStack items[5] = {{0}};
    tile_items_load(t, items, 5);
    int brew = (int)(int16_t)nbt_int(t, "BrewTime", 0);
    int fuel = (int)(int8_t)nbt_int(t, "Fuel", 0);
    int dirty = 0;
    if (fuel <= 0 && !stack_empty(&items[4]) && items[4].id == IT_BLAZE_POWDER) {
        fuel = 20;
        if (--items[4].count <= 0) stack_free(&items[4]);
        dirty = 1;
    }
    int can = brewing_can_brew(items);
    if (brew > 0) {
        brew--;
        if (brew == 0 && can) {
            brewing_brew(w, x, y, z, items);
            dirty = 1;
        } else if (!can) {
            brew = 0;
            dirty = 1;
        } else if (rt->brew_ingredient != items[3].id) {
            brew = 0;
            dirty = 1;
        }
    } else if (can && fuel > 0) {
        fuel--;
        brew = 400;
        rt->brew_ingredient = items[3].id;
        dirty = 1;
    }
    nbt_set_int(t, TAG_SHORT, "BrewTime", (int16_t)brew);
    nbt_set_int(t, TAG_BYTE, "Fuel", (int8_t)fuel);
    if (dirty) {
        tile_items_save(w, t, items, 5);
        tile_mark_dirty(w, x, y, z);
    }
    int mask = 0;
    for (int i = 0; i < 3; i++) if (!stack_empty(&items[i])) mask |= 1 << i;
    for (int i = 0; i < 5; i++) stack_free(&items[i]);
    if (mask != rt->brew_filled) {
        rt->brew_filled = mask;
        BState s = block_state_from_legacy(117, mask);
        if (world_get_state(w, x, y, z) != s) world_set_state(w, x, y, z, s, 2);
    }
}

/* ================================================================== inventories for hoppers and droppers
 * TileEntityHopper's view of an IInventory: the tile entities whose block has one (chest - both halves of a double
 * chest as InventoryLargeChest -, furnace, dispenser, dropper, hopper, brewing stand, shulker box, beacon) and the
 * chest and hopper minecarts (EntityMinecartContainer). The stacks are loaded once and written back to the tile's
 * NBT after every change, so a comparator that some markDirty asks along the way reads exactly the contents vanilla
 * has in memory at that point. markDirty is called where vanilla calls it: TileEntityLockableLoot's decrStackSize
 * and setInventorySlotContents (chest, dispenser, dropper, shulker box; the hopper overrides both without it),
 * TileEntityFurnace.setInventorySlotContents of a new smelting item, insertStack, and the end of a transfer. */
enum { IK_NONE, IK_CHEST, IK_FURNACE, IK_DISPENSER, IK_HOPPER, IK_BREWING, IK_SHULKER, IK_BEACON, IK_CART };
enum { IT_IRON_INGOT = 265, IT_GOLD_INGOT = 266, IT_DIAMOND = 264, IT_EMERALD = 388 };

typedef struct {
    World *w;
    int kind, ntile, per;
    int pos[2][3];
    ItemStack slots[54];
    int size;
    int cooldown;               /* hopper TransferCooldown */
    int64_t ticked;             /* hopper tickedGameTime */
    Entity *cart;               /* IK_CART: the minecart */
} Inv;


static int inv_kind_of_block(int id) {
    switch (id) {
    case ID_CHEST: case ID_TRAPPED_CHEST: return IK_CHEST;
    case ID_FURNACE: case ID_LIT_FURNACE: return IK_FURNACE;
    case B_DISPENSER: case B_DROPPER: return IK_DISPENSER;
    case ID_HOPPER: return IK_HOPPER;
    case 117: return IK_BREWING;
    case B_BEACON: return IK_BEACON;
    default: return id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX ? IK_SHULKER : IK_NONE;
    }
}

static void inv_add_tile(Inv *inv, int x, int y, int z) {
    int k = inv->ntile++;
    inv->pos[k][0] = x; inv->pos[k][1] = y; inv->pos[k][2] = z;
    tile_fill_loot(inv->w, x, y, z, NULL);   /* getStackInSlot / isEmpty -> fillWithLoot(null) */
    Nbt *t = tile_get_or_create(inv->w, x, y, z);
    ItemStack tmp[27] = {{0}};
    tile_items_load(t, tmp, inv->per);
    for (int i = 0; i < inv->per; i++) inv->slots[k * inv->per + i] = tmp[i];
    if (inv->kind == IK_HOPPER && t) inv->cooldown = (int)nbt_int(t, "TransferCooldown", -1);
}

/* the block half of getInventoryAtPosition: a tile entity that is an IInventory (BlockChest.getContainer with
 * allowBlocking for a chest) */
static int inv_open_block(Inv *inv, World *w, int x, int y, int z) {
    memset(inv, 0, sizeof *inv);
    inv->w = w;
    if (y < 0 || y >= 256 || !world_get_chunk_if_loaded(w, x >> 4, z >> 4)) return 0;
    int id = BS_ID(world_get_state(w, x, y, z));
    inv->kind = inv_kind_of_block(id);
    switch (inv->kind) {
    case IK_NONE: return 0;
    case IK_CHEST: {
        inv->per = 27;
        /* EnumFacing.Plane.HORIZONTAL: north, east, south, west; west / north neighbours are the upper inventory */
        static const int DIRS[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        int other = -1;
        for (int i = 0; i < 4; i++) {
            if (BS_ID(world_get_state(w, x + DIRS[i][0], y, z + DIRS[i][1])) != id) continue;
            /* getContainer's loop asks isBlocked of the neighbouring chest whatever allowBlocking says, and answers
             * null: a hopper or a dropper finds no inventory at a chest whose other half has a solid block or a
             * sitting cat on it (its own half may be covered), and goes on to the minecarts and item entities */
            if (chest_is_blocked(w, x + DIRS[i][0], y, z + DIRS[i][1])) { inv->kind = IK_NONE; return 0; }
            if (other < 0) other = i;
        }
        if (other == 3 || other == 0) {
            inv_add_tile(inv, x + DIRS[other][0], y, z + DIRS[other][1]);
            inv_add_tile(inv, x, y, z);
        } else {
            inv_add_tile(inv, x, y, z);
            if (other >= 0) inv_add_tile(inv, x + DIRS[other][0], y, z + DIRS[other][1]);
        }
        break;
    }
    case IK_FURNACE: inv->per = 3; inv_add_tile(inv, x, y, z); break;
    case IK_DISPENSER: inv->per = 9; inv_add_tile(inv, x, y, z); break;
    case IK_HOPPER: inv->per = 5; inv_add_tile(inv, x, y, z); inv->ticked = rt_get_current(w, x, y, z)->hopper_ticked;   /* a hopper not yet ticked: 0 */ break;
    case IK_BREWING: inv->per = 5; inv_add_tile(inv, x, y, z); break;
    case IK_SHULKER: inv->per = 27; inv_add_tile(inv, x, y, z); break;
    case IK_BEACON: inv->per = 1; inv_add_tile(inv, x, y, z); break;   /* the payment, held in memory only */
    }
    inv->size = inv->per * inv->ntile;
    return 1;
}

/* EntitySelectors.HAS_INVENTORY: a living (not dead) entity that is an IInventory - the chest and hopper minecarts */
static int has_inventory(Entity *e, void *ctx) {
    (void)ctx;
    if (!entity_is_alive(e) || e->kind != ENT_VEHICLE) return 0;
    const char *n = entity_type_name(e);
    return n && (strstr(n, "chest_minecart") || strstr(n, "hopper_minecart"));
}

/* TileEntityHopper.getInventoryAtPosition(world, x, y, z): the block's inventory, else one of the inventory entities
 * meeting the box of half a block around (x, y, z), picked with World.rand. A hopper asks with its own centre moved
 * a block (the box is the block); a dropper with the integer corner of the block in front (the box straddles it). */
static int inv_at(Inv *inv, World *w, double x, double y, double z) {
    if (inv_open_block(inv, w, floor_i(x), floor_i(y), floor_i(z))) return 1;
    Entity *local[64];
    int n;   /* every one: rand.nextInt(list.size()) is bounded by the full count */
    Entity **list = world_entities_in_aabb_all(w, aabb(x - 0.5, y - 0.5, z - 0.5, x + 0.5, y + 0.5, z + 0.5),
                                               has_inventory, NULL, local, 64, &n);
    Entity *e = n > 0 ? list[jr_next_int_n(&w->rand, n)] : NULL;
    if (list != local) free(list);
    if (!e) return 0;
    int count = 0;
    ItemStack *items = minecart_inventory(e, &count);
    if (!items || count <= 0) return 0;
    memset(inv, 0, sizeof *inv);
    inv->w = w;
    inv->kind = IK_CART;
    inv->cart = e;
    inv->per = inv->size = count;
    for (int i = 0; i < count; i++) inv->slots[i] = stack_copy(&items[i]);
    return 1;
}

/* the stacks back where they live: the tiles' Items (and a hopper's TransferCooldown), or the minecart's array */
static void inv_sync(Inv *inv) {
    if (inv->kind == IK_CART) {
        int count = 0;
        ItemStack *items = inv->cart && !inv->cart->isDead ? minecart_inventory(inv->cart, &count) : NULL;
        for (int i = 0; items && i < count && i < inv->size; i++) {
            stack_free(&items[i]);
            items[i] = stack_copy(&inv->slots[i]);
        }
        return;
    }
    for (int k = 0; k < inv->ntile; k++) {
        Nbt *t = tile_get(inv->w, inv->pos[k][0], inv->pos[k][1], inv->pos[k][2]);
        if (!t) continue;
        tile_items_save(inv->w, t, inv->slots + k * inv->per, inv->per);
        if (inv->kind == IK_HOPPER && inv->cooldown != (int)nbt_int(t, "TransferCooldown", -1))
            nbt_set_int(t, TAG_INT, "TransferCooldown", inv->cooldown);
    }
}

/* TileEntity.markDirty of the tile holding slot n (-1: IInventory.markDirty of the whole inventory, which for
 * InventoryLargeChest is the upper half's, then the lower half's). A minecart's markDirty does nothing. */
static void inv_mark_dirty(Inv *inv, int n) {
    inv_sync(inv);
    if (inv->kind == IK_CART) return;
    for (int k = 0; k < inv->ntile; k++) {
        if (n >= 0 && n / inv->per != k) continue;
        tile_mark_dirty(inv->w, inv->pos[k][0], inv->pos[k][1], inv->pos[k][2]);
    }
}

static void inv_close(Inv *inv) {
    inv_sync(inv);
    for (int i = 0; i < inv->size; i++) stack_free(&inv->slots[i]);
    inv->size = 0;
}

/* TileEntityLockableLoot: decrStackSize and setInventorySlotContents end in markDirty */
static int inv_lockable_loot(const Inv *inv) { return inv->kind == IK_CHEST || inv->kind == IK_DISPENSER || inv->kind == IK_SHULKER; }

/* IInventory.decrStackSize(n, 1) */
static ItemStack inv_decr_one(Inv *inv, int n) {
    ItemStack *s = &inv->slots[n];
    ItemStack one = stack_copy(s);
    if (stack_empty(s)) return one;
    one.count = 1;
    if (--s->count <= 0) stack_free(s);
    inv_sync(inv);
    if (inv_lockable_loot(inv)) inv_mark_dirty(inv, n);
    return one;
}

/* IInventory.setInventorySlotContents(n, s); takes ownership of s */
static void inv_set(Inv *inv, int n, ItemStack s) {
    ItemStack *cur = &inv->slots[n];
    /* TileEntityFurnace: a smelting item that is not the same item and tag restarts the cooking */
    int furnace_new = inv->kind == IK_FURNACE && n == 0 &&
                      !(!stack_empty(&s) && s.id == cur->id && s.damage == cur->damage && stack_tags_equal(&s, cur));
    stack_free(cur);
    *cur = s;
    inv_sync(inv);
    if (furnace_new) {
        Nbt *t = tile_get(inv->w, inv->pos[0][0], inv->pos[0][1], inv->pos[0][2]);
        if (t) {
            nbt_set_int(t, TAG_SHORT, "CookTimeTotal", 200);   /* getCookTime */
            nbt_set_int(t, TAG_SHORT, "CookTime", 0);
        }
        inv_mark_dirty(inv, n);
    } else if (inv_lockable_loot(inv)) {
        inv_mark_dirty(inv, n);
    }
}

static int inv_is_sided(const Inv *inv) { return inv->kind == IK_FURNACE || inv->kind == IK_BREWING || inv->kind == IK_SHULKER; }

/* ISidedInventory.getSlotsForFace */
static int inv_slots_for_face(const Inv *inv, Facing f, int *out) {
    switch (inv->kind) {
    case IK_FURNACE:
        if (f == FACE_DOWN) { out[0] = 2; out[1] = 1; return 2; }
        out[0] = f == FACE_UP ? 0 : 1;
        return 1;
    case IK_BREWING:
        if (f == FACE_UP) { out[0] = 3; return 1; }
        if (f == FACE_DOWN) { for (int i = 0; i < 4; i++) out[i] = i; return 4; }
        out[0] = 0; out[1] = 1; out[2] = 2; out[3] = 4;
        return 4;
    default:
        for (int i = 0; i < inv->size; i++) out[i] = i;
        return inv->size;
    }
}

/* IInventory.isItemValidForSlot */
static int inv_item_valid(const Inv *inv, int n, const ItemStack *s) {
    switch (inv->kind) {
    case IK_FURNACE:
        if (n == 2) return 0;
        if (n != 1) return 1;
        return furnace_is_fuel(s) || (s->id == IT_BUCKET && (stack_empty(&inv->slots[1]) || inv->slots[1].id != IT_BUCKET));
    case IK_BREWING:
        if (n == 3) return potion_helper_is_reagent(s);
        if (n == 4) return s->id == IT_BLAZE_POWDER;
        /* Forge's BrewingRecipeRegistry.isValidInput: vanilla's potions and bottle, or a mod recipe's input */
        return (s->id == IT_POTION || s->id == IT_SPLASH_POTION || s->id == IT_LINGERING_POTION || s->id == IT_GLASS_BOTTLE ||
                (mods_reg_brew_any() && mods_reg_brew_is_input(s))) &&
               stack_empty(&inv->slots[n]);
    case IK_BEACON:   /* TileEntityBeacon: the four payment items */
        return s->id == IT_EMERALD || s->id == IT_DIAMOND || s->id == IT_GOLD_INGOT || s->id == IT_IRON_INGOT;
    default: return 1;
    }
}

/* TileEntityHopper.canInsertItemInSlot */
static int inv_can_insert(const Inv *inv, const ItemStack *s, int n, int side) {
    if (!inv_item_valid(inv, n, s)) return 0;
    if (inv->kind == IK_SHULKER && side >= 0) return !(s->id >= ID_WHITE_SHULKER_BOX && s->id <= ID_BLACK_SHULKER_BOX);
    return 1;   /* furnace / brewing stand canInsertItem == isItemValidForSlot */
}

/* TileEntityHopper.canExtractItemFromSlot */
static int inv_can_extract(const Inv *inv, const ItemStack *s, int n, Facing side) {
    if (inv->kind == IK_FURNACE && side == FACE_DOWN && n == 1) return s->id == IT_WATER_BUCKET || s->id == IT_BUCKET;
    if (inv->kind == IK_BREWING && n == 3) return s->id == IT_GLASS_BOTTLE;
    return 1;
}

static int inv_empty(const Inv *inv) {
    for (int i = 0; i < inv->size; i++) if (!stack_empty(&inv->slots[i])) return 0;
    return 1;
}

static int inv_full_for(const Inv *inv, Facing side) {   /* TileEntityHopper.isInventoryFull(inv, side) */
    int slots[54];
    int n = inv_is_sided(inv) ? inv_slots_for_face(inv, side, slots) : inv->size;
    for (int i = 0; i < n; i++) {
        const ItemStack *s = &inv->slots[inv_is_sided(inv) ? slots[i] : i];
        if (stack_empty(s) || s->count != stack_max_size(s)) return 0;
    }
    return 1;
}

static int inv_empty_for(const Inv *inv, Facing side) {  /* TileEntityHopper.isInventoryEmpty(inv, side) */
    int slots[54];
    int n = inv_is_sided(inv) ? inv_slots_for_face(inv, side, slots) : inv->size;
    for (int i = 0; i < n; i++)
        if (!stack_empty(&inv->slots[inv_is_sided(inv) ? slots[i] : i])) return 0;
    return 1;
}

/* TileEntityHopper.insertStack. source may be NULL (item entity, or a dropper: neither is a hopper). side < 0 = null
 * facing. Consumes / returns stack. Nothing caps the count at the slot's stack limit: a beacon's payment slot takes
 * a hopper's emeralds one by one up to 64. */
static ItemStack insert_stack(const Inv *source, Inv *dest, ItemStack s, int n, int side) {
    if (!inv_can_insert(dest, &s, n, side)) return s;
    int moved = 0;
    int was_empty = inv_empty(dest);
    ItemStack *cur = &dest->slots[n];
    if (stack_empty(cur)) {
        inv_set(dest, n, s);
        memset(&s, 0, sizeof s);
        moved = 1;
    } else if (stack_can_combine(cur, &s)) {
        int room = stack_max_size(&s) - cur->count;
        int k = s.count < room ? s.count : room;
        s.count -= k;
        cur->count += k;
        moved = k > 0;
        if (moved) inv_sync(dest);
    }
    if (moved) {
        if (was_empty && dest->kind == IK_HOPPER && !(dest->cooldown > 8)) {   /* !mayTransfer() */
            int k = 0;
            if (source && source->kind == IK_HOPPER && dest->ticked >= source->ticked) k = 1;
            dest->cooldown = 8 - k;
        }
        inv_mark_dirty(dest, -1);
    }
    if (s.count <= 0) stack_free(&s);
    return s;
}

/* TileEntityHopper.putStackInInventoryAllSlots */
static ItemStack put_stack_all_slots(const Inv *source, Inv *dest, ItemStack s, int side) {
    if (inv_is_sided(dest) && side >= 0) {
        int slots[54];
        int n = inv_slots_for_face(dest, (Facing)side, slots);
        for (int i = 0; i < n && !stack_empty(&s); i++) s = insert_stack(source, dest, s, slots[i], side);
    } else {
        for (int i = 0; i < dest->size && !stack_empty(&s); i++) s = insert_stack(source, dest, s, i, side);
    }
    return s;
}

/* BlockDropper.dispense, the inventory branch: getInventoryAtPosition at the block in front's integer corner, then
 * putStackInInventoryAllSlots(dropper, inventory, one item, facing.getOpposite()). Returns -1 when there is no
 * inventory there (the dropper drops the item instead), 1 when the item went in, 0 when it did not. */
int tile_dropper_insert(World *w, int x, int y, int z, int side, const ItemStack *one) {
    Inv dest;
    if (!inv_at(&dest, w, (double)x, (double)y, (double)z)) return -1;
    ItemStack rest = put_stack_all_slots(NULL, &dest, stack_copy(one), side);
    int ok = stack_empty(&rest);
    stack_free(&rest);
    inv_close(&dest);
    return ok;
}

static int item_entity_alive(Entity *e, void *ctx) { (void)ctx; return e->kind == ENT_ITEM && entity_is_alive(e); }

/* ================================================================== TileEntityHopper */
static int hopper_is_full(const Inv *inv) {
    for (int i = 0; i < inv->size; i++) {
        const ItemStack *s = &inv->slots[i];
        if (stack_empty(s) || s->count != stack_max_size(s)) return 0;
    }
    return 1;
}

/* ---- a mod's tile entity with items (a Forge machine's IItemHandler): Forge's VanillaInventoryCodeHooks, which
 * TileEntityHopper asks before its own IInventory code. Each returns -1 when there is no such tile entity there. */
int  (*g_mods_tile_item_slots_hook)(World *w, int x, int y, int z, int side);
void (*g_mods_tile_item_insert_hook)(World *w, int x, int y, int z, int side, ItemStack *stack, int simulate);
void (*g_mods_tile_item_extract_hook)(World *w, int x, int y, int z, int side, int slot, int amount, int simulate,
                                      ItemStack *out);

/* VanillaInventoryCodeHooks.insertHook: one item of the first of the hopper's stacks the inventory takes whole */
static int hopper_insert_mod(World *w, Inv *self, int x, int y, int z, int side) {
    if (!g_mods_tile_item_slots_hook || !g_mods_tile_item_insert_hook || g_mods_tile_item_slots_hook(w, x, y, z, side) < 0)
        return -1;
    for (int i = 0; i < self->size; i++) {
        ItemStack *s = &self->slots[i];
        if (stack_empty(s)) continue;
        ItemStack one = stack_copy(s);
        one.count = 1;
        g_mods_tile_item_insert_hook(w, x, y, z, side, &one, 0);
        int taken = stack_empty(&one);
        stack_free(&one);
        if (taken) {
            if (--s->count <= 0) stack_free(s);
            inv_sync(self);
            return 1;
        }
    }
    return 0;
}

/* VanillaInventoryCodeHooks.extractHook: the first item a slot gives (from below) that one of the hopper's slots has
 * room for */
static int hopper_extract_mod(World *w, Inv *self, int x, int y, int z) {
    int n = g_mods_tile_item_slots_hook && g_mods_tile_item_extract_hook ? g_mods_tile_item_slots_hook(w, x, y, z, FACE_DOWN) : -1;
    if (n < 0) return -1;
    for (int i = 0; i < n; i++) {
        ItemStack got = stack_make(0, 0, 0);
        g_mods_tile_item_extract_hook(w, x, y, z, FACE_DOWN, i, 1, 1, &got);
        if (stack_empty(&got)) { stack_free(&got); continue; }
        for (int j = 0; j < self->size; j++) {
            ItemStack *d = &self->slots[j];
            if (!stack_empty(d) && !(d->count < stack_max_size(d) && d->count < 64 && stack_can_combine(d, &got))) continue;
            stack_free(&got);
            g_mods_tile_item_extract_hook(w, x, y, z, FACE_DOWN, i, 1, 0, &got);
            if (stack_empty(&got)) { stack_free(&got); return 0; }
            if (stack_empty(d)) { stack_free(d); *d = got; }
            else { d->count++; stack_free(&got); }
            inv_sync(self);
            return 1;
        }
        stack_free(&got);
    }
    return 0;
}

/* TileEntityHopper.transferItemsOut: getInventoryForHopperTransfer is the inventory at the hopper's centre moved one
 * block along its facing */
static int hopper_transfer_out(World *w, Inv *self, int x, int y, int z, int facing) {
    Inv dest;
    int modded = hopper_insert_mod(w, self, x + FACE_DX[facing], y + FACE_DY[facing], z + FACE_DZ[facing], FACE_OPPOSITE[facing]);
    if (modded >= 0) return modded;
    if (!inv_at(&dest, w, x + 0.5 + FACE_DX[facing], y + 0.5 + FACE_DY[facing], z + 0.5 + FACE_DZ[facing])) return 0;
    Facing side = FACE_OPPOSITE[facing];
    int ok = 0;
    if (!inv_full_for(&dest, side)) {
        for (int i = 0; i < self->size; i++) {
            if (stack_empty(&self->slots[i])) continue;
            ItemStack copy = stack_copy(&self->slots[i]);
            ItemStack rest = put_stack_all_slots(self, &dest, inv_decr_one(self, i), (int)side);
            if (stack_empty(&rest)) {
                stack_free(&rest);
                stack_free(&copy);
                inv_mark_dirty(&dest, -1);
                ok = 1;
                break;
            }
            stack_free(&rest);
            inv_set(self, i, copy);
        }
    }
    inv_close(&dest);
    return ok;
}

/* TileEntityHopper.pullItems: getSourceInventory is the inventory at the hopper's centre moved up a block; without
 * one, the item entities in getCaptureItems' box */
/* the IHopper's own slots: a hopper tile's are open already; a hopper minecart's are opened at the first stack put
 * into them, as EntityMinecartContainer.getStackInSlot's addLoot(null) is reached - a cart with nothing to take
 * does not roll its loot table */
static void hopper_self_open(World *w, Inv *self, Entity *cart) {
    if (!cart || self->size) return;
    int count = 0;
    ItemStack *items = minecart_inventory(cart, &count);
    memset(self, 0, sizeof *self);
    self->w = w;
    self->kind = IK_CART;
    self->cart = cart;
    self->per = self->size = items ? count : 0;
    for (int i = 0; i < self->size; i++) self->slots[i] = stack_copy(&items[i]);
}

/* pullItems for the IHopper whose getXPos / getYPos / getZPos are (hx, hy, hz): a hopper tile's centre, or a hopper
 * minecart's posX, posY + 0.5, posZ (cart != NULL, self not opened yet) */
static int hopper_pull_at(World *w, Inv *self, Entity *cart, double hx, double hy, double hz) {
    Inv src;
    if (inv_at(&src, w, hx, hy + 1.0, hz)) {
        int ok = 0;
        if (!inv_empty_for(&src, FACE_DOWN)) {
            int slots[54];
            int sided = inv_is_sided(&src);
            int n = sided ? inv_slots_for_face(&src, FACE_DOWN, slots) : src.size;
            for (int i = 0; i < n && !ok; i++) {
                int k = sided ? slots[i] : i;
                ItemStack *s = &src.slots[k];
                if (stack_empty(s) || !inv_can_extract(&src, s, k, FACE_DOWN)) continue;   /* pullItemFromSlot */
                ItemStack copy = stack_copy(s);
                hopper_self_open(w, self, cart);
                ItemStack rest = put_stack_all_slots(&src, self, inv_decr_one(&src, k), -1);
                if (stack_empty(&rest)) {
                    inv_mark_dirty(&src, -1);
                    ok = 1;
                    stack_free(&copy);
                } else {
                    inv_set(&src, k, copy);
                }
                stack_free(&rest);
            }
        }
        inv_close(&src);
        return ok;
    }
    /* getCaptureItems: AABB(x - 0.5, y, z - 0.5, x + 0.5, y + 1.5, z + 0.5) around the hopper centre */
    Entity *local[256], **items;
    int n, took = 0;
    items = world_entities_in_aabb_alloc(w, NULL, aabb(hx - 0.5, hy, hz - 0.5, hx + 0.5, hy + 1.5, hz + 0.5), item_entity_alive, NULL, local, 256, &n);
    for (int i = 0; i < n && !took; i++) {
        Entity *e = items[i];
        hopper_self_open(w, self, cart);
        ItemStack rest = put_stack_all_slots(NULL, self, stack_copy(&e->item), -1);
        if (stack_empty(&rest)) {
            stack_free(&rest);
            entity_set_dead(e);
            took = 1;
            continue;
        }
        stack_free(&e->item);
        e->item = rest;
    }
    if (items != local) free(items);
    return took;
}

static int hopper_pull(World *w, Inv *self, int x, int y, int z) {
    int modded = hopper_extract_mod(w, self, x, y + 1, z);
    if (modded >= 0) return modded;
    return hopper_pull_at(w, self, NULL, x + 0.5, y + 0.5, z + 0.5);
}

/* EntityMinecartHopper.captureDroppedItems' TileEntityHopper.pullItems(this), after Forge's extract hook (the cart's
 * own, mobs_misc.c): the same code as a hopper tile's, from the inventory at the cart's position a block up - a
 * double chest's upper (west or north) half first and none when its other half is blocked, a furnace's or brewing
 * stand's DOWN slots through canExtractItem, a minecart's above picked with World.rand, the tile's loot rolled and
 * its markDirty run - else the item entities of getCaptureItems' box. 1 when an item moved. */
int tile_hopper_cart_pull(Entity *cart) {
    if (!cart || !cart->world) return 0;
    Inv self;
    memset(&self, 0, sizeof self);
    int moved = hopper_pull_at(cart->world, &self, cart, cart->posX, cart->posY + 0.5, cart->posZ);
    if (self.size) inv_close(&self);
    return moved;
}

/* TileEntityHopper.update + updateHopper */
static void hopper_update(World *w, int x, int y, int z) {
    BState st = world_get_state(w, x, y, z);
    if (BS_ID(st) != ID_HOPPER) return;
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    TileRt *rt = rt_get(w, x, y, z);
    int cooldown = (int)nbt_int(t, "TransferCooldown", -1) - 1;
    rt->hopper_ticked = w->info.total_time;
    if (cooldown > 0) {
        nbt_set_int(t, TAG_INT, "TransferCooldown", cooldown);
        return;
    }
    int id;
    int meta = block_state_to_legacy(st, &id);
    if ((meta & 8) == 8) {                          /* BlockHopper.isEnabled */
        nbt_set_int(t, TAG_INT, "TransferCooldown", 0);
        return;
    }
    int facing = meta & 7;                          /* BlockHopper.getFacing */
    if (facing == FACE_UP || facing > 5) facing = FACE_DOWN;
    Inv self;
    inv_open_block(&self, w, x, y, z);
    self.cooldown = 0;
    self.ticked = rt->hopper_ticked;
    int moved = 0;
    if (!inv_empty(&self)) moved = hopper_transfer_out(w, &self, x, y, z, facing);
    if (!hopper_is_full(&self)) moved = hopper_pull(w, &self, x, y, z) || moved;
    if (moved) {
        self.cooldown = 8;
        inv_mark_dirty(&self, -1);
    }
    inv_close(&self);
}

/* ================================================================== TileEntityBeacon */
int beacon_valid_effect(int id) {
    switch (id) {
    case EFF_SPEED: case EFF_HASTE: case EFF_RESISTANCE: case EFF_JUMP_BOOST: case EFF_STRENGTH: case EFF_REGENERATION: return id;
    default: return 0;
    }
}

static int is_spectator_entity(const Entity *e);

/* TileEntityBeacon.updateBeacon: updateSegmentColors (levels / isComplete) + addEffectsToPlayers */
static void beacon_update_now(World *w, int x, int y, int z, Nbt *t) {
    int old = (int)nbt_int(t, "Levels", -1);
    int levels = 0, complete = 1;
    for (int yy = y + 1; yy < 256; yy++) {
        BState s = world_get_state(w, x, yy, z);
        int id = BS_ID(s);
        if (id == ID_STAINED_GLASS || id == ID_STAINED_GLASS_PANE) continue;
        if (blk_light_opacity(s) < 15 || id == B_BEDROCK) continue;
        complete = 0;
        break;
    }
    if (complete) {
        for (int n = 1; n <= 4 && y - n >= 0; n++) {
            int ok = 1;
            for (int i = x - n; i <= x + n && ok; i++)
                for (int j = z - n; j <= z + n; j++) {
                    int id = BS_ID(world_get_state(w, i, y - n, j));
                    if (id == B_EMERALD_BLOCK || id == B_GOLD_BLOCK || id == B_DIAMOND_BLOCK || id == B_IRON_BLOCK) continue;
                    ok = 0;
                    break;
                }
            if (!ok) break;
            levels = n;
        }
        if (levels == 0) complete = 0;
    }
    if (levels != old) {
        nbt_set_int(t, TAG_INT, "Levels", levels);
        mark_modified(w, x, z);
    }
    /* CriteriaTriggers.CONSTRUCT_BEACON for the (non-spectating) players in (x, y - 4, z)..(x, y, z) grown by 10 / 5 /
     * 10, whenever the level went up (a missing Levels reads 0, as readFromNBT's getInteger) */
    if (!w->is_remote && (old < 0 ? 0 : old) < levels) {
        AABB box = aabb((double)x - 10.0, (double)(y - 4) - 5.0, (double)z - 10.0, (double)x + 10.0, (double)y + 5.0, (double)z + 10.0);
        for (int i = 0; i < world_entity_count(w); i++) {
            Entity *e = world_entity_at(w, i);
            if (e->kind == ENT_PLAYER && e->player && !is_spectator_entity(e) && aabb_intersects(e->bb, box))
                adv_trigger_construct_beacon(e->player, levels);
        }
    }
    int primary = beacon_valid_effect((int)nbt_int(t, "Primary", 0));
    int secondary = beacon_valid_effect((int)nbt_int(t, "Secondary", 0));
    if (!complete || levels <= 0 || !primary) return;
    double d = (double)(levels * 10 + 10);
    int amp = levels >= 4 && primary == secondary ? 1 : 0;
    int duration = (9 + levels * 2) * 20;
    AABB box = aabb((double)x - d, (double)y - d, (double)z - d, (double)x + 1.0 + d, (double)y + 1.0 + d + 256.0, (double)z + 1.0 + d);
    int count = world_entity_count(w);
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1 && !(levels >= 4 && primary != secondary && secondary)) break;
        for (int i = 0; i < count; i++) {
            Entity *e = world_entity_at(w, i);
            /* getEntitiesWithinAABB(EntityPlayer.class): EntitySelectors.NOT_SPECTATING */
            if (e->kind != ENT_PLAYER || !e->player || is_spectator_entity(e) || !aabb_intersects(e->bb, box)) continue;
            if (pass == 0) entity_add_potion(e, primary, duration, amp, 1, 1);
            else entity_add_potion(e, secondary, duration, 0, 1, 1);
        }
    }
}

int tile_beacon_update(World *w, int x, int y, int z) {
    if (!w || BS_ID(world_get_state(w, x, y, z)) != ID_BEACON) return 0;
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t) return 0;
    if (!w->is_remote) beacon_update_now(w, x, y, z, t);
    return 1;
}

static void beacon_tick(World *w, int x, int y, int z) {
    if (w->info.total_time % 80 != 0 || BS_ID(world_get_state(w, x, y, z)) != ID_BEACON) return;
    Nbt *t = tile_get(w, x, y, z);
    if (t) beacon_update_now(w, x, y, z, t);
}

/* ================================================================== MobSpawnerBaseLogic (server side) */
/* World.getEntitiesWithinAABB(entity.getClass(), box): the entity's Java class and its subclasses - the only concrete
 * entity classes with concrete subclasses are EntityZombie (husk, zombie pigman, zombie villager), EntitySpider (cave
 * spider), EntitySlime (magma cube), EntityGuardian (elder guardian) and EntityCow (mooshroom) */
static int same_entity_class(Entity *e, void *ctx) {
    const EntityType *t = ctx;
    if (e->type == t) return 1;
    if (!e->type || !t || !t->name) return 0;
    static const char *const SUB[][2] = {
        {"minecraft:zombie", "minecraft:husk"}, {"minecraft:zombie", "minecraft:zombie_pigman"},
        {"minecraft:zombie", "minecraft:zombie_villager"}, {"minecraft:spider", "minecraft:cave_spider"},
        {"minecraft:slime", "minecraft:magma_cube"}, {"minecraft:guardian", "minecraft:elder_guardian"},
        {"minecraft:cow", "minecraft:mooshroom"},
    };
    for (size_t i = 0; i < sizeof SUB / sizeof SUB[0]; i++)
        if (!strcmp(t->name, SUB[i][0]) && entity_is_type(e, SUB[i][1])) return 1;
    return 0;
}

/* AnvilChunkLoader.readWorldEntityPos(compound, world, x, y, z, false): the entity read from the compound and set at
 * x/y/z with its own rotation, then its Passengers the same way (recursively), each riding it - none of them in the
 * world yet */
static Entity *spawner_read_entity(World *w, const Nbt *c, double x, double y, double z) {
    Entity *e = entity_create_from_nbt(w, c, 0);
    if (!e) return NULL;
    entity_set_location_and_angles(e, x, y, z, e->rotationYaw, e->rotationPitch);
    const Nbt *pl = nbt_get(c, "Passengers");
    for (int k = 0; pl && pl->type == TAG_LIST && k < pl->count; k++) {
        Entity *p = spawner_read_entity(w, pl->children[k], x, y, z);
        if (p && !entity_start_riding(p, e, 1)) entity_free(p);
    }
    return e;
}
/* the entity and its passengers, never spawned */
static void spawner_discard(Entity *e) {
    while (e->passenger_count > 0) {
        Entity *p = e->passengers[e->passenger_count - 1];
        entity_dismount(p);
        spawner_discard(p);
    }
    entity_free(e);
}
/* AnvilChunkLoader.spawnEntity: the entity, then (if it went in and is ridden) each passenger the same way */
static void spawner_spawn_entity(World *w, Entity *e) {
    world_add_entity(w, e);
    for (int k = 0; k < e->passenger_count; k++) spawner_spawn_entity(w, e->passengers[k]);
}

/* WeightedRandom.getRandomItem over SpawnPotentials entries (Weight, default 1) */
static const Nbt *spawner_pick_potential(World *w, const Nbt *pots) {
    int total = 0;
    for (int i = 0; i < pots->count; i++) {
        const Nbt *c = pots->children[i];
        if (c->type != TAG_COMPOUND) continue;
        total += nbt_get(c, "Weight") ? (int)nbt_int(c, "Weight", 1) : 1;
    }
    if (total <= 0) return NULL;
    int r = jr_next_int_n(&w->rand, total);
    for (int i = 0; i < pots->count; i++) {
        const Nbt *c = pots->children[i];
        if (c->type != TAG_COMPOUND) continue;
        r -= nbt_get(c, "Weight") ? (int)nbt_int(c, "Weight", 1) : 1;
        if (r < 0) return c;
    }
    return NULL;
}

static void spawner_set_spawn_data(Nbt *t, const Nbt *entry) {
    const Nbt *ent = nbt_get(entry, "Entity");
    Nbt *c = ent && ent->type == TAG_COMPOUND ? nbt_clone(ent) : nbt_new(TAG_COMPOUND, NULL);
    free(c->name);
    c->name = xstrdup("SpawnData");
    nbt_add(t, c);
}

/* ---- [adv] what the compound cannot show of a MobSpawnerBaseLogic ----
 * The compound is writeToNBT's picture of the logic, and different logics paint the same picture. potentialSpawns of
 * a logic that was never read from NBT (a new TileEntityMobSpawner, a generated one) is empty, and writeToNBT then
 * writes SpawnPotentials = [spawnData]; one read from NBT holds the list it read (readFromNBT clears it first, so an
 * empty or missing list reads as empty). spawnData is either an object of its own (readFromNBT's new
 * WeightedSpawnerEntity(1, SpawnData), or the constructor's pig) or one of potentialSpawns' entries itself, after
 * setNextSpawnData(WeightedRandom.getRandomItem(potentialSpawns)) in resetTimer or in a readFromNBT without
 * SpawnData. That decides what a spawn egg does - setEntityId writes the id into spawnData's compound, and so into
 * the entry it is - and whether resetTimer draws from world.rand at all:
 *   empty list         the egg's mob stays for good (writeToNBT writes it as the only potential)
 *   spawnData its own  the egg's mob spawns until the next resetTimer picks a potential again
 *   spawnData an entry the entry becomes the egg's mob too, for good
 * The state is kept in the compound's list_type, which a TAG_COMPOUND does not use and which is never saved: a
 * compound read from a chunk (or copied through the serializer) starts at SPAWNER_READ, which is resolved from its
 * contents the first time the logic needs it, as readFromNBT would have. */
static int spawner_pots_count(const Nbt *t) {
    const Nbt *pots = nbt_get(t, "SpawnPotentials");
    return pots && pots->type == TAG_LIST ? pots->count : 0;
}

/* writeToNBT's SpawnPotentials of a logic whose potentialSpawns is empty: [spawnData.toCompoundTag()], weight 1 */
static void spawner_write_own_potential(Nbt *t) {
    const Nbt *sd = nbt_get(t, "SpawnData");
    Nbt *pots = nbt_add(t, nbt_new(TAG_LIST, "SpawnPotentials"));
    pots->list_type = TAG_COMPOUND;
    Nbt *e = nbt_new(TAG_COMPOUND, NULL);
    Nbt *ent = sd && sd->type == TAG_COMPOUND ? nbt_clone(sd) : nbt_new(TAG_COMPOUND, NULL);
    free(ent->name);
    ent->name = xstrdup("Entity");
    nbt_add(e, ent);
    nbt_set_int(e, TAG_INT, "Weight", 1);
    nbt_add(pots, e);
}

/* the logic's state, with SpawnData in place (SPAWNER_READ resolved as readFromNBT does, its random pick included) */
static int spawner_link(World *w, int x, int z, Nbt *t) {
    int link = (int)t->list_type;
    if (link != SPAWNER_READ) return link;
    const Nbt *sd = nbt_get(t, "SpawnData");
    if (spawner_pots_count(t) == 0) {
        link = SPAWNER_NEW;                      /* potentialSpawns empty: spawnData is the constructor's pig or its own */
        if (!sd || sd->type != TAG_COMPOUND) {
            if (sd) nbt_remove(t, "SpawnData");
            nbt_set_string(nbt_add(t, nbt_new(TAG_COMPOUND, "SpawnData")), "id", "minecraft:pig");
        }
        spawner_write_own_potential(t);
        mark_modified(w, x, z);
    } else if (sd && sd->type == TAG_COMPOUND) {
        link = SPAWNER_OWN;
    } else {
        const Nbt *pots = nbt_get(t, "SpawnPotentials");
        const Nbt *e = spawner_pick_potential(w, pots);
        int k = 0;
        while (k < pots->count && pots->children[k] != e) k++;
        if (sd) nbt_remove(t, "SpawnData");
        if (e) spawner_set_spawn_data(t, e);
        else nbt_set_string(nbt_add(t, nbt_new(TAG_COMPOUND, "SpawnData")), "id", "minecraft:pig");
        link = e ? SPAWNER_ENTRY + k : SPAWNER_OWN;
        mark_modified(w, x, z);
    }
    t->list_type = (TagType)link;
    return link;
}

/* AnvilChunkLoader.loadEntities -> TileEntity.create: each tile entity of a chunk read from disk is made and
 * readFromNBT'd, in the list's order, with its world set - so a spawner saved without SpawnData picks its potential
 * from world.rand there and then, not at its first update */
void tile_spawners_chunk_read(World *w, Chunk *c) {
    if (!w || w->is_remote || !c || !c->tile_entities_nbt) return;
    Nbt *list = c->tile_entities_nbt;
    for (int i = 0; i < list->count; i++) {
        Nbt *t = list->children[i];
        if (t->type != TAG_COMPOUND || (int)t->list_type != SPAWNER_READ) continue;
        const Nbt *idt = nbt_get(t, "id");
        if (!idt || idt->type != TAG_STRING || !idt->str || (strcmp(idt->str, "minecraft:mob_spawner") && strcmp(idt->str, "mob_spawner"))) continue;
        spawner_link(w, (int)nbt_int(t, "x", 0), (int)nbt_int(t, "z", 0), t);
    }
}

/* MobSpawnerBaseLogic.setEntityId (ItemMonsterPlacer.onItemUse on a spawner): the id goes into spawnData's compound -
 * and so into SpawnPotentials where that compound is one of its entries, or where writeToNBT writes it as the only
 * one. rl is the egg's id as a ResourceLocation. */
void tile_spawner_set_entity_id(World *w, int x, int y, int z, const char *rl) {
    Nbt *t = tile_get(w, x, y, z);
    if (!t || !rl) return;
    int link = spawner_link(w, x, z, t);
    nbt_set_string(nbt_get(t, "SpawnData"), "id", rl);
    if (link == SPAWNER_NEW) {
        spawner_write_own_potential(t);
    } else if (link >= SPAWNER_ENTRY) {
        Nbt *pots = nbt_get(t, "SpawnPotentials");
        Nbt *e = pots && link - SPAWNER_ENTRY < pots->count ? pots->children[link - SPAWNER_ENTRY] : NULL;
        Nbt *ent = e && e->type == TAG_COMPOUND ? nbt_get(e, "Entity") : NULL;
        if (ent && ent->type == TAG_COMPOUND) nbt_set_string(ent, "id", rl);
    }
    mark_modified(w, x, z);
}

/* MobSpawnerBaseLogic.resetTimer; returns the new delay. setNextSpawnData happens only when potentialSpawns is not
 * empty - and then TileEntityMobSpawner's override calls notifyBlockUpdate(pos, state, state, 4), which sends the
 * clients the tile with its new SpawnData (the mob in the cage) */
static int spawner_reset_timer(World *w, int x, int y, int z, Nbt *t, int min, int max) {
    int delay = max <= min ? min : min + jr_next_int_n(&w->rand, max - min);
    const Nbt *pots = nbt_get(t, "SpawnPotentials");
    if (spawner_link(w, x, z, t) != SPAWNER_NEW && pots && pots->type == TAG_LIST && pots->count > 0) {
        const Nbt *e = spawner_pick_potential(w, pots);
        if (e) {
            int k = 0;
            while (k < pots->count && pots->children[k] != e) k++;
            spawner_set_spawn_data(t, e);
            t->list_type = (TagType)(SPAWNER_ENTRY + k);
            BState s = world_get_state(w, x, y, z);
            if (w->on_block_change) w->on_block_change(w->listener_ctx, x, y, z, s, s, 4);
        }
    }
    world_add_block_event(w, x, y, z, block_by_id(B_MOB_SPAWNER), 1, 0);
    mark_modified(w, x, z);
    return delay;
}

static void spawner_update(World *w, int x, int y, int z) {
    if (BS_ID(world_get_state(w, x, y, z)) != B_MOB_SPAWNER) return;
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    int delay = (int)(int16_t)nbt_int(t, "Delay", 0);   /* readFromNBT: getShort (a new tile entity writes 20, tileentity.c) */
    int min = 200, max = 800, count = 4, max_nearby = 6, player_range = 16, spawn_range = 4;
    if (nbt_get(t, "MinSpawnDelay")) {
        min = (int16_t)nbt_int(t, "MinSpawnDelay", 0);
        max = (int16_t)nbt_int(t, "MaxSpawnDelay", 0);
        count = (int16_t)nbt_int(t, "SpawnCount", 0);
    }
    if (nbt_get(t, "MaxNearbyEntities")) {
        max_nearby = (int16_t)nbt_int(t, "MaxNearbyEntities", 0);
        player_range = (int16_t)nbt_int(t, "RequiredPlayerRange", 0);
    }
    if (nbt_get(t, "SpawnRange")) spawn_range = (int16_t)nbt_int(t, "SpawnRange", 0);
    if (!world_is_any_player_within(w, x + 0.5, y + 0.5, z + 0.5, (double)player_range)) return;
    /* [adv] readFromNBT without SpawnData: a random potential, else the default pig (spawner_link) */
    spawner_link(w, x, z, t);
    Nbt *data;
    if (delay == -1) delay = spawner_reset_timer(w, x, y, z, t, min, max);
    if (delay > 0) {
        nbt_set_int(t, TAG_SHORT, "Delay", (int16_t)(delay - 1));
        return;
    }
    int spawned = 0;
    for (int i = 0; i < count; i++) {
        data = nbt_get(t, "SpawnData");
        const Nbt *pos = data ? nbt_get(data, "Pos") : NULL;
        /* getTagList("Pos", 6): a list of anything but doubles reads as empty (an empty list of any type is itself) */
        int n = pos && pos->type == TAG_LIST && pos->list_type == TAG_DOUBLE ? pos->count : 0;
        double ex, ey, ez, r1, r2;
        if (n >= 1) ex = pos->children[0]->v.d;
        else { r1 = jr_next_double(&w->rand); r2 = jr_next_double(&w->rand); ex = (double)x + (r1 - r2) * (double)spawn_range + 0.5; }
        if (n >= 2) ey = pos->children[1]->v.d;
        else ey = (double)(y + jr_next_int_n(&w->rand, 3) - 1);
        if (n >= 3) ez = pos->children[2]->v.d;
        else { r1 = jr_next_double(&w->rand); r2 = jr_next_double(&w->rand); ez = (double)z + (r1 - r2) * (double)spawn_range + 0.5; }
        const char *name = data ? nbt_string(data, "id", NULL) : NULL;
        const EntityType *type = name && name[0] ? entity_type_by_name(name) : NULL;
        Entity *e = type && !(type->flags & ETF_UNKNOWN) ? spawner_read_entity(w, data, ex, ey, ez) : NULL;
        if (!e) {                                   /* createEntityFromNBT == null: return (no timer reset) */
            nbt_set_int(t, TAG_SHORT, "Delay", 0);
            return;
        }
        /* getEntitiesWithinAABB(entity.getClass(), ...).size(): every one, however many (MaxNearbyEntities may be
         * above any fixed cap) */
        Entity *local[256];
        int nn;
        AABB box = aabb_grow(aabb(x, y, z, x + 1, y + 1, z + 1), spawn_range, spawn_range, spawn_range);
        Entity **near = world_entities_in_aabb_all(w, box, same_entity_class, (void *)e->type, local, 256, &nn);
        if (near != local) free(near);
        if (nn >= max_nearby) {
            spawner_discard(e);
            delay = spawner_reset_timer(w, x, y, z, t, min, max);
            nbt_set_int(t, TAG_SHORT, "Delay", (int16_t)delay);
            return;
        }
        entity_set_location_and_angles(e, e->posX, e->posY, e->posZ, jr_next_float(&w->rand) * 360.0f, 0.0f);
        int mob = e->lv && e->lv->is_mob;
        if (mob) {
            const EntityVT *vt = entity_vt(e);
            if ((vt->can_spawn_here && !vt->can_spawn_here(e)) || (vt->is_not_colliding && !vt->is_not_colliding(e))) {
                spawner_discard(e);
                continue;
            }
        }
        const Nbt *idtag = nbt_get(data, "id");
        if (data->count == 1 && idtag && idtag->type == TAG_STRING && mob) entity_after_spawn_init(e);
        spawner_spawn_entity(w, e);
        world_play_event(w, NULL, 2004, x, y, z, 0);
        if (mob) living_spawn_explosion_particles(e);
        spawned = 1;
    }
    if (spawned) delay = spawner_reset_timer(w, x, y, z, t, min, max);
    nbt_set_int(t, TAG_SHORT, "Delay", (int16_t)delay);
}

/* ================================================================== daylight detector / end gateway */
static void daylight_tick(World *w, int x, int y, int z) {
    if (w->info.total_time % 20 == 0) daylight_detector_update_power(w, x, y, z);
}

int *tile_gateway_cooldown(World *w, int x, int y, int z) { return &rt_get(w, x, y, z)->gateway_cooldown; }

static void gateway_update(World *w, int x, int y, int z) {
    if (BS_ID(world_get_state(w, x, y, z)) != ID_END_GATEWAY) return;
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    TileRt *rt = rt_get(w, x, y, z);
    int64_t age = nbt_int(t, "Age", 0);
    int spawning = age < 200, cooling = rt->gateway_cooldown > 0;
    age++;
    if (cooling) {
        rt->gateway_cooldown--;
    } else {
        /* TileEntityEndGateway.teleportEntity. The teleport can make tile entities (an exit gateway) and so move this
         * cache entry: it works on a copy of the cooldown, written back through a fresh lookup */
        int cooldown = rt->gateway_cooldown;
        end_gateway_teleport(w, x, y, z, &cooldown);
        rt = rt_get(w, x, y, z);
        rt->gateway_cooldown = cooldown;
        if (age % 2400 == 0) {              /* triggerCooldown */
            rt->gateway_cooldown = 40;
            world_add_block_event(w, x, y, z, block_by_id(ID_END_GATEWAY), 1, 0);
        }
        t = tile_get(w, x, y, z);           /* the teleport may have created tile entities */
        if (!t) return;
    }
    nbt_set_int(t, TAG_LONG, "Age", age);
    if (spawning != (age < 200) || cooling != (rt->gateway_cooldown > 0)) tile_mark_dirty(w, x, y, z);   /* markDirty */
}

/* ================================================================== chests, ender chests, shulker boxes */
static int is_shulker_id(int id) { return id >= B_SHULKER_FIRST && id <= B_SHULKER_LAST; }
static int is_spectator_entity(const Entity *e) {
    return e && e->kind == ENT_PLAYER && e->player && e->player->game_type == 3;
}
static float sound_pitch(World *w) { return jr_next_float(&w->rand) * 0.1f + 0.9f; }

/* EntityPlayer.openContainer, as far as TileEntityChest's resync asks about it: the chest halves of the ContainerChest
 * each player has open (its lowerChestInventory, the chest or the InventoryLargeChest of both halves), kept from the
 * screens' open and close calls below. Players are told apart by entity id. */
typedef struct { World *w; int entity_id, n; int pos[2][3]; } ChestView;
static ChestView *g_views;
static int g_view_count, g_view_cap;

static ChestView *chest_view(World *w, int entity_id, int create) {
    for (int i = 0; i < g_view_count; i++) if (g_views[i].w == w && g_views[i].entity_id == entity_id) return &g_views[i];
    if (!create) return NULL;
    if (g_view_count == g_view_cap) {
        g_view_cap = g_view_cap ? g_view_cap * 2 : 8;
        g_views = xrealloc(g_views, sizeof *g_views * (size_t)g_view_cap);
    }
    ChestView *v = &g_views[g_view_count++];
    memset(v, 0, sizeof *v);
    v->w = w;
    v->entity_id = entity_id;
    return v;
}
static void chest_view_set(World *w, Entity *player, int x, int y, int z, int open) {
    if (!player || player->kind != ENT_PLAYER) return;
    ChestView *v = chest_view(w, player->id, open);
    if (!v) return;
    for (int k = 0; k < v->n; k++) {
        if (v->pos[k][0] != x || v->pos[k][1] != y || v->pos[k][2] != z) continue;
        if (open) return;
        v->pos[k][0] = v->pos[v->n - 1][0]; v->pos[k][1] = v->pos[v->n - 1][1]; v->pos[k][2] = v->pos[v->n - 1][2];
        v->n--;
        break;
    }
    if (open && v->n < 2) { v->pos[v->n][0] = x; v->pos[v->n][1] = y; v->pos[v->n][2] = z; v->n++; }
    if (!v->n) *v = g_views[--g_view_count];
}
/* The tile entity at a position went (the block was broken or replaced): no player's openContainer can show it any
 * more - a chest placed there later is another TileEntity, which the resync does not count them for. The screen's
 * close comes after the block is gone and finds nothing to close. Only the server keeps views. */
static void chest_views_drop_at(World *w, int x, int y, int z) {
    for (int i = 0; i < g_view_count; ) {
        ChestView *v = &g_views[i];
        if (v->w == w)
            for (int k = 0; k < v->n; k++) {
                if (v->pos[k][0] != x || v->pos[k][1] != y || v->pos[k][2] != z) continue;
                v->pos[k][0] = v->pos[v->n - 1][0]; v->pos[k][1] = v->pos[v->n - 1][1]; v->pos[k][2] = v->pos[v->n - 1][2];
                v->n--;
                break;
            }
        if (!v->n) *v = g_views[--g_view_count];
        else i++;
    }
}
static int chest_viewer(Entity *e, void *ctx) {
    const int *p = ctx;
    if (e->kind != ENT_PLAYER || is_spectator_entity(e)) return 0;   /* EntitySelectors.NOT_SPECTATING */
    ChestView *v = chest_view(e->world, e->id, 0);
    for (int k = 0; v && k < v->n; k++) if (v->pos[k][0] == p[0] && v->pos[k][1] == p[1] && v->pos[k][2] == p[2]) return 1;
    return 0;
}

/* TileEntityChest.openInventory / closeInventory, TileEntityEnderChest.openChest / closeChest (via
 * InventoryEnderChest), TileEntityShulkerBox.openInventory / closeInventory. delta > 0 opens, otherwise closes.
 * A double chest's GUI (InventoryLargeChest) calls this once per half. */
void tile_container_use(World *w, int x, int y, int z, int delta, Entity *player) {
    if (!w || w->is_remote) return;
    int id = BS_ID(world_get_state(w, x, y, z));
    const Block *b = block_by_id(id);
    int open = delta > 0;
    if (!tile_get_or_create(w, x, y, z)) return;
    if (id == B_CHEST || id == B_TRAPPED_CHEST) {
        chest_view_set(w, player, x, y, z, open);   /* the player's openContainer, spectator or not */
        if (is_spectator_entity(player)) return;
        TileRt *rt = rt_get(w, x, y, z);
        if (open && rt->players_using < 0) rt->players_using = 0;
        rt->players_using += open ? 1 : -1;
        world_add_block_event(w, x, y, z, b, 1, rt->players_using);
        world_notify_neighbors(w, x, y, z, b, 0);
        if (id == B_TRAPPED_CHEST) world_notify_neighbors(w, x, y - 1, z, b, 0);
    } else if (id == B_ENDER_CHEST) {
        TileRt *rt = rt_get(w, x, y, z);
        rt->players_using += open ? 1 : -1;
        world_add_block_event(w, x, y, z, b, 1, rt->players_using);
    } else if (is_shulker_id(id)) {
        if (is_spectator_entity(player)) return;
        TileRt *rt = rt_get(w, x, y, z);
        if (open && rt->players_using < 0) rt->players_using = 0;
        rt->players_using += open ? 1 : -1;
        int n = rt->players_using;
        world_add_block_event(w, x, y, z, b, 1, n);
        if (open ? n == 1 : n <= 0)
            world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, open ? "block.shulker_box.open" : "block.shulker_box.close",
                             SC_BLOCKS, 0.5f, sound_pitch(w));
    }
}

/* TileEntityChest.numPlayersUsing (BlockChest.getWeakPower for the trapped chest) */
int tile_chest_viewers(World *w, int x, int y, int z) {
    int id = BS_ID(world_get_state(w, x, y, z));
    if (id != B_CHEST && id != B_TRAPPED_CHEST) return 0;
    return rt_get(w, x, y, z)->players_using;
}

/* BlockContainer.eventReceived -> TileEntity.receiveClientEvent. Returns 0 when there is no tile entity or the tile
 * does not handle the event (TileEntity.receiveClientEvent returns false). */
int tile_receive_client_event(World *w, int x, int y, int z, int id, int param) {
    int bid = BS_ID(world_get_state(w, x, y, z));
    if (bid == B_CHEST || bid == B_TRAPPED_CHEST || bid == B_ENDER_CHEST) {
        if (id != 1) return 0;
        rt_get(w, x, y, z)->players_using = param;
        return 1;
    }
    if (is_shulker_id(bid)) {
        if (id != 1) return 0;
        TileRt *rt = rt_get(w, x, y, z);
        rt->players_using = param;
        if (param == 0) rt->shulker_status = SHULKER_CLOSING;
        if (param == 1) rt->shulker_status = SHULKER_OPENING;
        return 1;
    }
    if (!tile_get(w, x, y, z)) return 0;
    if (bid == B_BEACON && id == 1) { tile_beacon_update(w, x, y, z); return 1; }
    if (bid == ID_END_GATEWAY && id == 1) { rt_get(w, x, y, z)->gateway_cooldown = 40; return 1; }
    return 0;
}

/* TileEntityChest.update / TileEntityEnderChest.update: the resync, lid angle and the open / close sounds. A chest
 * that thinks it is open recounts its viewers every 200 ticks (offset by its position): the players, spectators
 * left out, whose bounding box meets the block grown by 5 and whose open ContainerChest shows this chest - so a
 * viewer who stepped more than 5 blocks away stops counting. The trapped chest's neighbours are not told. An ender
 * chest instead repeats its block event 1 with numPlayersUsing every 20 ticks. */
static void chest_update(World *w, int x, int y, int z) {
    int id = BS_ID(world_get_state(w, x, y, z));
    int ender = id == B_ENDER_CHEST;
    if (!ender && id != B_CHEST && id != B_TRAPPED_CHEST) return;
    TileRt *rt = rt_get(w, x, y, z);
    ++rt->ticks_since_sync;
    if (ender) {
        if (rt->ticks_since_sync % 20 * 4 == 0) world_add_block_event(w, x, y, z, block_by_id(id), 1, rt->players_using);
    } else if (!w->is_remote && rt->players_using != 0 && (rt->ticks_since_sync + x + y + z) % 200 == 0) {
        int pos[3] = {x, y, z};
        AABB box = aabb((double)((float)x - 5.0f), (double)((float)y - 5.0f), (double)((float)z - 5.0f),
                        (double)((float)(x + 1) + 5.0f), (double)((float)(y + 1) + 5.0f), (double)((float)(z + 1) + 5.0f));
        Entity *local[64], **found;
        int n;   /* the whole count, however many */
        found = world_entities_in_aabb_alloc(w, NULL, box, chest_viewer, pos, local, 64, &n);
        if (found != local) free(found);
        rt->players_using = n;
        rt = rt_get(w, x, y, z);
    }
    /* checkForAdjacentChests: the half with a chest of the same type at -X or -Z stays silent */
    int xpos = 0, zpos = 0, neg = 0;
    if (!ender) {
        xpos = BS_ID(world_get_state(w, x + 1, y, z)) == id;
        zpos = BS_ID(world_get_state(w, x, y, z + 1)) == id;
        neg = BS_ID(world_get_state(w, x - 1, y, z)) == id || BS_ID(world_get_state(w, x, y, z - 1)) == id;
    }
    double sx = x + 0.5 + (xpos ? 0.5 : 0.0), sz = z + 0.5 + (zpos ? 0.5 : 0.0);
    const char *open_snd = ender ? "block.enderchest.open" : "block.chest.open";
    const char *close_snd = ender ? "block.enderchest.close" : "block.chest.close";
    int n = rt->players_using;
    rt->lid_prev = rt->lid;
    if (n > 0 && rt->lid == 0.0f && !neg) world_play_sound(w, NULL, sx, y + 0.5, sz, open_snd, SC_BLOCKS, 0.5f, sound_pitch(w));
    if ((n == 0 && rt->lid > 0.0f) || (n > 0 && rt->lid < 1.0f)) {
        float before = rt->lid;
        rt->lid += n > 0 ? 0.1f : -0.1f;
        if (rt->lid > 1.0f) rt->lid = 1.0f;
        if (rt->lid < 0.5f && before >= 0.5f && !neg)
            world_play_sound(w, NULL, sx, y + 0.5, sz, close_snd, SC_BLOCKS, 0.5f, sound_pitch(w));
        if (rt->lid < 0.0f) rt->lid = 0.0f;
    }
}

/* TileEntityShulkerBox.getBoundingBox(facing).contract(opposite) = getTopBoundingBox, in world coordinates */
static AABB shulker_top_box(int x, int y, int z, Facing f, float progress) {
    float p = 0.5f * progress;
    AABB b = aabb(0, 0, 0, 1, 1, 1);
    double ex = (double)(p * (float)FACE_DX[f]), ey = (double)(p * (float)FACE_DY[f]), ez = (double)(p * (float)FACE_DZ[f]);
    if (ex < 0) b.minX += ex; else b.maxX += ex;             /* AxisAlignedBB.expand */
    if (ey < 0) b.minY += ey; else b.maxY += ey;
    if (ez < 0) b.minZ += ez; else b.maxZ += ez;
    Facing o = FACE_OPPOSITE[f];                              /* contract(opposite offsets) */
    double cx = FACE_DX[o], cy = FACE_DY[o], cz = FACE_DZ[o];
    if (cx < 0) b.minX -= cx; else if (cx > 0) b.maxX -= cx;
    if (cy < 0) b.minY -= cy; else if (cy > 0) b.maxY -= cy;
    if (cz < 0) b.minZ -= cz; else if (cz > 0) b.maxZ -= cz;
    return aabb_offset(b, x, y, z);
}

/* TileEntityShulkerBox.moveCollidedEntities */
/* getEntitiesWithinAABBExcludingEntity (EntitySelectors.NOT_SPECTATING) and getPushReaction() != IGNORE: not an area
 * effect cloud or a marker armour stand (whose preventEntitySpawning is off) */
static int shulker_pushable(Entity *e, void *ctx) {
    (void)ctx;
    if (is_spectator_entity(e) || entity_is_type(e, "area_effect_cloud")) return 0;
    return !(entity_is_type(e, "armor_stand") && !e->prevent_spawning);
}
static void shulker_move_entities(World *w, int x, int y, int z, float progress) {
    BState s = world_get_state(w, x, y, z);
    if (!is_shulker_id(BS_ID(s))) return;
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    AABB box = shulker_top_box(x, y, z, f, progress);
    Entity *local[256], **list;
    int n;
    list = world_entities_in_aabb_alloc(w, NULL, box, shulker_pushable, NULL, local, 256, &n);
    for (int i = 0; i < n; i++) {
        Entity *e = list[i];
        double d = 0.0;
        int positive = FACE_DX[f] + FACE_DY[f] + FACE_DZ[f] > 0;
        switch (f) {
        case FACE_WEST: case FACE_EAST: d = positive ? box.maxX - e->bb.minX : e->bb.maxX - box.minX; break;
        case FACE_DOWN: case FACE_UP: d = positive ? box.maxY - e->bb.minY : e->bb.maxY - box.minY; break;
        default: d = positive ? box.maxZ - e->bb.minZ : e->bb.maxZ - box.minZ; break;
        }
        d += 0.01;
        entity_move(e, 3, d * FACE_DX[f], d * FACE_DY[f], d * FACE_DZ[f]);   /* MoverType.SHULKER_BOX (3: a shulker teleports, entity.c) */
    }
    if (list != local) free(list);
}

/* TileEntityShulkerBox.update / updateAnimation */
static void shulker_update(World *w, int x, int y, int z) {
    if (!is_shulker_id(BS_ID(world_get_state(w, x, y, z)))) return;
    TileRt *rt = rt_get(w, x, y, z);
    rt->shulker_progress_old = rt->shulker_progress;
    switch (rt->shulker_status) {
    case SHULKER_CLOSED: rt->shulker_progress = 0.0f; break;
    case SHULKER_OPENING:
        rt->shulker_progress += 0.1f;
        if (rt->shulker_progress >= 1.0f) {
            shulker_move_entities(w, x, y, z, rt->shulker_progress);
            rt = rt_get(w, x, y, z);
            rt->shulker_status = SHULKER_OPENED;
            rt->shulker_progress = 1.0f;
        }
        break;
    case SHULKER_CLOSING:
        rt->shulker_progress -= 0.1f;
        if (rt->shulker_progress <= 0.0f) { rt->shulker_status = SHULKER_CLOSED; rt->shulker_progress = 0.0f; }
        break;
    case SHULKER_OPENED: rt->shulker_progress = 1.0f; break;
    }
    if (rt->shulker_status == SHULKER_OPENING || rt->shulker_status == SHULKER_CLOSING)
        shulker_move_entities(w, x, y, z, rt->shulker_progress);
}

/* TileEntityShulkerBox.getAnimationStatus; -1 without a shulker box */
int tile_shulker_animation_status(World *w, int x, int y, int z) {
    if (!is_shulker_id(BS_ID(world_get_state(w, x, y, z)))) return -1;
    return rt_get(w, x, y, z)->shulker_status;
}
/* TileEntityShulkerBox.getProgress(partialTicks) */
float tile_shulker_progress(World *w, int x, int y, int z, float partial) {
    if (!w || !is_shulker_id(BS_ID(world_get_state(w, x, y, z)))) return 0.0f;
    TileRt *rt = rt_get(w, x, y, z);
    return rt->shulker_progress_old + (rt->shulker_progress - rt->shulker_progress_old) * partial;
}
/* BlockShulkerBox.onBlockHarvested: setDestroyedByCreativePlayer + fillWithLoot(player) */
void tile_shulker_on_harvested(World *w, int x, int y, int z, Entity *player) {
    if (!is_shulker_id(BS_ID(world_get_state(w, x, y, z)))) return;
    rt_get(w, x, y, z)->shulker_creative = player && entity_is_creative(player);
    tile_fill_loot(w, x, y, z, player);
}
/* Read from BlockShulkerBox.breakBlock, which world.c runs after the new block is already in place. */
int tile_shulker_destroyed_by_creative(World *w, int x, int y, int z) { return rt_get(w, x, y, z)->shulker_creative; }

/* world_close (through blocks_redstone_forget_world): every runtime entry and chest view of a closed World goes, so a
 * World allocated later at the same address starts from nothing */
void tile_tick_forget_world(World *w) {
    TileRtTable *t = w->tile_rt;
    if (t) {
        free(t->tab);
        free(t->ticks.v);
        free(t->others.v);
        free(t->found.v);
        free(t->snap.v);
        free(t->found_others.v);
        free(t);
        w->tile_rt = NULL;
    }
    for (int i = 0; i < g_view_count; )
        if (g_views[i].w == w) g_views[i] = g_views[--g_view_count];
        else i++;
}

/* A new TileEntity replaces the old one when the block changes: forget the transient fields of the old one. */
void tile_rt_reset(World *w, int x, int y, int z) {
    if (!w->is_remote && g_view_count) chest_views_drop_at(w, x, y, z);
    TileRtTable *t = w->tile_rt;
    if (!t || !t->cap) return;
    unsigned h = rt_hash(w, x, y, z) & (unsigned)(t->cap - 1);
    while (t->tab[h].used) {
        TileRt *e = &t->tab[h];
        if (e->x == x && e->y == y && e->z == z) {
            rt_clear(e);
            return;
        }
        h = (h + 1) & (unsigned)(t->cap - 1);
    }
}

/* ================================================================== TileEntityPiston progress
 * readFromNBT sets progress = lastProgress = NBT "progress"; writeToNBT stores lastProgress. The update itself lives
 * with the rest of the piston code (blocks_redstone.c block_piston_tile_update). */
void tile_piston_progress(World *w, int x, int y, int z, float *last, float *progress) {
    TileRt *rt = rt_get_current(w, x, y, z);
    if (!rt->piston_init) {
        Nbt *t = tile_get(w, x, y, z);
        rt->piston_last = rt->piston_progress = t ? (float)nbt_double(t, "progress", 0.0) : 0.0f;
        rt->piston_init = 1;
    }
    *last = rt->piston_last;
    *progress = rt->piston_progress;
}
int tile_piston_actual(World *w, int x, int y, int z, BState *out) {
    TileRt *rt = rt_get_current(w, x, y, z);
    if (!rt->piston_has_actual) return 0;
    *out = rt->piston_actual;
    return 1;
}
void tile_piston_set_actual(World *w, int x, int y, int z, BState s) {
    TileRt *rt = rt_get_current(w, x, y, z);
    rt->piston_actual = s;
    rt->piston_has_actual = 1;
}
void tile_piston_set_progress(World *w, int x, int y, int z, float last, float progress) {
    TileRt *rt = rt_get_current(w, x, y, z);
    rt->piston_last = last;
    rt->piston_progress = progress;
    rt->piston_init = 1;
    Nbt *t = tile_get(w, x, y, z);
    if (t && nbt_double(t, "progress", -1.0) != (double)last) {
        nbt_set_double(t, TAG_FLOAT, "progress", (double)last);
        mark_modified(w, x, z);
    }
}

/* ================================================================== World.tickableTileEntities */
enum { TK_NONE, TK_BREWING, TK_HOPPER, TK_BEACON, TK_SPAWNER, TK_DAYLIGHT, TK_GATEWAY, TK_CHEST, TK_SHULKER, TK_PISTON,
       TK_FURNACE, TK_MOD };   /* TK_MOD: a Forge or Lua mod's ITickable tile (mods_tiles.c) */
int  (*g_mods_tile_record_hook)(World *w, const Nbt *record);
void (*g_mods_tile_tick_at_hook)(World *w, int x, int y, int z);

static int tick_kind(const char *id) {
    if (!id) return TK_NONE;
    if (!strncmp(id, "minecraft:", 10)) {
        id += 10;
        if (!strcmp(id, "hopper")) return TK_HOPPER;
        if (!strcmp(id, "furnace")) return TK_FURNACE;
        if (!strcmp(id, "brewing_stand")) return TK_BREWING;
        if (!strcmp(id, "beacon")) return TK_BEACON;
        if (!strcmp(id, "mob_spawner")) return TK_SPAWNER;
        if (!strcmp(id, "daylight_detector")) return TK_DAYLIGHT;
        if (!strcmp(id, "end_gateway")) return TK_GATEWAY;
        if (!strcmp(id, "chest") || !strcmp(id, "ender_chest")) return TK_CHEST;
        if (!strcmp(id, "shulker_box")) return TK_SHULKER;
        if (!strcmp(id, "piston")) return TK_PISTON;
        return TK_NONE;
    }
    return TK_NONE;   /* pre-1.11 ids were renamed by the data fixer (TileEntityId) when the chunk was read */
}

static void tl_push(TickList *l, const TickRef *r) {
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 64; l->v = xrealloc(l->v, sizeof *l->v * (size_t)l->cap); }
    l->v[l->n++] = *r;
}

/* whether l (key order) holds the tile entity r: its key, at its position */
static int tl_has(const TickList *l, const TickRef *r) {
    int lo = 0, hi = l->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (l->v[mid].key < r->key) lo = mid + 1; else hi = mid;
    }
    for (int i = lo; i < l->n && l->v[i].key == r->key; i++)
        if (l->v[i].x == r->x && l->v[i].y == r->y && l->v[i].z == r->z) return 1;
    return 0;
}

/* found (in the order the scan met them) into l, both by key: equal keys keep l's first, then found's own order */
static int tick_ref_cmp(const void *a, const void *b) {
    const TickRef *p = a, *q = b;
    if (p->key != q->key) return p->key < q->key ? -1 : 1;
    return (p->kind >> 8) - (q->kind >> 8);   /* the scan order, kept in the high bits while sorting */
}
static void tl_merge(TickList *l, TickList *found) {
    if (!found->n) return;
    for (int i = 0; i < found->n; i++) found->v[i].kind |= i << 8;
    if (found->n > 1) qsort(found->v, (size_t)found->n, sizeof *found->v, tick_ref_cmp);
    for (int i = 0; i < found->n; i++) found->v[i].kind &= 0xFF;
    if (!l->n || found->v[0].key >= l->v[l->n - 1].key) {   /* the usual case: tile entities made since */
        for (int i = 0; i < found->n; i++) tl_push(l, &found->v[i]);
    } else {
        int n = l->n + found->n, a = l->n - 1, b = found->n - 1;
        if (n > l->cap) { l->cap = n * 2; l->v = xrealloc(l->v, sizeof *l->v * (size_t)l->cap); }
        for (int k = n - 1; k >= 0; k--) {
            if (b < 0 || (a >= 0 && l->v[a].key > found->v[b].key)) l->v[k] = l->v[a--];
            else l->v[k] = found->v[b--];
        }
        l->n = n;
    }
    found->n = 0;
}

/* [simperf] World.tickableTileEntities kept from tick to tick. It used to be rebuilt every pass from every loaded
 * chunk's TileEntities (an id lookup and string compares, three position lookups and the order key per compound, then
 * a sort by key); now a chunk's list is read again only after it changed (Chunk.te_gen, tileentity.c), and what it
 * holds joins the list in key order. The pass ticks exactly what the rebuild ticked:
 *  - the same set: every compound of a loaded chunk with a valid order key and a tickable kind. A chunk not changed
 *    since its last scan holds nothing the list lacks (keys come only with a change: tile_order_assign, a new
 *    compound, a loaded chunk), and an entry whose compound is gone at the start of the pass is dropped then - it
 *    can only come back with a change of its chunk, which scans it again;
 *  - in the same order: by order key, which is World.tickableTileEntities' (addTileEntity appends, a tile entity put
 *    back keeps its place);
 *  - a compound without a key gets one in the same order as before: a changed chunk is scanned in the chunk hash's
 *    order and its list's, as every chunk was;
 *  - a mod's tile (g_mods_tile_record_hook, which looks at the record and the block at it) is asked every pass, as
 *    before: the keyed ones through `others`, the ones without a key by scanning their chunk again every pass while
 *    the hook is set; a change of the hook scans every chunk again.
 * The checks made while the pass runs (isBlockLoaded, the border, isInvalid through tile_get) are unchanged, and the
 * bookkeeping before it looks chunks up without touching Chunk.unload_queued (world_chunk_peek), as the rebuild did. */
static void tick_scan(World *w, TileRtTable *t, int client) {
    void *hook = client ? NULL : (void *)(uintptr_t)g_mods_tile_record_hook;
    int full = hook != t->hook_seen;
    if (full && !hook) t->others.n = 0;
    t->hook_seen = hook;
    for (int i = 0; i < w->chunk_hash_cap; i++) {
        for (Chunk *c = w->chunk_hash[i]; c; c = c->hash_next) {
            Nbt *list = c->tile_entities_nbt;
            if (!full && c->te_scanned == c->te_gen + 1 && c->te_scan_children == (list ? (void *)list->children : NULL) &&
                c->te_scan_count == (list ? list->count : 0))
                continue;
            int again = 0;
            for (int k = 0; list && k < list->count; k++) {
                Nbt *te = list->children[k];
                const Nbt *idt = te->type == TAG_COMPOUND ? nbt_get(te, "id") : NULL;
                int kind = idt && idt->type == TAG_STRING ? tick_kind(idt->str) : TK_NONE;
                if (client && kind != TK_PISTON && kind != TK_SHULKER) continue;
                if (te->type != TAG_COMPOUND) continue;   /* no key can be kept on it */
                TickRef r;
                r.x = (int)nbt_int(te, "x", 0);
                r.y = (int)nbt_int(te, "y", 0);
                r.z = (int)nbt_int(te, "z", 0);
                r.kind = kind;
                r.key = tile_order_key(te, r.x, r.y, r.z);
                if (kind == TK_NONE) {
                    if (!hook) continue;
                    if (r.key) {
                        r.kind = TK_MOD;   /* maybe: the hook is asked when the pass starts */
                        if (!tl_has(&t->others, &r)) tl_push(&t->found_others, &r);
                        continue;
                    }
                    again = 1;   /* the hook may take it on a later pass: look again then */
                    if (!g_mods_tile_record_hook(w, te)) continue;
                    tile_order_assign(w, te, r.x, r.y, r.z);
                    r.key = tile_order_key(te, r.x, r.y, r.z);
                    r.kind = TK_MOD;
                    tl_push(&t->found_others, &r);
                    continue;
                }
                /* a compound some path added without World.setTileEntity's bookkeeping joins the list now */
                if (!r.key) { tile_order_assign(w, te, r.x, r.y, r.z); r.key = tile_order_key(te, r.x, r.y, r.z); }
                if (!tl_has(&t->ticks, &r)) tl_push(&t->found, &r);
            }
            c->te_scanned = again ? c->te_gen : c->te_gen + 1;
            c->te_scan_children = list ? (void *)list->children : NULL;
            c->te_scan_count = list ? list->count : 0;
        }
    }
    tl_merge(&t->ticks, &t->found);
    tl_merge(&t->others, &t->found_others);
}

/* the compound of c's list at x/y/z that has the order key: tile_peek's (the first there), else - a list holding two
 * compounds for one position - one further down */
static Nbt *tick_find(Chunk *c, const TickRef *r) {
    Nbt *te = tile_peek(c, r->x, r->y, r->z);
    if (!te || tile_order_key(te, r->x, r->y, r->z) == r->key) return te;
    Nbt *list = c->tile_entities_nbt;
    for (int k = 0; k < list->count; k++) {
        Nbt *o = list->children[k];
        if (o->type == TAG_COMPOUND && tile_order_key(o, r->x, r->y, r->z) == r->key && nbt_int(o, "x", 0) == r->x &&
            nbt_int(o, "y", 0) == r->y && nbt_int(o, "z", 0) == r->z)
            return o;
    }
    return NULL;
}

/* the pass's tile entities, in key order: those whose compound is there now; entries whose compound is gone leave */
static void tick_snapshot(World *w, TileRtTable *t) {
    TickList *s = &t->snap;
    s->n = 0;
    int a = 0, b = 0, ka = 0, kb = 0;
    int mods = t->hook_seen != NULL && g_mods_tile_record_hook != NULL;
    while (a < t->ticks.n || (mods && b < t->others.n)) {
        int from_others = !(a < t->ticks.n) || (mods && b < t->others.n && t->others.v[b].key < t->ticks.v[a].key);
        TickRef r = from_others ? t->others.v[b++] : t->ticks.v[a++];
        Chunk *c = world_chunk_peek(w, r.x >> 4, r.z >> 4);
        Nbt *te = c ? tick_find(c, &r) : NULL;
        if (!te) continue;   /* gone (or another tile entity there now) */
        if (from_others) {
            t->others.v[kb++] = r;
            if (!g_mods_tile_record_hook(w, te)) continue;
        } else {
            t->ticks.v[ka++] = r;
        }
        tl_push(s, &r);
    }
    t->ticks.n = ka;
    if (mods) t->others.n = kb;
}

/* World.updateEntities, the tile entity half: every ITickable tile entity in World.tickableTileEntities order (the
 * order keys of tileentity.c), when it is still valid, its block is loaded and the world border contains it. A tile
 * entity removed during the pass is skipped, and one made during the pass (World.addedTileEntityList, which a
 * replaced one also lands in) first ticks in the next pass. */
void tile_entities_tick(World *w) {
    if (!w || w->is_remote || !w->chunk_hash) return;
    TileRtTable *t = rt_table(w);
    tick_scan(w, t, 0);
    tick_snapshot(w, t);
    for (int i = 0; i < t->snap.n; i++) {
        const TickRef *r = &t->snap.v[i];
        if (!world_is_chunk_loaded(w, r->x >> 4, r->z >> 4)) continue;   /* isBlockLoaded: unloaded by an earlier update */
        if (!world_border_allows(w, r->x, r->z)) continue;                     /* worldBorder.contains(pos) */
        if (tile_order_key(tile_get(w, r->x, r->y, r->z), r->x, r->y, r->z) != r->key) continue;   /* isInvalid */
        rt_sync(w, r->x, r->y, r->z, r->key);
        switch (r->kind) {
        case TK_FURNACE: tile_furnace_update(w, r->x, r->y, r->z); break;
        case TK_BREWING: brewing_update(w, r->x, r->y, r->z); break;
        case TK_HOPPER: hopper_update(w, r->x, r->y, r->z); break;
        case TK_BEACON: beacon_tick(w, r->x, r->y, r->z); break;
        case TK_SPAWNER: spawner_update(w, r->x, r->y, r->z); break;
        case TK_DAYLIGHT: daylight_tick(w, r->x, r->y, r->z); break;
        case TK_GATEWAY: gateway_update(w, r->x, r->y, r->z); break;
        case TK_CHEST: chest_update(w, r->x, r->y, r->z); break;
        case TK_SHULKER: shulker_update(w, r->x, r->y, r->z); break;
        case TK_PISTON: block_piston_tile_update(w, r->x, r->y, r->z); break;
        case TK_MOD: if (g_mods_tile_tick_at_hook) g_mods_tile_tick_at_hook(w, r->x, r->y, r->z); break;
        default: break;
        }
    }
    dragon_fight_tick(w);   /* WorldProviderEnd.onWorldUpdateEntities -> DragonFightManager.tick */
}

/* (misc sweep) World.updateEntities on a WorldClient: every ITickable tile entity the client has is updated too, with
 * world.isRemote true, which leaves two whose update does anything a player can see or feel beyond what the
 * renderer animates itself (chest lids, the beacon beam, the spawner's spin): TileEntityPiston - the moving block
 * advances, pushes the entities it meets, the local player and the slime launch included, and at the end puts its
 * block down (the server's SPacketBlockChange agrees) - and TileEntityShulkerBox, whose lid opens and closes and
 * pushes the entities on it. The client created both itself: SPacketBlockAction runs the block's eventReceived
 * (world_add_block_event), as vanilla's client does. Hoppers, brewing stands, daylight detectors, gateways and the
 * dragon fight do their work behind !world.isRemote. The list is kept as the server's is (tick_scan). */
void tile_entities_tick_client(World *w) {
    if (!w || !w->is_remote || !w->chunk_hash) return;
    TileRtTable *t = rt_table(w);
    tick_scan(w, t, 1);
    tick_snapshot(w, t);   /* the client's own World.tickableTileEntities order, as on the server */
    for (int i = 0; i < t->snap.n; i++) {
        const TickRef *r = &t->snap.v[i];
        if (!world_get_chunk_if_loaded(w, r->x >> 4, r->z >> 4)) continue;
        if (!world_border_allows(w, r->x, r->z)) continue;
        if (tile_order_key(tile_get(w, r->x, r->y, r->z), r->x, r->y, r->z) != r->key) continue;   /* isInvalid */
        rt_sync(w, r->x, r->y, r->z, r->key);
        if (r->kind == TK_PISTON) block_piston_tile_update(w, r->x, r->y, r->z);
        else shulker_update(w, r->x, r->y, r->z);
    }
}

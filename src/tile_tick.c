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
 * Not implemented: entity inventories (minecarts with chest / hopper) as hopper sources / targets, the beacon's
 * payment slot as a hopper target (the payment item is GUI-only), spawner passengers use
 * entity_create_from_nbt ordering instead of readWorldEntityPos, and the nearby-entity count of spawners matches the
 * exact entity type rather than the Java class hierarchy. */
#include "entity_internal.h"
#include "crafting.h"
#include "tile_tick.h"
#include "dragon_fight.h"
#include <stdlib.h>
#include <string.h>

Nbt *tile_get(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);
Nbt *nbt_clone(const Nbt *t);
void daylight_detector_update_power(World *w, int x, int y, int z);
void world_update_comparator_output(World *w, int x, int y, int z, const Block *b);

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
} TileRt;

static TileRt *g_rt;
static int g_rt_cap, g_rt_count;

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
    int64_t now = w->info.total_time;
    if (g_rt_cap) {
        unsigned h = rt_hash(w, x, y, z) & (unsigned)(g_rt_cap - 1);
        while (g_rt[h].used) {
            TileRt *e = &g_rt[h];
            if (e->w == w && e->x == x && e->y == y && e->z == z) { e->last_seen = now; return e; }
            h = (h + 1) & (unsigned)(g_rt_cap - 1);
        }
    }
    if ((g_rt_count + 1) * 2 > g_rt_cap) {
        /* grow (dropping entries not seen for a while: their tile entities are gone or unloaded) */
        int cap = g_rt_cap ? g_rt_cap : 256;
        int live = 0;
        for (int i = 0; i < g_rt_cap; i++)
            if (g_rt[i].used && g_rt[i].w == w && now - g_rt[i].last_seen < 1200) live++;
        while ((live + 1) * 2 > cap) cap *= 2;
        TileRt *tab = xcalloc((size_t)cap, sizeof *tab);
        int count = 0;
        for (int i = 0; i < g_rt_cap; i++) {
            if (!g_rt[i].used || g_rt[i].w != w || now - g_rt[i].last_seen >= 1200) continue;
            rt_insert_raw(tab, cap, &g_rt[i]);
            count++;
        }
        free(g_rt);
        g_rt = tab;
        g_rt_cap = cap;
        g_rt_count = count;
    }
    TileRt e = {0};
    e.w = w; e.x = x; e.y = y; e.z = z; e.used = 1; e.last_seen = now;
    e.hopper_ticked = 0; e.brew_ingredient = -1; e.brew_filled = -1; e.gateway_cooldown = 0;
    rt_insert_raw(g_rt, g_rt_cap, &e);
    g_rt_count++;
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

/* InventoryHelper.spawnItemStack */
static void spawn_item_stack(World *w, double x, double y, double z, ItemStack s) {
    float fx = jr_next_float(&w->rand) * 0.8f + 0.1f, fy = jr_next_float(&w->rand) * 0.8f + 0.1f, fz = jr_next_float(&w->rand) * 0.8f + 0.1f;
    while (s.count > 0) {
        int n = jr_next_int_n(&w->rand, 21) + 10;
        if (n > s.count) n = s.count;
        ItemStack part = stack_copy(&s);
        part.count = n;
        s.count -= n;
        Entity *e = entity_spawn_item(w, x + fx, y + fy, z + fz, part);
        if (!e) continue;
        e->motionX = jr_next_gaussian(&w->rand) * (double)0.05f;
        e->motionY = jr_next_gaussian(&w->rand) * (double)0.05f + (double)0.2f;
        e->motionZ = jr_next_gaussian(&w->rand) * (double)0.05f;
    }
    stack_free(&s);
}

/* ================================================================== PotionHelper */
static const char *const POTION_TYPE_NAMES[] = {
    "empty", "water", "mundane", "thick", "awkward", "night_vision", "long_night_vision", "invisibility",
    "long_invisibility", "leaping", "long_leaping", "strong_leaping", "fire_resistance", "long_fire_resistance",
    "swiftness", "long_swiftness", "strong_swiftness", "slowness", "long_slowness", "water_breathing",
    "long_water_breathing", "healing", "strong_healing", "harming", "strong_harming", "poison", "long_poison",
    "strong_poison", "regeneration", "long_regeneration", "strong_regeneration", "strength", "long_strength",
    "strong_strength", "weakness", "long_weakness", "luck",
};

/* PotionUtils.getPotionFromItem -> registry name without namespace ("empty" for missing / unknown) */
static const char *potion_type_of(const ItemStack *s) {
    const char *name = s->tag ? nbt_string(s->tag, "Potion", "") : "";
    char buf[64];
    size_t n = 0;
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    else if (strchr(name, ':')) return "empty";
    for (; name[n] && n < sizeof buf - 1; n++) buf[n] = (char)(name[n] >= 'A' && name[n] <= 'Z' ? name[n] + 32 : name[n]);
    buf[n] = 0;
    for (size_t i = 0; i < sizeof POTION_TYPE_NAMES / sizeof POTION_TYPE_NAMES[0]; i++)
        if (!strcmp(POTION_TYPE_NAMES[i], buf)) return POTION_TYPE_NAMES[i];
    return "empty";
}

typedef struct { const char *in; int item, meta; const char *out; } TypeMix;
static const TypeMix TYPE_MIXES[] = {   /* PotionHelper.init order */
    {"water", IT_SPECKLED_MELON, -1, "mundane"}, {"water", IT_GHAST_TEAR, -1, "mundane"},
    {"water", IT_RABBIT_FOOT, -1, "mundane"}, {"water", IT_BLAZE_POWDER, -1, "mundane"},
    {"water", IT_SPIDER_EYE, -1, "mundane"}, {"water", IT_SUGAR, -1, "mundane"},
    {"water", IT_MAGMA_CREAM, -1, "mundane"}, {"water", IT_GLOWSTONE_DUST, -1, "thick"},
    {"water", IT_REDSTONE, -1, "mundane"}, {"water", IT_NETHER_WART, -1, "awkward"},
    {"awkward", IT_GOLDEN_CARROT, -1, "night_vision"}, {"night_vision", IT_REDSTONE, -1, "long_night_vision"},
    {"night_vision", IT_FERMENTED_EYE, -1, "invisibility"}, {"long_night_vision", IT_FERMENTED_EYE, -1, "long_invisibility"},
    {"invisibility", IT_REDSTONE, -1, "long_invisibility"}, {"awkward", IT_MAGMA_CREAM, -1, "fire_resistance"},
    {"fire_resistance", IT_REDSTONE, -1, "long_fire_resistance"}, {"awkward", IT_RABBIT_FOOT, -1, "leaping"},
    {"leaping", IT_REDSTONE, -1, "long_leaping"}, {"leaping", IT_GLOWSTONE_DUST, -1, "strong_leaping"},
    {"leaping", IT_FERMENTED_EYE, -1, "slowness"}, {"long_leaping", IT_FERMENTED_EYE, -1, "long_slowness"},
    {"slowness", IT_REDSTONE, -1, "long_slowness"}, {"swiftness", IT_FERMENTED_EYE, -1, "slowness"},
    {"long_swiftness", IT_FERMENTED_EYE, -1, "long_slowness"}, {"awkward", IT_SUGAR, -1, "swiftness"},
    {"swiftness", IT_REDSTONE, -1, "long_swiftness"}, {"swiftness", IT_GLOWSTONE_DUST, -1, "strong_swiftness"},
    {"awkward", IT_FISH, 3, "water_breathing"}, {"water_breathing", IT_REDSTONE, -1, "long_water_breathing"},
    {"awkward", IT_SPECKLED_MELON, -1, "healing"}, {"healing", IT_GLOWSTONE_DUST, -1, "strong_healing"},
    {"healing", IT_FERMENTED_EYE, -1, "harming"}, {"strong_healing", IT_FERMENTED_EYE, -1, "strong_harming"},
    {"harming", IT_GLOWSTONE_DUST, -1, "strong_harming"}, {"poison", IT_FERMENTED_EYE, -1, "harming"},
    {"long_poison", IT_FERMENTED_EYE, -1, "harming"}, {"strong_poison", IT_FERMENTED_EYE, -1, "strong_harming"},
    {"awkward", IT_SPIDER_EYE, -1, "poison"}, {"poison", IT_REDSTONE, -1, "long_poison"},
    {"poison", IT_GLOWSTONE_DUST, -1, "strong_poison"}, {"awkward", IT_GHAST_TEAR, -1, "regeneration"},
    {"regeneration", IT_REDSTONE, -1, "long_regeneration"}, {"regeneration", IT_GLOWSTONE_DUST, -1, "strong_regeneration"},
    {"awkward", IT_BLAZE_POWDER, -1, "strength"}, {"strength", IT_REDSTONE, -1, "long_strength"},
    {"strength", IT_GLOWSTONE_DUST, -1, "strong_strength"}, {"water", IT_FERMENTED_EYE, -1, "weakness"},
    {"weakness", IT_REDSTONE, -1, "long_weakness"},
};
typedef struct { int in, reagent, out; } ItemMix;
static const ItemMix ITEM_MIXES[] = {{IT_POTION, IT_GUNPOWDER, IT_SPLASH_POTION}, {IT_SPLASH_POTION, IT_DRAGON_BREATH, IT_LINGERING_POTION}};
#define N_TYPE_MIXES ((int)(sizeof TYPE_MIXES / sizeof TYPE_MIXES[0]))
#define N_ITEM_MIXES ((int)(sizeof ITEM_MIXES / sizeof ITEM_MIXES[0]))

/* Ingredient.apply for Ingredient.fromItems (any metadata) / fromStacks (exact metadata) */
static int ingredient_match(int item, int meta, const ItemStack *s) {
    return !stack_empty(s) && s->id == item && (meta < 0 || s->damage == meta);
}

static int is_potion_item(const ItemStack *s) {
    return !stack_empty(s) && (s->id == IT_POTION || s->id == IT_SPLASH_POTION || s->id == IT_LINGERING_POTION);
}

int potion_helper_is_reagent(const ItemStack *s) {
    for (int i = 0; i < N_ITEM_MIXES; i++) if (ingredient_match(ITEM_MIXES[i].reagent, -1, s)) return 1;
    for (int i = 0; i < N_TYPE_MIXES; i++) if (ingredient_match(TYPE_MIXES[i].item, TYPE_MIXES[i].meta, s)) return 1;
    return 0;
}

int potion_helper_has_conversions(const ItemStack *potion, const ItemStack *ingredient) {
    if (!is_potion_item(potion)) return 0;
    for (int i = 0; i < N_ITEM_MIXES; i++)
        if (ITEM_MIXES[i].in == potion->id && ingredient_match(ITEM_MIXES[i].reagent, -1, ingredient)) return 1;
    const char *type = potion_type_of(potion);
    for (int i = 0; i < N_TYPE_MIXES; i++)
        if (!strcmp(TYPE_MIXES[i].in, type) && ingredient_match(TYPE_MIXES[i].item, TYPE_MIXES[i].meta, ingredient)) return 1;
    return 0;
}

/* PotionUtils.addPotionToItemStack on a fresh stack */
static ItemStack potion_stack(int item, const char *type) {
    ItemStack s = stack_make(item, 1, 0);
    if (strcmp(type, "empty")) {
        char buf[80];
        snprintf(buf, sizeof buf, "minecraft:%s", type);
        s.tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(s.tag, "Potion", buf);
    }
    return s;
}

ItemStack potion_helper_do_reaction(const ItemStack *ingredient, const ItemStack *potion) {
    if (!stack_empty(potion)) {
        const char *type = potion_type_of(potion);
        for (int i = 0; i < N_ITEM_MIXES; i++)
            if (ITEM_MIXES[i].in == potion->id && ingredient_match(ITEM_MIXES[i].reagent, -1, ingredient))
                return potion_stack(ITEM_MIXES[i].out, type);
        for (int i = 0; i < N_TYPE_MIXES; i++)
            if (!strcmp(TYPE_MIXES[i].in, type) && ingredient_match(TYPE_MIXES[i].item, TYPE_MIXES[i].meta, ingredient))
                return potion_stack(potion->id, TYPE_MIXES[i].out);
    }
    return stack_copy(potion);
}

/* ================================================================== TileEntityBrewingStand */
static int brewing_can_brew(const ItemStack *items) {
    if (stack_empty(&items[3]) || !potion_helper_is_reagent(&items[3])) return 0;
    for (int i = 0; i < 3; i++)
        if (!stack_empty(&items[i]) && potion_helper_has_conversions(&items[i], &items[3])) return 1;
    return 0;
}

static void brewing_brew(World *w, int x, int y, int z, ItemStack *items) {
    for (int i = 0; i < 3; i++) {
        ItemStack r = potion_helper_do_reaction(&items[3], &items[i]);
        stack_free(&items[i]);
        items[i] = r;
        if (stack_empty(&items[i])) stack_free(&items[i]);
    }
    int id = items[3].id;
    if (--items[3].count <= 0) stack_free(&items[3]);
    int cont = item_container_item(id);          /* Item.hasContainerItem / getContainerItem */
    if (cont) {
        ItemStack c = stack_make(cont, 1, 0);
        if (stack_empty(&items[3])) items[3] = c;
        else spawn_item_stack(w, x, y, z, c);
    }
    world_play_event(w, NULL, 1035, x, y, z, 0);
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

/* ================================================================== inventories for hoppers */
enum { IK_NONE, IK_CHEST, IK_FURNACE, IK_DISPENSER, IK_HOPPER, IK_BREWING, IK_SHULKER };

typedef struct {
    int kind, ntile, per;
    int pos[2][3];
    ItemStack slots[54];
    int size;
    int dirty;
    int furnace_reset;          /* setInventorySlotContents(0, different item) */
    int cooldown;               /* hopper TransferCooldown */
    int64_t ticked;             /* hopper tickedGameTime */
} Inv;

static int inv_kind_of_block(int id) {
    switch (id) {
    case ID_CHEST: case ID_TRAPPED_CHEST: return IK_CHEST;
    case ID_FURNACE: case ID_LIT_FURNACE: return IK_FURNACE;
    case B_DISPENSER: case B_DROPPER: return IK_DISPENSER;
    case ID_HOPPER: return IK_HOPPER;
    case 117: return IK_BREWING;
    default: return id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX ? IK_SHULKER : IK_NONE;
    }
}

static void inv_add_tile(World *w, Inv *inv, int x, int y, int z) {
    int k = inv->ntile++;
    inv->pos[k][0] = x; inv->pos[k][1] = y; inv->pos[k][2] = z;
    tile_fill_loot(w, x, y, z, NULL);   /* getStackInSlot / isEmpty -> fillWithLoot(null) */
    Nbt *t = tile_get_or_create(w, x, y, z);
    ItemStack tmp[27] = {{0}};
    tile_items_load(t, tmp, inv->per);
    for (int i = 0; i < inv->per; i++) inv->slots[k * inv->per + i] = tmp[i];
    if (inv->kind == IK_HOPPER && t) inv->cooldown = (int)nbt_int(t, "TransferCooldown", -1);
}

/* TileEntityHopper.getInventoryAtPosition (block part; BlockChest.getContainer(allowBlocking = true)) */
static int inv_open(World *w, int x, int y, int z, Inv *inv) {
    memset(inv, 0, sizeof *inv);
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
        for (int i = 0; i < 4; i++)
            if (BS_ID(world_get_state(w, x + DIRS[i][0], y, z + DIRS[i][1])) == id) { other = i; break; }
        if (other == 3 || other == 0) {
            inv_add_tile(w, inv, x + DIRS[other][0], y, z + DIRS[other][1]);
            inv_add_tile(w, inv, x, y, z);
        } else {
            inv_add_tile(w, inv, x, y, z);
            if (other >= 0) inv_add_tile(w, inv, x + DIRS[other][0], y, z + DIRS[other][1]);
        }
        break;
    }
    case IK_FURNACE: inv->per = 3; inv_add_tile(w, inv, x, y, z); break;
    case IK_DISPENSER: inv->per = 9; inv_add_tile(w, inv, x, y, z); break;
    case IK_HOPPER: inv->per = 5; inv_add_tile(w, inv, x, y, z); inv->ticked = rt_get(w, x, y, z)->hopper_ticked; break;
    case IK_BREWING: inv->per = 5; inv_add_tile(w, inv, x, y, z); break;
    case IK_SHULKER: inv->per = 27; inv_add_tile(w, inv, x, y, z); break;
    }
    inv->size = inv->per * inv->ntile;
    return 1;
}

/* writes back (if dirty) and frees the stacks */
static void inv_close(World *w, Inv *inv) {
    for (int k = 0; k < inv->ntile; k++) {
        int x = inv->pos[k][0], y = inv->pos[k][1], z = inv->pos[k][2];
        Nbt *t = tile_get(w, x, y, z);
        if (t && inv->kind == IK_HOPPER && inv->cooldown != (int)nbt_int(t, "TransferCooldown", -1))
            nbt_set_int(t, TAG_INT, "TransferCooldown", inv->cooldown);
        if (t && inv->dirty) {
            if (inv->kind == IK_FURNACE && inv->furnace_reset) {
                nbt_set_int(t, TAG_SHORT, "CookTimeTotal", 200);
                nbt_set_int(t, TAG_SHORT, "CookTime", 0);
            }
            tile_items_save(w, t, inv->slots + k * inv->per, inv->per);
            tile_mark_dirty(w, x, y, z);
        }
    }
    for (int i = 0; i < inv->size; i++) stack_free(&inv->slots[i]);
    inv->size = 0;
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
        return (s->id == IT_POTION || s->id == IT_SPLASH_POTION || s->id == IT_LINGERING_POTION || s->id == IT_GLASS_BOTTLE) &&
               stack_empty(&inv->slots[n]);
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

/* TileEntityHopper.insertStack. source may be NULL (item entity). side < 0 = null facing. Consumes / returns stack. */
static ItemStack insert_stack(const Inv *source, Inv *dest, ItemStack s, int n, int side) {
    ItemStack *cur = &dest->slots[n];
    if (!inv_can_insert(dest, &s, n, side)) return s;
    int moved = 0;
    int was_empty = inv_empty(dest);
    if (stack_empty(cur)) {
        if (dest->kind == IK_FURNACE && n == 0) dest->furnace_reset = 1;
        *cur = s;
        memset(&s, 0, sizeof s);
        moved = 1;
    } else if (stack_can_combine(cur, &s)) {
        int room = stack_max_size(&s) - cur->count;
        int k = s.count < room ? s.count : room;
        s.count -= k;
        cur->count += k;
        moved = k > 0;
    }
    if (moved) {
        if (was_empty && dest->kind == IK_HOPPER && !(dest->cooldown > 8)) {
            int k = 0;
            if (source && source->kind == IK_HOPPER && dest->ticked >= source->ticked) k = 1;
            dest->cooldown = 8 - k;
        }
        dest->dirty = 1;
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
            return 1;
        }
        stack_free(&got);
    }
    return 0;
}

/* TileEntityHopper.transferItemsOut */
static int hopper_transfer_out(World *w, Inv *self, int x, int y, int z, int facing) {
    Inv dest;
    int modded = hopper_insert_mod(w, self, x + FACE_DX[facing], y + FACE_DY[facing], z + FACE_DZ[facing], FACE_OPPOSITE[facing]);
    if (modded >= 0) return modded;
    if (!inv_open(w, x + FACE_DX[facing], y + FACE_DY[facing], z + FACE_DZ[facing], &dest)) return 0;
    Facing side = FACE_OPPOSITE[facing];
    int ok = 0;
    if (!inv_full_for(&dest, side)) {
        for (int i = 0; i < self->size; i++) {
            ItemStack *s = &self->slots[i];
            if (stack_empty(s)) continue;
            ItemStack copy = stack_copy(s);
            ItemStack one = stack_copy(s);
            one.count = 1;
            if (--s->count <= 0) stack_free(s);
            ItemStack rest = put_stack_all_slots(self, &dest, one, (int)side);
            if (stack_empty(&rest)) {
                stack_free(&rest);
                stack_free(&copy);
                ok = 1;
                break;
            }
            stack_free(&rest);
            stack_free(s);
            *s = copy;
        }
    }
    inv_close(w, &dest);
    return ok;
}

/* TileEntityHopper.pullItems */
static int hopper_pull(World *w, Inv *self, int x, int y, int z) {
    Inv src;
    int modded = hopper_extract_mod(w, self, x, y + 1, z);
    if (modded >= 0) return modded;
    if (inv_open(w, x, y + 1, z, &src)) {
        int ok = 0;
        if (!inv_empty_for(&src, FACE_DOWN)) {
            int slots[54];
            int sided = inv_is_sided(&src);
            int n = sided ? inv_slots_for_face(&src, FACE_DOWN, slots) : src.size;
            for (int i = 0; i < n && !ok; i++) {
                int k = sided ? slots[i] : i;
                ItemStack *s = &src.slots[k];
                if (stack_empty(s) || !inv_can_extract(&src, s, k, FACE_DOWN)) continue;
                ItemStack copy = stack_copy(s);
                ItemStack one = stack_copy(s);
                one.count = 1;
                if (--s->count <= 0) stack_free(s);
                ItemStack rest = put_stack_all_slots(&src, self, one, -1);
                if (stack_empty(&rest)) {
                    src.dirty = 1;
                    ok = 1;
                    stack_free(&copy);
                } else {
                    stack_free(s);
                    *s = copy;
                }
                stack_free(&rest);
            }
        }
        inv_close(w, &src);
        return ok;
    }
    /* getCaptureItems: AABB(x - 0.5, y, z - 0.5, x + 0.5, y + 1.5, z + 0.5) around the hopper centre */
    Entity *items[256];
    int n = world_entities_in_aabb(w, NULL, aabb(x, y + 0.5, z, x + 1.0, y + 2.0, z + 1.0), item_entity_alive, NULL, items, 256);
    for (int i = 0; i < n; i++) {
        Entity *e = items[i];
        ItemStack rest = put_stack_all_slots(NULL, self, stack_copy(&e->item), -1);
        if (stack_empty(&rest)) {
            stack_free(&rest);
            entity_set_dead(e);
            return 1;
        }
        stack_free(&e->item);
        e->item = rest;
    }
    return 0;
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
    inv_open(w, x, y, z, &self);
    self.cooldown = 0;
    self.ticked = rt->hopper_ticked;
    int moved = 0;
    if (!inv_empty(&self)) moved = hopper_transfer_out(w, &self, x, y, z, facing);
    if (!hopper_is_full(&self)) moved = hopper_pull(w, &self, x, y, z) || moved;
    if (moved) {
        self.cooldown = 8;
        self.dirty = 1;
    }
    nbt_set_int(t, TAG_INT, "TransferCooldown", self.cooldown);
    inv_close(w, &self);
}

/* ================================================================== TileEntityBeacon */
int beacon_valid_effect(int id) {
    switch (id) {
    case EFF_SPEED: case EFF_HASTE: case EFF_RESISTANCE: case EFF_JUMP_BOOST: case EFF_STRENGTH: case EFF_REGENERATION: return id;
    default: return 0;
    }
}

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
            if (e->kind != ENT_PLAYER || !e->player || !aabb_intersects(e->bb, box)) continue;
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
static int same_entity_type(Entity *e, void *ctx) { return e->type == (const EntityType *)ctx; }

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

/* MobSpawnerBaseLogic.resetTimer; returns the new delay */
static int spawner_reset_timer(World *w, int x, int y, int z, Nbt *t, int min, int max) {
    int delay = max <= min ? min : min + jr_next_int_n(&w->rand, max - min);
    const Nbt *pots = nbt_get(t, "SpawnPotentials");
    if (pots && pots->type == TAG_LIST && pots->count > 0) {
        const Nbt *e = spawner_pick_potential(w, pots);
        if (e) spawner_set_spawn_data(t, e);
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
    Nbt *data = nbt_get(t, "SpawnData");
    if (!data || data->type != TAG_COMPOUND) {
        /* readFromNBT without SpawnData: a random potential, else the default pig */
        const Nbt *pots = nbt_get(t, "SpawnPotentials");
        const Nbt *e = pots && pots->type == TAG_LIST && pots->count > 0 ? spawner_pick_potential(w, pots) : NULL;
        if (e) {
            spawner_set_spawn_data(t, e);
        } else {
            Nbt *c = nbt_new(TAG_COMPOUND, "SpawnData");
            nbt_set_string(c, "id", "minecraft:pig");
            nbt_add(t, c);
        }
        mark_modified(w, x, z);
    }
    if (delay == -1) delay = spawner_reset_timer(w, x, y, z, t, min, max);
    if (delay > 0) {
        nbt_set_int(t, TAG_SHORT, "Delay", (int16_t)(delay - 1));
        return;
    }
    int spawned = 0;
    for (int i = 0; i < count; i++) {
        data = nbt_get(t, "SpawnData");
        const Nbt *pos = data ? nbt_get(data, "Pos") : NULL;
        int n = pos && pos->type == TAG_LIST ? pos->count : 0;
        double ex, ey, ez, r1, r2;
        if (n >= 1) ex = pos->children[0]->v.d;
        else { r1 = jr_next_double(&w->rand); r2 = jr_next_double(&w->rand); ex = (double)x + (r1 - r2) * (double)spawn_range + 0.5; }
        if (n >= 2) ey = pos->children[1]->v.d;
        else ey = (double)(y + jr_next_int_n(&w->rand, 3) - 1);
        if (n >= 3) ez = pos->children[2]->v.d;
        else { r1 = jr_next_double(&w->rand); r2 = jr_next_double(&w->rand); ez = (double)z + (r1 - r2) * (double)spawn_range + 0.5; }
        const char *name = data ? nbt_string(data, "id", NULL) : NULL;
        const EntityType *type = name && name[0] ? entity_type_by_name(name) : NULL;
        Entity *e = type && !(type->flags & ETF_UNKNOWN) ? entity_create_from_nbt(w, data, 0) : NULL;
        if (!e) {                                   /* createEntityFromNBT == null: return (no timer reset) */
            nbt_set_int(t, TAG_SHORT, "Delay", 0);
            return;
        }
        entity_set_location_and_angles(e, ex, ey, ez, e->rotationYaw, e->rotationPitch);
        Entity *near[256];
        AABB box = aabb_grow(aabb(x, y, z, x + 1, y + 1, z + 1), spawn_range, spawn_range, spawn_range);
        if (world_entities_in_aabb(w, NULL, box, same_entity_type, (void *)type, near, 256) >= max_nearby) {
            entity_free(e);
            delay = spawner_reset_timer(w, x, y, z, t, min, max);
            nbt_set_int(t, TAG_SHORT, "Delay", (int16_t)delay);
            return;
        }
        entity_set_location_and_angles(e, e->posX, e->posY, e->posZ, jr_next_float(&w->rand) * 360.0f, 0.0f);
        int mob = e->lv && e->lv->is_mob;
        if (mob) {
            const EntityVT *vt = entity_vt(e);
            if ((vt->can_spawn_here && !vt->can_spawn_here(e)) || (vt->is_not_colliding && !vt->is_not_colliding(e))) {
                entity_free(e);
                continue;
            }
        }
        const Nbt *idtag = nbt_get(data, "id");
        if (data->count == 1 && idtag && idtag->type == TAG_STRING && mob) entity_after_spawn_init(e);
        world_add_entity(w, e);
        const Nbt *pl = nbt_get(data, "Passengers");
        for (int k = 0; pl && pl->type == TAG_LIST && k < pl->count; k++) {
            Entity *p = entity_create_from_nbt(w, pl->children[k], 1);
            if (!p) continue;
            entity_set_location_and_angles(p, ex, ey, ez, p->rotationYaw, p->rotationPitch);
            entity_start_riding(p, e, 1);
        }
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
        end_gateway_teleport(w, x, y, z, &rt->gateway_cooldown);   /* TileEntityEndGateway.teleportEntity */
        if (age % 2400 == 0) {              /* triggerCooldown */
            rt->gateway_cooldown = 40;
            world_add_block_event(w, x, y, z, block_by_id(ID_END_GATEWAY), 1, 0);
        }
        t = tile_get(w, x, y, z);           /* the teleport may have created tile entities */
        if (!t) return;
    }
    nbt_set_int(t, TAG_LONG, "Age", age);
    if (spawning != (age < 200) || cooling != (rt->gateway_cooldown > 0)) mark_modified(w, x, z);
}

/* ================================================================== chests, ender chests, shulker boxes */
static int is_shulker_id(int id) { return id >= B_SHULKER_FIRST && id <= B_SHULKER_LAST; }
static int is_spectator_entity(const Entity *e) {
    return e && e->kind == ENT_PLAYER && e->player && e->player->game_type == 3;
}
static float sound_pitch(World *w) { return jr_next_float(&w->rand) * 0.1f + 0.9f; }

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

/* TileEntityChest.update / TileEntityEnderChest.update: lid angle and the open / close sounds. The chest's
 * 200-tick numPlayersUsing resync against the players' open containers is not modelled (the GUI reports every
 * open and close through tile_container_use). */
static void chest_update(World *w, int x, int y, int z) {
    int id = BS_ID(world_get_state(w, x, y, z));
    int ender = id == B_ENDER_CHEST;
    if (!ender && id != B_CHEST && id != B_TRAPPED_CHEST) return;
    TileRt *rt = rt_get(w, x, y, z);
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
static void shulker_move_entities(World *w, int x, int y, int z, float progress) {
    BState s = world_get_state(w, x, y, z);
    if (!is_shulker_id(BS_ID(s))) return;
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    AABB box = shulker_top_box(x, y, z, f, progress);
    Entity *list[64];
    int n = world_entities_in_aabb(w, NULL, box, NULL, NULL, list, 64);
    for (int i = 0; i < n; i++) {
        Entity *e = list[i];
        if (entity_is_type(e, "area_effect_cloud")) continue;   /* getPushReaction() == IGNORE */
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

/* A new TileEntity replaces the old one when the block changes: forget the transient fields of the old one. */
void tile_rt_reset(World *w, int x, int y, int z) {
    if (!g_rt_cap) return;
    unsigned h = rt_hash(w, x, y, z) & (unsigned)(g_rt_cap - 1);
    while (g_rt[h].used) {
        TileRt *e = &g_rt[h];
        if (e->w == w && e->x == x && e->y == y && e->z == z) {
            TileRt keep = *e;
            memset(e, 0, sizeof *e);
            e->w = keep.w; e->x = keep.x; e->y = keep.y; e->z = keep.z; e->used = 1; e->last_seen = keep.last_seen;
            e->brew_ingredient = -1; e->brew_filled = -1;
            return;
        }
        h = (h + 1) & (unsigned)(g_rt_cap - 1);
    }
}

/* ================================================================== TileEntityPiston progress
 * readFromNBT sets progress = lastProgress = NBT "progress"; writeToNBT stores lastProgress. The update itself lives
 * with the rest of the piston code (blocks_redstone.c block_piston_tile_update). */
void tile_piston_progress(World *w, int x, int y, int z, float *last, float *progress) {
    TileRt *rt = rt_get(w, x, y, z);
    if (!rt->piston_init) {
        Nbt *t = tile_get(w, x, y, z);
        rt->piston_last = rt->piston_progress = t ? (float)nbt_double(t, "progress", 0.0) : 0.0f;
        rt->piston_init = 1;
    }
    *last = rt->piston_last;
    *progress = rt->piston_progress;
}
void tile_piston_set_progress(World *w, int x, int y, int z, float last, float progress) {
    TileRt *rt = rt_get(w, x, y, z);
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
enum { TK_NONE, TK_BREWING, TK_HOPPER, TK_BEACON, TK_SPAWNER, TK_DAYLIGHT, TK_GATEWAY, TK_CHEST, TK_SHULKER, TK_PISTON };

static int tick_kind(const char *id) {
    if (!id) return TK_NONE;
    if (!strncmp(id, "minecraft:", 10)) {
        id += 10;
        if (!strcmp(id, "hopper")) return TK_HOPPER;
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
    /* pre-1.11 ids */
    if (!strcmp(id, "Hopper")) return TK_HOPPER;
    if (!strcmp(id, "Cauldron")) return TK_BREWING;
    if (!strcmp(id, "Beacon")) return TK_BEACON;
    if (!strcmp(id, "MobSpawner")) return TK_SPAWNER;
    if (!strcmp(id, "DLDetector")) return TK_DAYLIGHT;
    if (!strcmp(id, "EndGateway")) return TK_GATEWAY;
    if (!strcmp(id, "Chest") || !strcmp(id, "EnderChest")) return TK_CHEST;
    if (!strcmp(id, "ShulkerBox")) return TK_SHULKER;
    if (!strcmp(id, "Piston")) return TK_PISTON;
    return TK_NONE;
}

typedef struct { int x, y, z, kind; } TickRef;

void tile_entities_tick(World *w) {
    if (!w || w->is_remote || !w->chunk_hash) return;
    static TickRef *refs;
    static int cap;
    int n = 0;
    for (int i = 0; i < w->chunk_hash_cap; i++) {
        for (Chunk *c = w->chunk_hash[i]; c; c = c->hash_next) {
            const Nbt *list = c->tile_entities_nbt;
            if (!list || list->count == 0) continue;
            for (int k = 0; k < list->count; k++) {
                const Nbt *te = list->children[k];
                const Nbt *idt = te->type == TAG_COMPOUND ? nbt_get(te, "id") : NULL;
                int kind = idt && idt->type == TAG_STRING ? tick_kind(idt->str) : TK_NONE;
                if (kind == TK_NONE) continue;
                if (n == cap) { cap = cap ? cap * 2 : 64; refs = xrealloc(refs, sizeof *refs * (size_t)cap); }
                refs[n].x = (int)nbt_int(te, "x", 0);
                refs[n].y = (int)nbt_int(te, "y", 0);
                refs[n].z = (int)nbt_int(te, "z", 0);
                refs[n].kind = kind;
                n++;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        const TickRef *r = &refs[i];
        if (!world_get_chunk_if_loaded(w, r->x >> 4, r->z >> 4)) continue;   /* unloaded by an earlier update */
        switch (r->kind) {
        case TK_BREWING: brewing_update(w, r->x, r->y, r->z); break;
        case TK_HOPPER: hopper_update(w, r->x, r->y, r->z); break;
        case TK_BEACON: beacon_tick(w, r->x, r->y, r->z); break;
        case TK_SPAWNER: spawner_update(w, r->x, r->y, r->z); break;
        case TK_DAYLIGHT: daylight_tick(w, r->x, r->y, r->z); break;
        case TK_GATEWAY: gateway_update(w, r->x, r->y, r->z); break;
        case TK_CHEST: chest_update(w, r->x, r->y, r->z); break;
        case TK_SHULKER: shulker_update(w, r->x, r->y, r->z); break;
        case TK_PISTON: block_piston_tile_update(w, r->x, r->y, r->z); break;
        default: break;
        }
    }
    dragon_fight_tick(w);   /* WorldProviderEnd.onWorldUpdateEntities -> DragonFightManager.tick */
}

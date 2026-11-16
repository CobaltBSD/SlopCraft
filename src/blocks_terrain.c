/* blocks_terrain.c - natural terrain and simple building blocks (stone, dirt, ores, logs, leaves, falling
 * blocks, ...) ported from net.minecraft.block, plus shared drop/attach helpers. */
#include "blocks_internal.h"
#include <stdlib.h>
#include "mods.h"   /* a Forge block's own dropBlockAsItemWithChance */

void entity_spawn_falling_block(World *w, double x, double y, double z, BState s);

enum {
    ITEM_APPLE = 260, ITEM_COAL = 263, ITEM_DIAMOND = 264, ITEM_FLINT = 318, ITEM_REDSTONE = 331,
    ITEM_SNOWBALL = 332, ITEM_CLAY_BALL = 337, ITEM_BOOK = 340, ITEM_GLOWSTONE_DUST = 348, ITEM_DYE = 351,
    ITEM_MELON = 360, ITEM_EMERALD = 388, ITEM_QUARTZ = 406, ITEM_PRISMARINE_CRYSTALS = 410
};
enum { ID_GOLD_ORE = 14, ID_COAL_ORE = 16, ID_LAPIS_ORE = 21, ID_DIAMOND_ORE = 56, ID_REDSTONE_ORE = 73,
       ID_LIT_REDSTONE_ORE = 74, ID_EMERALD_ORE = 129, ID_QUARTZ_ORE = 153 };
enum { PT_SMOKE_LARGE = 12, PT_DRIP_WATER = 18, PT_TOWN_AURA = 22, PT_REDSTONE = 30, PT_FALLING_DUST = 46 };
enum { SOUND_CAT_BLOCKS = 4 };
enum { DMG_HOT_FLOOR = 7 };   /* events.h DamageSource.HOT_FLOOR */
enum { ENCH_FROST_WALKER_ = 9 };
int ench_max_level_armor(Entity *e, int id);   /* combat.c: EnchantmentHelper.getMaxEnchantmentLevel over armor */
int ench_level(const ItemStack *s, int id);     /* combat.c: EnchantmentHelper.getEnchantmentLevel */

/* ------------------------------------------------------------------ properties */
static const char *const V_STONE[] = {"stone", "granite", "smooth_granite", "diorite", "smooth_diorite", "andesite", "smooth_andesite"};
static const char *const V_DIRT[] = {"dirt", "coarse_dirt", "podzol"};
static const char *const V_SAND[] = {"sand", "red_sand"};
static const char *const V_SANDSTONE[] = {"sandstone", "chiseled_sandstone", "smooth_sandstone"};
static const char *const V_RED_SANDSTONE[] = {"red_sandstone", "chiseled_red_sandstone", "smooth_red_sandstone"};
static const char *const V_SILVERFISH[] = {"stone", "cobblestone", "stone_brick", "mossy_brick", "cracked_brick", "chiseled_brick"};
static const char *const V_STONEBRICK[] = {"stonebrick", "mossy_stonebrick", "cracked_stonebrick", "chiseled_stonebrick"};
static const char *const V_QUARTZ[] = {"default", "chiseled", "lines_y", "lines_x", "lines_z"};
static const char *const V_PRISMARINE[] = {"prismarine", "prismarine_bricks", "dark_prismarine"};
static const char *const V_MODE[] = {"save", "load", "corner", "data"};
static const char *const V_WET[] = {"false", "true"};

static const Property PROP_STONE_VARIANT = {"variant", 7, V_STONE};
static const Property PROP_DIRT_VARIANT = {"variant", 3, V_DIRT};
static const Property PROP_SAND_VARIANT = {"variant", 2, V_SAND};
static const Property PROP_SANDSTONE_TYPE = {"type", 3, V_SANDSTONE};
static const Property PROP_RED_SANDSTONE_TYPE = {"type", 3, V_RED_SANDSTONE};
static const Property PROP_SILVERFISH_VARIANT = {"variant", 6, V_SILVERFISH};
static const Property PROP_STONEBRICK_VARIANT = {"variant", 4, V_STONEBRICK};
static const Property PROP_QUARTZ_VARIANT = {"variant", 5, V_QUARTZ};
static const Property PROP_PRISMARINE_VARIANT = {"variant", 3, V_PRISMARINE};
static const Property PROP_MODE = {"mode", 4, V_MODE};
static const Property PROP_WET = {"wet", 2, V_WET};

/* Per-block variant info (b->data): the metadata-mapped property and the StateMap withName/suffix/ignore. */
typedef struct { const Property *var; const char *suffix; const Property *ign1, *ign2; } VarInfo;
#define VINFO(b) ((const VarInfo *)(b)->data)

static const VarInfo VI_STONE = {&PROP_STONE_VARIANT, "", NULL, NULL};
static const VarInfo VI_DIRT = {&PROP_DIRT_VARIANT, "", NULL, NULL};
static const VarInfo VI_PLANKS = {&PROP_WOOD, "_planks", NULL, NULL};
static const VarInfo VI_SAND = {&PROP_SAND_VARIANT, "", NULL, NULL};
static const VarInfo VI_OLD_LOG = {&PROP_WOOD_OLD, "_log", NULL, NULL};
static const VarInfo VI_NEW_LOG = {&PROP_WOOD_NEW, "_log", NULL, NULL};
static const VarInfo VI_OLD_LEAF = {&PROP_WOOD_OLD, "_leaves", &PROP_CHECK_DECAY, &PROP_DECAYABLE};
static const VarInfo VI_NEW_LEAF = {&PROP_WOOD_NEW, "_leaves", &PROP_CHECK_DECAY, &PROP_DECAYABLE};
static const VarInfo VI_SANDSTONE = {&PROP_SANDSTONE_TYPE, "", NULL, NULL};
static const VarInfo VI_RED_SANDSTONE = {&PROP_RED_SANDSTONE_TYPE, "", NULL, NULL};
static const VarInfo VI_WOOL = {&PROP_COLOR, "_wool", NULL, NULL};
static const VarInfo VI_CONCRETE = {&PROP_COLOR, "_concrete", NULL, NULL};
static const VarInfo VI_CONCRETE_POWDER = {&PROP_COLOR, "_concrete_powder", NULL, NULL};
static const VarInfo VI_STAINED_CLAY = {&PROP_COLOR, "_stained_hardened_clay", NULL, NULL};
static const VarInfo VI_STAINED_GLASS = {&PROP_COLOR, "_stained_glass", NULL, NULL};
static const VarInfo VI_SILVERFISH = {&PROP_SILVERFISH_VARIANT, "_monster_egg", NULL, NULL};
static const VarInfo VI_STONEBRICK = {&PROP_STONEBRICK_VARIANT, "", NULL, NULL};
static const VarInfo VI_QUARTZ = {&PROP_QUARTZ_VARIANT, "", NULL, NULL};
static const VarInfo VI_PRISMARINE = {&PROP_PRISMARINE_VARIANT, "", NULL, NULL};

/* ------------------------------------------------------------------ shared helpers */
int block_is_exception_for_attaching(const Block *b) {
    int id = b->id;
    return (id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX) || id == ID_LEAVES || id == ID_LEAVES2 ||
           id == ID_TRAPDOOR || id == ID_IRON_TRAPDOOR || id == ID_BEACON || id == ID_CAULDRON || id == ID_GLASS ||
           id == ID_GLOWSTONE || id == ID_ICE || id == ID_SEA_LANTERN || id == ID_STAINED_GLASS;
}

int block_can_sustain_plant_default(BState soil) {
    int id = BS_ID(soil);
    return id == ID_GRASS || id == ID_DIRT || id == ID_FARMLAND;
}

int gamerule_bool(World *w, const char *name, int def);   /* entity.c */

/* Block.spawnAsEntity: nothing on the client, for an empty stack or with doTileDrops false (takes ownership of st) */
void block_spawn_as_entity(World *w, int x, int y, int z, ItemStack st) {
    if (w->is_remote || stack_empty(&st) || !gamerule_bool(w, "doTileDrops", 1)) { stack_free(&st); return; }
    double dx = (double)(jr_next_float(&w->rand) * 0.5f) + 0.25;
    double dy = (double)(jr_next_float(&w->rand) * 0.5f) + 0.25;
    double dz = (double)(jr_next_float(&w->rand) * 0.5f) + 0.25;
    world_spawn_item(w, x + dx, y + dy, z + dz, st);
}

static ItemStack mkstack(int id, int damage) { ItemStack st = {id, 1, damage, NULL, 0, 0}; return st; }

static int mh_get_int(JRandom *r, int lo, int hi) { return lo >= hi ? lo : lo + jr_next_int_n(r, hi - lo + 1); }

static int java_name_is(const Block *b, const char *n) { return b->cls->java_name && !strcmp(b->cls->java_name, n); }

static void leaves_drop(const Block *b, World *w, int x, int y, int z, BState s, int fortune) {
    int oak_like = b->id == ID_LEAVES ? bs_get(s, &PROP_WOOD_OLD) == 0 : bs_get(s, &PROP_WOOD_NEW) == 1;
    int chance = b->id == ID_LEAVES && bs_get(s, &PROP_WOOD_OLD) == 3 ? 40 : 20;
    if (fortune > 0 && (chance -= 2 << fortune) < 10) chance = 10;
    if (jr_next_int_n(&w->rand, chance) == 0) {
        int item = b->cls->item_dropped(b, s, &w->rand, fortune);
        block_spawn_as_entity(w, x, y, z, mkstack(item, b->cls->damage_dropped(b, s)));
    }
    chance = 200;
    if (fortune > 0 && (chance -= 10 << fortune) < 40) chance = 40;
    if (oak_like && jr_next_int_n(&w->rand, chance) == 0) block_spawn_as_entity(w, x, y, z, mkstack(ITEM_APPLE, 0));
}

/* Block.dropBlockAsItem -> dropBlockAsItemWithChance(1.0). Classes of this file that override
 * dropBlockAsItemWithChance are dispatched by java_name since the vtable has no slot for it. */
/* Block.dropXpOnBlockBreak */
static void drop_xp(World *w, int x, int y, int z, int n) {
    if (w->is_remote || !gamerule_bool(w, "doTileDrops", 1)) return;
    while (n > 0) {
        int k = xp_orb_split(n);
        n -= k;
        entity_spawn_xp_orb(w, (double)x + 0.5, (double)y + 0.5, (double)z + 0.5, k);
    }
}

void entity_set_location_and_angles(Entity *e, double x, double y, double z, float yaw, float pitch);
void living_spawn_explosion_particles(Entity *e);

ItemStack tile_banner_item(World *w, int x, int y, int z);   /* tileentity.c: TileEntityBanner.getItem, empty if no tile */

void block_drop_as_item(const Block *b, World *w, int x, int y, int z, BState s, int fortune) {
    block_drop_as_item_with_chance(b, w, x, y, z, s, 1.0f, fortune);
}

/* Block.dropBlockAsItemWithChance and its overrides; explosions pass chance 1/size and fortune 0
 * (Explosion.doExplosionB), everything else goes through block_drop_as_item with chance 1. */
static __thread Entity *t_harvester;
void block_set_harvester(Entity *player) { t_harvester = player; }

void block_drop_as_item_with_chance(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune) {
    if (w->is_remote) return;
    {
        /* a Forge block's: Block.dropBlockAsItemWithChance as the mod's class has it - getDrops (where a machine's
         * tile entity adds its inventory), the HarvestDropsEvent, spawnAsEntity - rather than its getItemDropped
         * alone */
        const ModBlockDef *d = mods_block_def(b->id);
        if (d && d->java > 0 && g_forge_block_drop_chance_hook &&
            g_forge_block_drop_chance_hook(d->java, w, x, y, z, s, chance, fortune))
            return;
    }
    if (java_name_is(b, "BlockAir") || java_name_is(b, "BlockBarrier") || java_name_is(b, "BlockStructureVoid")) return;
    if (java_name_is(b, "BlockSilverfish")) {
        /* BlockSilverfish.dropBlockAsItemWithChance: an infested block releases a silverfish instead of drops */
        if (!gamerule_bool(w, "doTileDrops", 1)) return;
        Entity *e = entity_create(w, entity_type_by_name("silverfish"));
        if (!e) return;
        entity_set_location_and_angles(e, (double)x + 0.5, (double)y, (double)z + 0.5, 0.0f, 0.0f);
        world_add_entity(w, e);
        living_spawn_explosion_particles(e);
        return;
    }
    if (java_name_is(b, "BlockMobSpawner")) {   /* drops nothing, 15 + nextInt(15) + nextInt(15) XP */
        int xp = 15 + jr_next_int_n(&w->rand, 15);
        drop_xp(w, x, y, z, xp + jr_next_int_n(&w->rand, 15));
        return;
    }
    if (java_name_is(b, "BlockOldLeaf") || java_name_is(b, "BlockNewLeaf")) { leaves_drop(b, w, x, y, z, s, fortune); return; }
    /* BlockCrops / BlockPotato / BlockStem / BlockNetherWart / BlockCocoa override
     * dropBlockAsItemWithChance in blocks_plants.c (seed yields, poisonous potatoes, wart and cocoa counts). */
    if (block_plants_drop_with_chance(b, w, x, y, z, s, chance, fortune)) return;
    if (java_name_is(b, "BlockBannerStanding") || java_name_is(b, "BlockBannerHanging")) {
        /* BlockBanner.dropBlockAsItemWithChance: the tile's banner item (colour, patterns, name) when there is one */
        ItemStack st = tile_banner_item(w, x, y, z);
        if (!stack_empty(&st)) { block_spawn_as_entity(w, x, y, z, st); return; }
    }
    if (java_name_is(b, "BlockBed")) {   /* BlockBed.dropBlockAsItemWithChance: the head drops a bed of the tile colour */
        void block_bed_drop(World *w, int x, int y, int z, BState s);
        block_bed_drop(w, x, y, z, s);
        return;
    }
    if (java_name_is(b, "BlockPistonMoving")) {   /* drops the block its TileEntityPiston carries */
        void block_piston_moving_drop(World *w, int x, int y, int z);
        block_piston_moving_drop(w, x, y, z);
        return;
    }
    int n = b->cls->quantity_dropped(b, s, fortune, &w->rand);
    if (mods_listened(MOD_EV_HARVEST_DROPS)) {
        /* Forge's dropBlockAsItemWithChance: the drops made first (getDrops), offered to HarvestDropsEvent with the
         * chance, and only then each one's draw against the chance */
        ItemStack *drops = n > 0 ? xmalloc(sizeof *drops * (size_t)n) : NULL;
        int nd = 0;
        float ch = chance;
        for (int i = 0; i < n; i++) {
            int item = b->cls->item_dropped(b, s, &w->rand, fortune);
            if (item > 0) drops[nd++] = mkstack(item, b->cls->damage_dropped(b, s));
        }
        mods_event_harvest_drops(w, x, y, z, s, t_harvester, fortune, 0, &ch, &drops, &nd);
        for (int i = 0; i < nd; i++) {
            if (jr_next_float(&w->rand) <= ch) block_spawn_as_entity(w, x, y, z, drops[i]);
            else stack_free(&drops[i]);
        }
        free(drops);
        n = 0;
    }
    for (int i = 0; i < n; i++) {
        if (!(jr_next_float(&w->rand) <= chance)) continue;
        int item = b->cls->item_dropped(b, s, &w->rand, fortune);
        if (item <= 0) continue;
        block_spawn_as_entity(w, x, y, z, mkstack(item, b->cls->damage_dropped(b, s)));
    }
    /* BlockOre / BlockRedstoneOre.dropBlockAsItemWithChance: XP when the drop is not the ore block itself */
    if (java_name_is(b, "BlockRedstoneOre")) {
        drop_xp(w, x, y, z, 1 + jr_next_int_n(&w->rand, 5));
    } else if (java_name_is(b, "BlockOre") && b->cls->item_dropped(b, s, &w->rand, fortune) != b->item_id) {
        int xp = 0;
        switch (b->id) {
        case ID_COAL_ORE: xp = mh_get_int(&w->rand, 0, 2); break;
        case ID_DIAMOND_ORE: case ID_EMERALD_ORE: xp = mh_get_int(&w->rand, 3, 7); break;
        case ID_LAPIS_ORE: case ID_QUARTZ_ORE: xp = mh_get_int(&w->rand, 2, 5); break;
        }
        drop_xp(w, x, y, z, xp);
    }
}

static int java_state_id(BState s) {
    int id, meta = block_state_to_legacy(s, &id);
    return id + (meta << 12);
}

static int named_model(BState s, const VarInfo *vi, char *file, int flen, char *variant, int vlen) {
    const Property *ign[4] = {vi->var, vi->ign1, vi->ign2, NULL};
    snprintf(file, (size_t)flen, "%s%s", bs_value_name(s, vi->var), vi->suffix);
    block_property_string(s, ign, variant, vlen);
    return 1;
}

/* ------------------------------------------------------------------ generic variant block */
static BState v_from_meta(const Block *b, int meta) {
    const Property *p = VINFO(b)->var;
    return bs_with(b->default_state, p, meta >= 0 && meta < p->count ? meta : 0);
}
static int v_to_meta(const Block *b, BState s) { return bs_get(s, VINFO(b)->var); }
static int v_damage(const Block *b, BState s) { return bs_get(s, VINFO(b)->var); }
static int v_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    return named_model(s, VINFO(b), file, flen, variant, vlen);
}
static int no_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) { return 0; }
static int drop_none(const Block *b, BState s, int fortune, JRandom *r) { return 0; }
static int item_none(const Block *b, BState s, JRandom *r, int fortune) { return -1; }
static int not_opaque(const Block *b, BState s) { return 0; }
static int not_full(const Block *b, BState s) { return 0; }
static RenderType render_invisible(const Block *b, BState s) { return RENDER_INVISIBLE; }
static int no_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) { return 0; }
static FaceShape shape_undefined(const Block *b, BState s, World *w, int x, int y, int z, Facing f) { return SHAPE_UNDEFINED; }
static float ao_one(const Block *b, BState s) { return 1.0f; }
static int snowy_above(World *w, int x, int y, int z) {
    int id = BS_ID(world_get_state(w, x, y + 1, z));
    return id == ID_SNOW || id == ID_SNOW_LAYER;
}

/* ------------------------------------------------------------------ air */
static int air_replaceable(const Block *b, World *w, int x, int y, int z) { return 1; }
static int air_collide_check(const Block *b, BState s, int liquid) { return 0; }

static const BlockClass CLS_AIR = {
    .java_name = "BlockAir", .render_type = render_invisible, .collision_box = no_collision, .is_opaque_cube = not_opaque,
    .can_collide_check = air_collide_check, .is_replaceable = air_replaceable, .is_full_cube = not_full,
    .face_shape = shape_undefined, .model_location = no_model, .item_dropped = item_none, .quantity_dropped = drop_none,
};

/* ------------------------------------------------------------------ stone, dirt, grass, mycelium */
static int stone_item(const Block *b, BState s, JRandom *r, int fortune) {
    return bs_get(s, &PROP_STONE_VARIANT) == 0 ? ID_COBBLESTONE : ID_STONE;
}
static const BlockClass CLS_STONE = {
    .java_name = "BlockStone", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .item_dropped = stone_item,
    .damage_dropped = v_damage, .model_location = v_model,
};

static BState dirt_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    if (bs_get(s, &PROP_DIRT_VARIANT) == 2) s = bs_with(s, &PROP_SNOWY, snowy_above(w, x, y, z));
    return s;
}
static int dirt_damage(const Block *b, BState s) { int v = bs_get(s, &PROP_DIRT_VARIANT); return v == 2 ? 0 : v; }
static int dirt_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = bs_get(s, &PROP_DIRT_VARIANT);
    return b->item_id;
}
static int dirt_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    static const Property *const ign_all[] = {&PROP_DIRT_VARIANT, &PROP_SNOWY, NULL};
    static const Property *const ign_var[] = {&PROP_DIRT_VARIANT, NULL};
    int v = bs_get(s, &PROP_DIRT_VARIANT);
    snprintf(file, (size_t)flen, "%s", V_DIRT[v]);
    block_property_string(s, v == 2 ? ign_var : ign_all, variant, vlen);
    return 1;
}
static const BlockClass CLS_DIRT = {
    .java_name = "BlockDirt", .actual_state = dirt_actual, .state_from_meta = v_from_meta, .meta_from_state = v_to_meta,
    .damage_dropped = dirt_damage, .pick_item = dirt_pick, .model_location = dirt_model,
};

static BState grass_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    return bs_with(s, &PROP_SNOWY, snowy_above(w, x, y, z));
}
static int grass_item(const Block *b, BState s, JRandom *r, int fortune) { return ID_DIRT; }

/* shared by BlockGrass and BlockMycelium, which differ only in the loaded check and the spread state */
static void spread_tick(const Block *b, World *w, int x, int y, int z, JRandom *r, int check_loaded) {
    if (w->is_remote) return;
    if (world_get_light(w, x, y + 1, z, 1) < 4 && blk_light_opacity(world_get_state(w, x, y + 1, z)) > 2) {
        world_set_state(w, x, y, z, block_by_id(ID_DIRT)->default_state, SET_DEFAULT);
        return;
    }
    if (world_get_light(w, x, y + 1, z, 1) < 9) return;
    for (int i = 0; i < 4; i++) {
        int px = x + jr_next_int_n(r, 3) - 1, py = y + jr_next_int_n(r, 5) - 3, pz = z + jr_next_int_n(r, 3) - 1;
        if (check_loaded && py >= 0 && py < 256 && !world_is_chunk_loaded(w, px >> 4, pz >> 4)) return;
        BState above = world_get_state(w, px, py + 1, pz), here = world_get_state(w, px, py, pz);
        if (BS_ID(here) != ID_DIRT || bs_get(here, &PROP_DIRT_VARIANT) != 0 || world_get_light(w, px, py + 1, pz, 1) < 4 ||
            blk_light_opacity(above) > 2) continue;
        world_set_state(w, px, py, pz, b->default_state, SET_DEFAULT);
    }
}
static void grass_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) { spread_tick(b, w, x, y, z, r, 1); }
static void mycelium_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) { spread_tick(b, w, x, y, z, r, 0); }
static void mycelium_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (jr_next_int_n(r, 10) == 0) {
        float rv0 = jr_next_float(r);
        float rv1 = jr_next_float(r);
        world_spawn_particle(w, PT_TOWN_AURA, (float)x + rv0, (double)((float)y + 1.1f),
                             (double)((float)z + rv1), 0, 0, 0, 0);
    }
}

static const BlockClass CLS_GRASS = {
    .java_name = "BlockGrass", .actual_state = grass_actual, .update_tick = grass_tick,
    .item_dropped = grass_item,
};
static const BlockClass CLS_MYCELIUM = {
    .java_name = "BlockMycelium", .actual_state = grass_actual, .update_tick = mycelium_tick,
    .random_display_tick = mycelium_display, .item_dropped = grass_item,
};

/* ------------------------------------------------------------------ simple variant classes */
static const BlockClass CLS_PLANKS = {.java_name = "BlockPlanks", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model};
static const BlockClass CLS_SANDSTONE = {.java_name = "BlockSandStone", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model};
static const BlockClass CLS_RED_SANDSTONE = {.java_name = "BlockRedSandstone", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model};
static const BlockClass CLS_COLORED = {.java_name = "BlockColored", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model};
static const BlockClass CLS_STAINED_CLAY = {.java_name = "BlockStainedHardenedClay", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model};
static const BlockClass CLS_STONEBRICK = {.java_name = "BlockStoneBrick", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model};
static const BlockClass CLS_PRISMARINE = {.java_name = "BlockPrismarine", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model};

static const BlockClass CLS_EMPTY_DROPS = {.java_name = "BlockEmptyDrops", .quantity_dropped = drop_none, .item_dropped = item_none};
static const BlockClass CLS_NETHERRACK = {.java_name = "BlockNetherrack"};
static const BlockClass CLS_NETHER_BRICK = {.java_name = "BlockNetherBrick"};
static const BlockClass CLS_OBSIDIAN = {.java_name = "BlockObsidian"};
static const BlockClass CLS_HARDENED_CLAY = {.java_name = "BlockHardenedClay"};
static const BlockClass CLS_PACKED_ICE = {.java_name = "BlockPackedIce", .quantity_dropped = drop_none};

static int silverfish_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = b->cls->meta_from_state(b, s);
    return b->item_id;
}
static const BlockClass CLS_SILVERFISH = {
    .java_name = "BlockSilverfish", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .quantity_dropped = drop_none,
    .pick_item = silverfish_pick, .model_location = v_model,
};

/* ------------------------------------------------------------------ quartz */
static BState quartz_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                               int meta, Entity *placer) {
    if (meta == 2) return bs_with(b->default_state, &PROP_QUARTZ_VARIANT, face <= FACE_UP ? 2 : face <= FACE_SOUTH ? 4 : 3);
    return bs_with(b->default_state, &PROP_QUARTZ_VARIANT, meta == 1 ? 1 : 0);
}
static int quartz_damage(const Block *b, BState s) { int v = bs_get(s, &PROP_QUARTZ_VARIANT); return v >= 3 ? 2 : v; }
static int quartz_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    static const char *const files[] = {"quartz_block", "chiseled_quartz_block", "quartz_column", "quartz_column", "quartz_column"};
    static const char *const vars[] = {"normal", "normal", "axis=y", "axis=x", "axis=z"};
    int v = bs_get(s, &PROP_QUARTZ_VARIANT);
    snprintf(file, (size_t)flen, "%s", files[v]);
    snprintf(variant, (size_t)vlen, "%s", vars[v]);
    return 1;
}
static const BlockClass CLS_QUARTZ = {
    .java_name = "BlockQuartz", .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .state_for_placement = quartz_placement,
    .damage_dropped = quartz_damage, .model_location = quartz_model,
};

/* ------------------------------------------------------------------ falling blocks */
static int fall_instantly;

static int can_fall_through(BState s) {
    const Block *b = bs_block(s);
    return b->id == ID_FIRE || b->material == &MAT_AIR || b->material == &MAT_WATER || b->material == &MAT_LAVA;
}
static void falling_schedule(const Block *b, World *w, int x, int y, int z) {
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static void falling_added(const Block *b, World *w, int x, int y, int z, BState s) { falling_schedule(b, w, x, y, z); }
static void falling_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    falling_schedule(b, w, x, y, z);
}
static void falling_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (w->is_remote) return;
    if (!can_fall_through(world_get_state(w, x, y - 1, z)) || y < 0) return;
    if (fall_instantly || !world_is_area_loaded(w, x - 32, y - 32, z - 32, x + 32, y + 32, z + 32)) {
        world_set_air(w, x, y, z);
        int ny = y - 1;
        while (can_fall_through(world_get_state(w, x, ny, z)) && ny > 0) ny--;
        if (ny > 0) world_set_state(w, x, ny + 1, z, b->default_state, SET_DEFAULT);
    } else {
        entity_spawn_falling_block(w, x + 0.5, y, z + 0.5, world_get_state(w, x, y, z));
    }
}
static int falling_tick_rate(const Block *b, World *w) { return 2; }
static void falling_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (jr_next_int_n(r, 16) == 0 && can_fall_through(world_get_state(w, x, y - 1, z))) {
        double px = (float)x + jr_next_float(r), py = (double)y - 0.05, pz = (float)z + jr_next_float(r);
        world_spawn_particle(w, PT_FALLING_DUST, px, py, pz, 0, 0, 0, java_state_id(s));
    }
}

/* BlockFalling.onEndFalling(world, pos, fallingState, hitState) with its overrides, for EntityFallingBlock once the
 * block has been placed: BlockAnvil plays the landing event (1031), BlockConcretePowder hardens when it came to rest
 * in a liquid. */
void block_falling_on_end(World *w, int x, int y, int z, BState falling, BState hit) {
    int id = BS_ID(falling);
    if (id == ID_ANVIL) {
        world_play_event(w, NULL, 1031, x, y, z, 0);
    } else if (id == ID_CONCRETE_POWDER && blk_material(hit)->liquid) {
        world_set_state(w, x, y, z, bs_with(block_by_id(ID_CONCRETE)->default_state, &PROP_COLOR, bs_get(falling, &PROP_COLOR)), SET_DEFAULT);
    }
}
/* BlockFalling.onBroken: an anvil that broke from fall damage (dontSetBlock) plays event 1029 */
void block_falling_on_broken(World *w, int x, int y, int z, BState falling) {
    if (BS_ID(falling) == ID_ANVIL) world_play_event(w, NULL, 1029, x, y, z, 0);
}

#define FALLING_FIELDS \
    .on_block_added = falling_added, .neighbor_changed = falling_neighbor, .update_tick = falling_tick, \
    .tick_rate = falling_tick_rate, .random_display_tick = falling_display

static const BlockClass CLS_SAND = {
    .java_name = "BlockSand", FALLING_FIELDS, .state_from_meta = v_from_meta, .meta_from_state = v_to_meta,
    .damage_dropped = v_damage, .model_location = v_model,
};

static int gravel_item(const Block *b, BState s, JRandom *r, int fortune) {
    if (fortune > 3) fortune = 3;
    return jr_next_int_n(r, 10 - fortune * 3) == 0 ? ITEM_FLINT : b->item_id;
}
static const BlockClass CLS_GRAVEL = {.java_name = "BlockGravel", FALLING_FIELDS, .item_dropped = gravel_item};

static int concrete_try_touch_water(const Block *b, World *w, int x, int y, int z, BState s) {
    int wet = 0;
    for (int f = 0; f < 6 && !wet; f++)
        if (f != FACE_DOWN && blk_material(world_get_state(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f])) == &MAT_WATER) wet = 1;
    if (wet)
        world_set_state(w, x, y, z, bs_with(block_by_id(ID_CONCRETE)->default_state, &PROP_COLOR, bs_get(s, &PROP_COLOR)), SET_DEFAULT);
    return wet;
}
static void concrete_powder_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!concrete_try_touch_water(b, w, x, y, z, s)) falling_neighbor(b, s, w, x, y, z, from, fx, fy, fz);
}
static void concrete_powder_added(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!concrete_try_touch_water(b, w, x, y, z, s)) falling_added(b, w, x, y, z, s);
}
static const BlockClass CLS_CONCRETE_POWDER = {
    .java_name = "BlockConcretePowder", .on_block_added = concrete_powder_added, .neighbor_changed = concrete_powder_neighbor,
    .update_tick = falling_tick, .tick_rate = falling_tick_rate, .random_display_tick = falling_display, .state_from_meta = v_from_meta, .meta_from_state = v_to_meta,
    .damage_dropped = v_damage, .model_location = v_model,
};

/* ------------------------------------------------------------------ ores */
static int ore_item(const Block *b, BState s, JRandom *r, int fortune) {
    switch (b->id) {
    case ID_COAL_ORE: return ITEM_COAL;
    case ID_DIAMOND_ORE: return ITEM_DIAMOND;
    case ID_LAPIS_ORE: return ITEM_DYE;
    case ID_EMERALD_ORE: return ITEM_EMERALD;
    case ID_QUARTZ_ORE: return ITEM_QUARTZ;
    }
    return b->item_id;
}
static int ore_base_quantity(const Block *b, JRandom *r) { return b->id == ID_LAPIS_ORE ? 4 + jr_next_int_n(r, 5) : 1; }
static int ore_quantity(const Block *b, BState s, int fortune, JRandom *r) {
    if (fortune > 0 && b->item_id != ore_item(b, BS_MAKE(b->id, 0), r, fortune)) {
        int extra = jr_next_int_n(r, fortune + 2) - 1;
        if (extra < 0) extra = 0;
        return ore_base_quantity(b, r) * (extra + 1);
    }
    return ore_base_quantity(b, r);
}
static int ore_damage(const Block *b, BState s) { return b->id == ID_LAPIS_ORE ? 4 : 0; }
static int ore_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return b->item_id; }
static const BlockClass CLS_ORE = {
    .java_name = "BlockOre", .item_dropped = ore_item, .quantity_dropped = ore_quantity, .damage_dropped = ore_damage,
    .pick_item = ore_pick,
};

static void redstone_ore_particles(World *w, int x, int y, int z) {
    JRandom *r = &w->rand;
    const double d = 0.0625;
    for (int i = 0; i < 6; i++) {
        double px = (float)x + jr_next_float(r), py = (float)y + jr_next_float(r), pz = (float)z + jr_next_float(r);
        if (i == 0 && !blk_opaque(world_get_state(w, x, y + 1, z))) py = (double)y + d + 1.0;
        if (i == 1 && !blk_opaque(world_get_state(w, x, y - 1, z))) py = (double)y - d;
        if (i == 2 && !blk_opaque(world_get_state(w, x, y, z + 1))) pz = (double)z + d + 1.0;
        if (i == 3 && !blk_opaque(world_get_state(w, x, y, z - 1))) pz = (double)z - d;
        if (i == 4 && !blk_opaque(world_get_state(w, x + 1, y, z))) px = (double)x + d + 1.0;
        if (i == 5 && !blk_opaque(world_get_state(w, x - 1, y, z))) px = (double)x - d;
        if (!(px < (double)x || px > (double)(x + 1) || py < 0.0 || py > (double)(y + 1) || pz < (double)z) && !(pz > (double)(z + 1))) continue;
        world_spawn_particle(w, PT_REDSTONE, px, py, pz, 0, 0, 0, 0);
    }
}
static void redstone_ore_activate(const Block *b, World *w, int x, int y, int z) {
    redstone_ore_particles(w, x, y, z);
    if (b->id == ID_REDSTONE_ORE) world_set_state(w, x, y, z, block_by_id(ID_LIT_REDSTONE_ORE)->default_state, SET_DEFAULT);
}
static void redstone_ore_clicked(const Block *b, World *w, int x, int y, int z, Entity *p) { redstone_ore_activate(b, w, x, y, z); }
static void redstone_ore_walk(const Block *b, World *w, int x, int y, int z, Entity *e) { redstone_ore_activate(b, w, x, y, z); }
static int redstone_ore_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f,
                                  float hx, float hy, float hz) {
    redstone_ore_activate(b, w, x, y, z);
    return 0;
}
static void redstone_ore_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (b->id == ID_LIT_REDSTONE_ORE) world_set_state(w, x, y, z, block_by_id(ID_REDSTONE_ORE)->default_state, SET_DEFAULT);
}
static int redstone_ore_tick_rate(const Block *b, World *w) { return 30; }
static void redstone_ore_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (b->id == ID_LIT_REDSTONE_ORE) redstone_ore_particles(w, x, y, z);
}
static int redstone_ore_item(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_REDSTONE; }
static int redstone_ore_quantity(const Block *b, BState s, int fortune, JRandom *r) {
    int n = 4 + jr_next_int_n(r, 2);
    return n + jr_next_int_n(r, fortune + 1);
}
static int redstone_ore_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = 0;
    return ID_REDSTONE_ORE;
}
static const BlockClass CLS_REDSTONE_ORE = {
    .java_name = "BlockRedstoneOre", .tick_rate = redstone_ore_tick_rate, .on_clicked = redstone_ore_clicked,
    .on_entity_walk = redstone_ore_walk, .on_activated = redstone_ore_activated, .update_tick = redstone_ore_tick,
    .random_display_tick = redstone_ore_display, .item_dropped = redstone_ore_item,
    .quantity_dropped = redstone_ore_quantity, .pick_item = redstone_ore_pick,
};

/* ------------------------------------------------------------------ logs and pillars */
static int axis_of(Facing f) { return f <= FACE_UP ? 1 : f <= FACE_SOUTH ? 2 : 0; } /* x,y,z index */

static void mark_leaves_decay(World *w, int x, int y, int z, int r) {
    for (int dx = -r; dx <= r; dx++)
        for (int dy = -r; dy <= r; dy++)
            for (int dz = -r; dz <= r; dz++) {
                BState s = world_get_state(w, x + dx, y + dy, z + dz);
                if (blk_material(s) != &MAT_LEAVES || bs_get(s, &PROP_CHECK_DECAY) != 0) continue;
                world_set_state(w, x + dx, y + dy, z + dz, bs_with(s, &PROP_CHECK_DECAY, 1), SET_NO_RERENDER);
            }
}
static void log_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!world_is_area_loaded(w, x - 5, y - 5, z - 5, x + 5, y + 5, z + 5)) return;
    mark_leaves_decay(w, x, y, z, 4);
}
static BState log_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                            int meta, Entity *placer) {
    return bs_with(b->cls->state_from_meta(b, meta), &PROP_LOG_AXIS, axis_of(face));
}
static const int LOG_AXIS_FROM_BITS[4] = {1, 0, 2, 3}; /* meta & 12: y, x, z, none */
static const int LOG_AXIS_BITS[4] = {4, 0, 8, 12};
static BState old_log_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_WOOD_OLD, (meta & 3) % 4), &PROP_LOG_AXIS, LOG_AXIS_FROM_BITS[(meta & 12) >> 2]);
}
static int old_log_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_WOOD_OLD) | LOG_AXIS_BITS[bs_get(s, &PROP_LOG_AXIS)]; }
static BState new_log_from_meta(const Block *b, int meta) {
    /* BlockPlanks.EnumType.byMetadata((meta & 3) + 4): 6 and 7 fall back to OAK, which the new-log property lacks */
    int v = (meta & 3) < 2 ? (meta & 3) : 0;
    return bs_with(bs_with(b->default_state, &PROP_WOOD_NEW, v), &PROP_LOG_AXIS, LOG_AXIS_FROM_BITS[(meta & 12) >> 2]);
}
static int new_log_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_WOOD_NEW) | LOG_AXIS_BITS[bs_get(s, &PROP_LOG_AXIS)]; }

static const BlockClass CLS_OLD_LOG = {
    .java_name = "BlockOldLog", .break_block = log_break, .state_for_placement = log_placement, .state_from_meta = old_log_from_meta,
    .meta_from_state = old_log_to_meta, .damage_dropped = v_damage, .model_location = v_model,
};
static const BlockClass CLS_NEW_LOG = {
    .java_name = "BlockNewLog", .break_block = log_break, .state_for_placement = log_placement, .state_from_meta = new_log_from_meta,
    .meta_from_state = new_log_to_meta, .damage_dropped = v_damage, .model_location = v_model,
};

static BState pillar_from_meta(const Block *b, int meta) {
    int bits = meta & 12;
    return bs_with(b->default_state, &PROP_AXIS, bits == 4 ? 0 : bits == 8 ? 2 : 1);
}
static int pillar_to_meta(const Block *b, BState s) { int a = bs_get(s, &PROP_AXIS); return a == 0 ? 4 : a == 2 ? 8 : 0; }
static BState pillar_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                               int meta, Entity *placer) {
    return bs_with(b->cls->state_from_meta(b, meta), &PROP_AXIS, axis_of(face));
}
static void hay_fallen(const Block *b, World *w, int x, int y, int z, Entity *e, float dist) { entity_fall(e, dist, 0.2f); }

#define PILLAR_FIELDS .state_from_meta = pillar_from_meta, .meta_from_state = pillar_to_meta, .state_for_placement = pillar_placement
static const BlockClass CLS_PILLAR = {.java_name = "BlockRotatedPillar", PILLAR_FIELDS};
static const BlockClass CLS_HAY = {.java_name = "BlockHay", PILLAR_FIELDS, .on_fallen_upon = hay_fallen};
static const BlockClass CLS_BONE = {.java_name = "BlockBone", PILLAR_FIELDS};

/* ------------------------------------------------------------------ leaves */
static int leaf_surroundings[2][32768]; /* BlockLeaves.surroundings, one per leaves block instance */
#define LEAF_IDX(a, b, c) (((a) + 16) * 1024 + ((b) + 16) * 32 + (c) + 16)

static int leaves_opaque(const Block *b, BState s) { return !g_leaves_fancy; }
static int leaves_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (!g_leaves_fancy && BS_ID(world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side])) == b->id) return 0;
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
static void leaves_break(const Block *b, World *w, int x, int y, int z, BState s) {
    if (world_is_area_loaded(w, x - 2, y - 2, z - 2, x + 2, y + 2, z + 2)) mark_leaves_decay(w, x, y, z, 1);
}
static void leaves_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (w->is_remote || !bs_get(s, &PROP_CHECK_DECAY) || !bs_get(s, &PROP_DECAYABLE)) return;
    int *sur = leaf_surroundings[b->id == ID_LEAVES ? 0 : 1];
    if (world_is_area_loaded(w, x - 5, y - 5, z - 5, x + 5, y + 5, z + 5)) {
        for (int i = -4; i <= 4; i++)
            for (int j = -4; j <= 4; j++)
                for (int k = -4; k <= 4; k++) {
                    BState n = world_get_state(w, x + i, y + j, z + k);
                    int id = BS_ID(n);
                    sur[LEAF_IDX(i, j, k)] = id == ID_LOG || id == ID_LOG2 ? 0 : blk_material(n) == &MAT_LEAVES ? -2 : -1;
                }
        for (int d = 1; d <= 4; d++)
            for (int i = -4; i <= 4; i++)
                for (int j = -4; j <= 4; j++)
                    for (int k = -4; k <= 4; k++) {
                        if (sur[LEAF_IDX(i, j, k)] != d - 1) continue;
                        if (sur[LEAF_IDX(i - 1, j, k)] == -2) sur[LEAF_IDX(i - 1, j, k)] = d;
                        if (sur[LEAF_IDX(i + 1, j, k)] == -2) sur[LEAF_IDX(i + 1, j, k)] = d;
                        if (sur[LEAF_IDX(i, j - 1, k)] == -2) sur[LEAF_IDX(i, j - 1, k)] = d;
                        if (sur[LEAF_IDX(i, j + 1, k)] == -2) sur[LEAF_IDX(i, j + 1, k)] = d;
                        if (sur[LEAF_IDX(i, j, k - 1)] == -2) sur[LEAF_IDX(i, j, k - 1)] = d;
                        if (sur[LEAF_IDX(i, j, k + 1)] == -2) sur[LEAF_IDX(i, j, k + 1)] = d;
                    }
    }
    if (sur[LEAF_IDX(0, 0, 0)] >= 0) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_CHECK_DECAY, 0), SET_NO_RERENDER);
    } else {
        block_drop_as_item(b, w, x, y, z, world_get_state(w, x, y, z), 0);
        world_set_air(w, x, y, z);
    }
}
int world_is_raining_at(World *w, int x, int y, int z);   /* entity.c: World.isRainingAt */
/* BlockLeaves.randomDisplayTick: rain drips from the underside of leaves */
static void leaves_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (!world_is_raining_at(w, x, y + 1, z)) return;
    BState below = world_get_state(w, x, y - 1, z);
    if (bs_block(below)->cls->is_top_solid(bs_block(below), below) || jr_next_int_n(r, 15) != 1) return;
    double px = (double)x + (double)jr_next_float(r), py = (double)y - 0.05, pz = (double)z + (double)jr_next_float(r);
    world_spawn_particle(w, PT_DRIP_WATER, px, py, pz, 0, 0, 0, 0);
}
static int leaves_quantity(const Block *b, BState s, int fortune, JRandom *r) { return jr_next_int_n(r, 20) == 0 ? 1 : 0; }
static int leaves_item(const Block *b, BState s, JRandom *r, int fortune) { return ID_SAPLING; }

static BState old_leaf_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_WOOD_OLD, (meta & 3) % 4);
    return bs_with(bs_with(s, &PROP_DECAYABLE, (meta & 4) == 0), &PROP_CHECK_DECAY, (meta & 8) > 0);
}
static int old_leaf_to_meta(const Block *b, BState s) {
    return bs_get(s, &PROP_WOOD_OLD) | (bs_get(s, &PROP_DECAYABLE) ? 0 : 4) | (bs_get(s, &PROP_CHECK_DECAY) ? 8 : 0);
}
static BState new_leaf_from_meta(const Block *b, int meta) {
    int v = (meta & 3) < 2 ? (meta & 3) : 0; /* see new_log_from_meta */
    BState s = bs_with(b->default_state, &PROP_WOOD_NEW, v);
    return bs_with(bs_with(s, &PROP_DECAYABLE, (meta & 4) == 0), &PROP_CHECK_DECAY, (meta & 8) > 0);
}
static int new_leaf_to_meta(const Block *b, BState s) {
    return bs_get(s, &PROP_WOOD_NEW) | (bs_get(s, &PROP_DECAYABLE) ? 0 : 4) | (bs_get(s, &PROP_CHECK_DECAY) ? 8 : 0);
}
static int new_leaf_damage(const Block *b, BState s) { return bs_get(s, &PROP_WOOD_NEW) + 4; }
static int new_leaf_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = new_leaf_to_meta(b, s) & 3;
    return b->item_id;
}

#define LEAVES_FIELDS \
    .is_opaque_cube = leaves_opaque, .should_side_render = leaves_side, .break_block = leaves_break, \
    .update_tick = leaves_tick, .random_display_tick = leaves_display, .quantity_dropped = leaves_quantity, \
    .item_dropped = leaves_item, .model_location = v_model
static const BlockClass CLS_OLD_LEAF = {
    .java_name = "BlockOldLeaf", LEAVES_FIELDS, .state_from_meta = old_leaf_from_meta, .meta_from_state = old_leaf_to_meta,
    .damage_dropped = v_damage,
};
static const BlockClass CLS_NEW_LEAF = {
    .java_name = "BlockNewLeaf", LEAVES_FIELDS, .state_from_meta = new_leaf_from_meta, .meta_from_state = new_leaf_to_meta,
    .damage_dropped = new_leaf_damage, .pick_item = new_leaf_pick,
};

/* ------------------------------------------------------------------ sponge */
static int sponge_absorb(World *w, int x, int y, int z) {
    enum { QCAP = 512 };
    int qx[QCAP], qy[QCAP], qz[QCAP], qd[QCAP], head = 0, tail = 0, n = 0;
    int ax[QCAP], ay[QCAP], az[QCAP], na = 0;
    qx[tail] = x; qy[tail] = y; qz[tail] = z; qd[tail++] = 0;
    while (head < tail) {
        int cx = qx[head], cy = qy[head], cz = qz[head], depth = qd[head];
        head++;
        for (int f = 0; f < 6; f++) {
            int px = cx + FACE_DX[f], py = cy + FACE_DY[f], pz = cz + FACE_DZ[f];
            if (blk_material(world_get_state(w, px, py, pz)) != &MAT_WATER) continue;
            world_set_state(w, px, py, pz, BS_AIR, SET_SEND_TO_CLIENT);
            if (na < QCAP) { ax[na] = px; ay[na] = py; az[na++] = pz; }
            n++;
            if (depth < 6 && tail < QCAP) { qx[tail] = px; qy[tail] = py; qz[tail] = pz; qd[tail++] = depth + 1; }
        }
        if (n > 64) break;
    }
    for (int i = 0; i < na; i++) world_notify_neighbors(w, ax[i], ay[i], az[i], block_by_id(ID_AIR), 0);
    return n > 0;
}
static void sponge_try_absorb(const Block *b, World *w, int x, int y, int z, BState s) {
    if (!bs_get(s, &PROP_WET) && sponge_absorb(w, x, y, z)) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_WET, 1), SET_SEND_TO_CLIENT);
        world_play_event(w, NULL, 2001, x, y, z, ID_WATER);
    }
}
static void sponge_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    sponge_try_absorb(b, w, x, y, z, s);
}
static BState sponge_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_WET, (meta & 1) == 1); }
static int sponge_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_WET); }
static void sponge_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (!bs_get(s, &PROP_WET)) return;
    Facing f = (Facing)jr_next_int_n(r, 6);
    if (f == FACE_UP) return;
    BState n = world_get_state(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f]);
    if (bs_block(n)->cls->is_top_solid(bs_block(n), n)) return;
    double px = x, py = y, pz = z;
    if (f == FACE_DOWN) {
        py -= 0.05; px += jr_next_double(r); pz += jr_next_double(r);
    } else {
        py += jr_next_double(r) * 0.8;
        if (f == FACE_WEST || f == FACE_EAST) { pz += jr_next_double(r); px += f == FACE_EAST ? 1.1 : 0.05; }
        else { px += jr_next_double(r); pz += f == FACE_SOUTH ? 1.1 : 0.05; }
    }
    world_spawn_particle(w, PT_DRIP_WATER, px, py, pz, 0, 0, 0, 0);
}
static const BlockClass CLS_SPONGE = {
    .java_name = "BlockSponge", .damage_dropped = sponge_to_meta, .on_block_added = sponge_try_absorb,
    .neighbor_changed = sponge_neighbor, .state_from_meta = sponge_from_meta, .meta_from_state = sponge_to_meta,
    .random_display_tick = sponge_display,
};

/* ------------------------------------------------------------------ glass-like (BlockBreakable) */
static int breakable_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    BState n = world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]);
    if (b->id == ID_GLASS || b->id == ID_STAINED_GLASS) {
        if (s != n) return 1;
        if (BS_ID(n) == b->id) return 0;
    }
    if (BS_ID(n) == b->id) return 0; /* ignoreSimilarity is false for every vanilla BlockBreakable */
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
#define BREAKABLE_FIELDS .is_opaque_cube = not_opaque, .should_side_render = breakable_side

static const BlockClass CLS_GLASS = {.java_name = "BlockGlass", BREAKABLE_FIELDS, .quantity_dropped = drop_none, .is_full_cube = not_full};

/* BlockBeacon.updateColorAsync: every beacon below this column that can still see the sky recomputes itself.
 * The beam colour segments themselves are recomputed by render_tile.c (TileEntityBeacon.updateSegmentColors,
 * re-run every 80 ticks), so only TileEntityBeacon.updateBeacon (levels + effects) is needed here. */
int tile_beacon_update(World *w, int x, int y, int z);   /* tile_tick.c */
void block_beacon_update_color(World *w, int x, int y, int z) {   /* also used by BlockStainedGlassPane */
    if (w->is_remote) return;
    for (int i = y - 1; i >= 0 && world_can_see_sky(w, x, i, z); i--)
        if (BS_ID(world_get_state(w, x, i, z)) == ID_BEACON) tile_beacon_update(w, x, i, z);
}
static void stained_glass_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b, s);
    block_beacon_update_color(w, x, y, z);
}
static void stained_glass_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b, s);
    block_beacon_update_color(w, x, y, z);
}
static const BlockClass CLS_STAINED_GLASS = {
    .java_name = "BlockStainedGlass", BREAKABLE_FIELDS, .quantity_dropped = drop_none, .is_full_cube = not_full,
    .state_from_meta = v_from_meta, .meta_from_state = v_to_meta, .damage_dropped = v_damage, .model_location = v_model,
    .on_block_added = stained_glass_added, .break_block = stained_glass_break,
};

static void ice_turn_into_water(const Block *b, World *w, int x, int y, int z) {
    if (w->dimension == -1) { world_set_air(w, x, y, z); return; }
    block_drop_as_item(b, w, x, y, z, world_get_state(w, x, y, z), 0);
    const Block *water = block_by_id(ID_WATER);
    world_set_state(w, x, y, z, water->default_state, SET_DEFAULT);
    world_neighbor_changed(w, x, y, z, water, x, y, z);
}
static void ice_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (world_get_light_for(w, LIGHT_BLOCK, x, y, z) > 11 - blk_light_opacity(b->default_state)) ice_turn_into_water(b, w, x, y, z);
}
static const BlockClass CLS_ICE = {
    .java_name = "BlockIce", BREAKABLE_FIELDS, .quantity_dropped = drop_none, .update_tick = ice_tick,
};

static int frosted_count_neighbors(const Block *b, World *w, int x, int y, int z) {
    int n = 0;
    for (int f = 0; f < 6; f++)
        if (BS_ID(world_get_state(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f])) == b->id && ++n >= 4) return n;
    return n;
}
static void frosted_melt(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r, int spread) {
    int age = bs_get(s, &PROP_AGE3);
    if (age < 3) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_AGE3, age + 1), SET_SEND_TO_CLIENT);
        world_schedule_update(w, x, y, z, b, mh_get_int(r, 20, 40), 0);
        return;
    }
    ice_turn_into_water(b, w, x, y, z);
    if (!spread) return;
    for (int f = 0; f < 6; f++) {
        int px = x + FACE_DX[f], py = y + FACE_DY[f], pz = z + FACE_DZ[f];
        BState n = world_get_state(w, px, py, pz);
        if (BS_ID(n) == b->id) frosted_melt(b, w, px, py, pz, n, r, 0);
    }
}
static void frosted_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if ((jr_next_int_n(r, 3) == 0 || frosted_count_neighbors(b, w, x, y, z) < 4) &&
        world_get_light(w, x, y, z, 1) > 11 - bs_get(s, &PROP_AGE3) - blk_light_opacity(s))
        frosted_melt(b, w, x, y, z, s, r, 1);
    else
        world_schedule_update(w, x, y, z, b, mh_get_int(r, 20, 40), 0);
}
static void frosted_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (from == b && frosted_count_neighbors(b, w, x, y, z) < 2) ice_turn_into_water(b, w, x, y, z);
}
static BState frosted_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_AGE3, clampi(meta, 0, 3)); }
static int frosted_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_AGE3); }
static int frosted_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return 0; }
static const BlockClass CLS_FROSTED_ICE = {
    .java_name = "BlockFrostedIce", BREAKABLE_FIELDS, .quantity_dropped = drop_none, .update_tick = frosted_tick,
    .neighbor_changed = frosted_neighbor, .state_from_meta = frosted_from_meta,
    .meta_from_state = frosted_to_meta, .pick_item = frosted_pick,
};

static void slime_fallen(const Block *b, World *w, int x, int y, int z, Entity *e, float dist) {
    entity_fall(e, dist, entity_is_sneaking(e) ? 1.0f : 0.0f);
}
static void slime_landed(const Block *b, World *w, Entity *e) {
    if (entity_is_sneaking(e)) {
        entity_set_motion_y(e, 0.0);
    } else if (e->motionY < 0.0) {
        e->motionY = -e->motionY;
        if (!entity_is_living(e)) e->motionY *= 0.8;
    }
}
static void slime_walk(const Block *b, World *w, int x, int y, int z, Entity *e) {
    if (fabs(e->motionY) < 0.1 && !entity_is_sneaking(e)) {
        double d = 0.4 + fabs(e->motionY) * 0.2;
        e->motionX *= d;
        e->motionZ *= d;
    }
}
static const BlockClass CLS_SLIME = {
    .java_name = "BlockSlime", BREAKABLE_FIELDS, .on_fallen_upon = slime_fallen, .on_landed = slime_landed, .on_entity_walk = slime_walk,
};

/* ------------------------------------------------------------------ misc single-purpose classes */
static int bookshelf_quantity(const Block *b, BState s, int fortune, JRandom *r) { return 3; }
static int bookshelf_item(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_BOOK; }
static const BlockClass CLS_BOOKSHELF = {.java_name = "BlockBookshelf", .quantity_dropped = bookshelf_quantity, .item_dropped = bookshelf_item};

static int four(const Block *b, BState s, int fortune, JRandom *r) { return 4; }
static int snow_item(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_SNOWBALL; }
static void snow_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (world_get_light_for(w, LIGHT_BLOCK, x, y, z) > 11) {
        block_drop_as_item(b, w, x, y, z, world_get_state(w, x, y, z), 0);
        world_set_air(w, x, y, z);
    }
}
static const BlockClass CLS_SNOW_BLOCK = {
    .java_name = "BlockSnowBlock", .item_dropped = snow_item, .quantity_dropped = four, .update_tick = snow_tick,
};
static int clay_item(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_CLAY_BALL; }
static const BlockClass CLS_CLAY = {.java_name = "BlockClay", .item_dropped = clay_item, .quantity_dropped = four};

static int soul_sand_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) { *out = aabb(0, 0, 0, 1, 0.875, 1); return 1; }
static void soul_sand_collide(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) { e->motionX *= 0.4; e->motionZ *= 0.4; }
static const BlockClass CLS_SOUL_SAND = {.java_name = "BlockSoulSand", .collision_box = soul_sand_collision, .on_entity_collision = soul_sand_collide};

static int glowstone_quantity(const Block *b, BState s, int fortune, JRandom *r) {
    int n = 2 + jr_next_int_n(r, 3);
    return clampi(n + jr_next_int_n(r, fortune + 1), 1, 4);
}
static int glowstone_item(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_GLOWSTONE_DUST; }
static const BlockClass CLS_GLOWSTONE = {.java_name = "BlockGlowstone", .quantity_dropped = glowstone_quantity, .item_dropped = glowstone_item};

static int sea_lantern_quantity(const Block *b, BState s, int fortune, JRandom *r) {
    int n = 2 + jr_next_int_n(r, 2);
    return clampi(n + jr_next_int_n(r, fortune + 1), 1, 5);
}
static int sea_lantern_item(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_PRISMARINE_CRYSTALS; }
static const BlockClass CLS_SEA_LANTERN = {.java_name = "BlockSeaLantern", .quantity_dropped = sea_lantern_quantity, .item_dropped = sea_lantern_item};

static int melon_quantity(const Block *b, BState s, int fortune, JRandom *r) {
    int n = 3 + jr_next_int_n(r, 5);
    n += jr_next_int_n(r, 1 + fortune);
    return n < 9 ? n : 9;
}
static int melon_item(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_MELON; }
static const BlockClass CLS_MELON = {.java_name = "BlockMelon", .quantity_dropped = melon_quantity, .item_dropped = melon_item};

static int power_true(const Block *b, BState s) { return 1; }
static int power_15(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return 15; }
static const BlockClass CLS_COMPRESSED_POWERED = {.java_name = "BlockCompressedPowered", .can_provide_power = power_true, .weak_power = power_15};

static const BlockClass CLS_BARRIER = {
    .java_name = "BlockBarrier", .render_type = render_invisible, .is_opaque_cube = not_opaque, .ao_light_value = ao_one,
    .model_location = no_model,
};

static AABB structure_void_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0.3, 0.3, 0.3, 0.7, 0.7, 0.7); }
static const BlockClass CLS_STRUCTURE_VOID = {
    .java_name = "BlockStructureVoid", .render_type = render_invisible, .collision_box = no_collision, .bounding_box = structure_void_bb,
    .is_opaque_cube = not_opaque, .is_full_cube = not_full, .ao_light_value = ao_one, .face_shape = shape_undefined,
    .model_location = no_model,
};

static void magma_walk(const Block *b, World *w, int x, int y, int z, Entity *e) {
    /* BlockMagma.onEntityWalk: living, not fire immune, no Frost Walker (EnchantmentHelper.hasFrostWalkerEnchantment:
     * getMaxEnchantmentLevel over the enchantment's slots, FEET only) */
    if (!e->isImmuneToFire && entity_is_living(e) && ench_level(entity_equipment(e, EQ_FEET), ENCH_FROST_WALKER_) <= 0)
        entity_attack(e, DMG_HOT_FLOOR, 1.0f);
}
static void magma_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    int id = BS_ID(world_get_state(w, x, y + 1, z));
    if (id != ID_WATER && id != ID_FLOWING_WATER) return;
    world_set_air(w, x, y + 1, z);
    float pitch = 2.6f + jr_float_diff(&w->rand) * 0.8f;
    world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, "block.fire.extinguish", SOUND_CAT_BLOCKS, 0.5f, pitch);
    /* ((WorldServer)world).spawnParticle(SMOKE_LARGE, above + (0.5, 0.25, 0.5), 8, 0.5, 0.25, 0.5, 0.0): one packet;
     * each client spreads the eight from its own Random */
    world_server_particles(w, PT_SMOKE_LARGE, x + 0.5, y + 1.25, z + 0.5, 8, 0.5, 0.25, 0.5, 0.0, 0);
}
static const BlockClass CLS_MAGMA = {.java_name = "BlockMagma", .on_entity_walk = magma_walk, .update_tick = magma_tick};

/* ------------------------------------------------------------------ horizontal: pumpkin, glazed terracotta */
static BState hfacing_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_HFACING, hf_from_horizontal_index(meta)); }
static int hfacing_to_meta(const Block *b, BState s) { return hf_to_horizontal_index(bs_get(s, &PROP_HFACING)); }
static BState hfacing_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                                int meta, Entity *placer) {
    if (!placer) return b->default_state;
    return bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_OPPOSITE[entity_horizontal_facing(placer)]));
}
static int pumpkin_can_place(const Block *b, World *w, int x, int y, int z) {
    BState below = world_get_state(w, x, y - 1, z);
    /* BlockPumpkin.canPlaceBlockAt: block.material.isReplaceable() (water, lava, fire, any snow layer, ...) */
    return bs_block(world_get_state(w, x, y, z))->material->replaceable && bs_block(below)->cls->is_top_solid(bs_block(below), below);
}
void block_pumpkin_try_spawn_golem(World *w, int x, int y, int z);   /* block_patterns.c */
static void pumpkin_added(const Block *b, World *w, int x, int y, int z, BState s) { block_pumpkin_try_spawn_golem(w, x, y, z); }
static const BlockClass CLS_PUMPKIN = {
    .java_name = "BlockPumpkin", .state_from_meta = hfacing_from_meta, .meta_from_state = hfacing_to_meta,
    .state_for_placement = hfacing_placement, .can_place_at = pumpkin_can_place,
    .on_block_added = pumpkin_added,
};
static const BlockClass CLS_GLAZED_TERRACOTTA = {
    .java_name = "BlockGlazedTerracotta", .state_from_meta = hfacing_from_meta, .meta_from_state = hfacing_to_meta,
    .state_for_placement = hfacing_placement,
};

/* ------------------------------------------------------------------ structure block */
static BState structure_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_MODE, meta >= 0 && meta < 4 ? meta : 0); }
static int structure_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_MODE); }
static BState structure_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                                  int meta, Entity *placer) {
    return bs_with(b->default_state, &PROP_MODE, 3);
}
/* onBlockActivated / onBlockPlacedBy / neighborChanged act on TileEntityStructure (structure_block.c) */
int  structure_block_used_by(World *w, int x, int y, int z, Entity *player);
void structure_block_created_by(World *w, int x, int y, int z, Entity *placer);
void structure_block_neighbor_changed(World *w, int x, int y, int z);
void structure_block_install(void);
static int structure_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face,
                               float hx, float hy, float hz) {
    (void)b; (void)s; (void)hand; (void)face; (void)hx; (void)hy; (void)hz;
    return structure_block_used_by(w, x, y, z, player);
}
static void structure_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    (void)b; (void)s; (void)st;
    structure_block_created_by(w, x, y, z, placer);
}
static void structure_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    (void)b; (void)s; (void)from; (void)fx; (void)fy; (void)fz;
    structure_block_neighbor_changed(w, x, y, z);
}
static const BlockClass CLS_STRUCTURE = {
    .java_name = "BlockStructure", .quantity_dropped = drop_none, .state_for_placement = structure_placement,
    .state_from_meta = structure_from_meta, .meta_from_state = structure_to_meta,
    .on_activated = structure_activated, .on_placed_by = structure_placed_by, .neighbor_changed = structure_neighbor,
};

/* ------------------------------------------------------------------ registration */
static Block *reg(int id, const char *name, const BlockClass *cls, const Material *mat, const VarInfo *vi) {
    Block *b = vi ? block_register(id, name, cls, mat, 1, vi->var) : block_register(id, name, cls, mat, 0);
    b->data = (void *)vi;
    return b;
}
static void props(Block *b, float hardness, float resistance, SoundTypeId sound, const char *key) {
    if (hardness != 0.0f) block_set_hardness(b, hardness);
    if (resistance != 0.0f) block_set_resistance(b, resistance);
    b->sound = sound;
    b->translation_key = key;
}

static void reg_leaves(int id, const char *name, const BlockClass *cls, const VarInfo *vi) {
    Block *b = block_register(id, name, cls, &MAT_LEAVES, 3, vi->var, &PROP_CHECK_DECAY, &PROP_DECAYABLE);
    b->data = (void *)vi;
    b->flags |= BF_FULL_BLOCK; /* the Java constructor runs while leavesFancy is still false */
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.2f);
    b->light_opacity = 1;
    b->sound = SOUND_PLANT;
    b->default_state = bs_with(bs_with(BS_MAKE(id, 0), &PROP_CHECK_DECAY, 1), &PROP_DECAYABLE, 1);
    b->translation_key = "leaves";
    b->layer = g_leaves_fancy ? LAYER_CUTOUT_MIPPED : LAYER_SOLID; /* renderer must refresh when fancy graphics toggles */
}

static void reg_log(int id, const char *name, const BlockClass *cls, const VarInfo *vi) {
    Block *b = block_register(id, name, cls, &MAT_WOOD, 2, vi->var, &PROP_LOG_AXIS);
    b->data = (void *)vi;
    block_set_hardness(b, 2.0f);
    b->sound = SOUND_WOOD;
    b->default_state = bs_with(BS_MAKE(id, 0), &PROP_LOG_AXIS, 1);
    b->translation_key = "log";
}

void blocks_register_terrain(void) {
    static const char *const glazed_keys[16] = {
        "glazedTerracottaWhite", "glazedTerracottaOrange", "glazedTerracottaMagenta", "glazedTerracottaLightBlue",
        "glazedTerracottaYellow", "glazedTerracottaLime", "glazedTerracottaPink", "glazedTerracottaGray",
        "glazedTerracottaSilver", "glazedTerracottaCyan", "glazedTerracottaPurple", "glazedTerracottaBlue",
        "glazedTerracottaBrown", "glazedTerracottaGreen", "glazedTerracottaRed", "glazedTerracottaBlack"};
    static const char *const glazed_names[16] = {
        "white_glazed_terracotta", "orange_glazed_terracotta", "magenta_glazed_terracotta", "light_blue_glazed_terracotta",
        "yellow_glazed_terracotta", "lime_glazed_terracotta", "pink_glazed_terracotta", "gray_glazed_terracotta",
        "silver_glazed_terracotta", "cyan_glazed_terracotta", "purple_glazed_terracotta", "blue_glazed_terracotta",
        "brown_glazed_terracotta", "green_glazed_terracotta", "red_glazed_terracotta", "black_glazed_terracotta"};
    Block *b;

    b = reg(0, "air", &CLS_AIR, &MAT_AIR, NULL);
    b->translation_key = "air";

    b = reg(1, "stone", &CLS_STONE, &MAT_ROCK, &VI_STONE);
    props(b, 1.5f, 10.0f, SOUND_STONE, "stone");

    b = block_register(2, "grass", &CLS_GRASS, &MAT_GRASS, 1, &PROP_SNOWY);
    b->flags |= BF_TICKS_RANDOMLY;
    props(b, 0.6f, 0, SOUND_PLANT, "grass");
    b->layer = LAYER_CUTOUT_MIPPED;

    b = block_register(3, "dirt", &CLS_DIRT, &MAT_GROUND, 2, &PROP_DIRT_VARIANT, &PROP_SNOWY);
    b->data = (void *)&VI_DIRT;
    props(b, 0.5f, 0, SOUND_GROUND, "dirt");

    b = reg(4, "cobblestone", NULL, &MAT_ROCK, NULL);
    props(b, 2.0f, 10.0f, SOUND_STONE, "stonebrick");

    b = reg(5, "planks", &CLS_PLANKS, &MAT_WOOD, &VI_PLANKS);
    props(b, 2.0f, 5.0f, SOUND_WOOD, "wood");

    b = reg(7, "bedrock", &CLS_EMPTY_DROPS, &MAT_ROCK, NULL);
    B_UNBREAKABLE(b);
    props(b, 0, 6000000.0f, SOUND_STONE, "bedrock");
    b->flags |= BF_NO_STATS;

    b = reg(12, "sand", &CLS_SAND, &MAT_SAND, &VI_SAND);
    props(b, 0.5f, 0, SOUND_SAND, "sand");

    b = reg(13, "gravel", &CLS_GRAVEL, &MAT_SAND, NULL);
    props(b, 0.6f, 0, SOUND_GROUND, "gravel");

    b = reg(14, "gold_ore", &CLS_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreGold");
    b = reg(15, "iron_ore", &CLS_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreIron");
    b = reg(16, "coal_ore", &CLS_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreCoal");

    reg_log(17, "log", &CLS_OLD_LOG, &VI_OLD_LOG);
    reg_leaves(18, "leaves", &CLS_OLD_LEAF, &VI_OLD_LEAF);

    b = block_register(19, "sponge", &CLS_SPONGE, &MAT_SPONGE, 1, &PROP_WET);
    props(b, 0.6f, 0, SOUND_PLANT, "sponge");

    b = reg(20, "glass", &CLS_GLASS, &MAT_GLASS, NULL);
    props(b, 0.3f, 0, SOUND_GLASS, "glass");
    b->layer = LAYER_CUTOUT;

    b = reg(21, "lapis_ore", &CLS_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreLapis");
    b = reg(22, "lapis_block", NULL, &MAT_IRON, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "blockLapis");

    b = reg(24, "sandstone", &CLS_SANDSTONE, &MAT_ROCK, &VI_SANDSTONE);
    b->sound = SOUND_STONE;
    block_set_hardness(b, 0.8f);
    b->translation_key = "sandStone";

    b = reg(35, "wool", &CLS_COLORED, &MAT_CLOTH, &VI_WOOL);
    props(b, 0.8f, 0, SOUND_CLOTH, "cloth");

    b = reg(41, "gold_block", NULL, &MAT_IRON, NULL);
    props(b, 3.0f, 10.0f, SOUND_METAL, "blockGold");
    b = reg(42, "iron_block", NULL, &MAT_IRON, NULL);
    props(b, 5.0f, 10.0f, SOUND_METAL, "blockIron");
    b = reg(45, "brick_block", NULL, &MAT_ROCK, NULL);
    props(b, 2.0f, 10.0f, SOUND_STONE, "brick");
    b = reg(47, "bookshelf", &CLS_BOOKSHELF, &MAT_WOOD, NULL);
    props(b, 1.5f, 0, SOUND_WOOD, "bookshelf");
    b = reg(48, "mossy_cobblestone", NULL, &MAT_ROCK, NULL);
    props(b, 2.0f, 10.0f, SOUND_STONE, "stoneMoss");
    b = reg(49, "obsidian", &CLS_OBSIDIAN, &MAT_ROCK, NULL);
    props(b, 50.0f, 2000.0f, SOUND_STONE, "obsidian");
    b = reg(56, "diamond_ore", &CLS_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreDiamond");
    b = reg(57, "diamond_block", NULL, &MAT_IRON, NULL);
    props(b, 5.0f, 10.0f, SOUND_METAL, "blockDiamond");

    b = reg(73, "redstone_ore", &CLS_REDSTONE_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreRedstone");
    b = reg(74, "lit_redstone_ore", &CLS_REDSTONE_ORE, &MAT_ROCK, NULL);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_light_level(b, 0.625f);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreRedstone");

    b = reg(79, "ice", &CLS_ICE, &MAT_ICE, NULL);
    b->slipperiness = 0.98f;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->light_opacity = 3;
    b->sound = SOUND_GLASS;
    b->translation_key = "ice";
    b->layer = LAYER_TRANSLUCENT;

    b = reg(80, "snow", &CLS_SNOW_BLOCK, &MAT_CRAFTED_SNOW, NULL);
    b->flags |= BF_TICKS_RANDOMLY;
    props(b, 0.2f, 0, SOUND_SNOW, "snow");

    b = reg(82, "clay", &CLS_CLAY, &MAT_CLAY, NULL);
    props(b, 0.6f, 0, SOUND_GROUND, "clay");

    b = block_register(86, "pumpkin", &CLS_PUMPKIN, &MAT_GOURD, 1, &PROP_HFACING);
    b->default_state = bs_with(BS_MAKE(86, 0), &PROP_HFACING, face_to_hf(FACE_NORTH));
    b->flags |= BF_TICKS_RANDOMLY;
    props(b, 1.0f, 0, SOUND_WOOD, "pumpkin");

    b = reg(87, "netherrack", &CLS_NETHERRACK, &MAT_ROCK, NULL);
    props(b, 0.4f, 0, SOUND_STONE, "hellrock");
    b = reg(88, "soul_sand", &CLS_SOUL_SAND, &MAT_SAND, NULL);
    props(b, 0.5f, 0, SOUND_SAND, "hellsand");

    b = reg(89, "glowstone", &CLS_GLOWSTONE, &MAT_GLASS, NULL);
    block_set_hardness(b, 0.3f);
    b->sound = SOUND_GLASS;
    block_set_light_level(b, 1.0f);
    b->translation_key = "lightgem";

    b = block_register(91, "lit_pumpkin", &CLS_PUMPKIN, &MAT_GOURD, 1, &PROP_HFACING);
    b->default_state = bs_with(BS_MAKE(91, 0), &PROP_HFACING, face_to_hf(FACE_NORTH));
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 1.0f);
    b->sound = SOUND_WOOD;
    block_set_light_level(b, 1.0f);
    b->translation_key = "litpumpkin";

    b = reg(95, "stained_glass", &CLS_STAINED_GLASS, &MAT_GLASS, &VI_STAINED_GLASS);
    props(b, 0.3f, 0, SOUND_GLASS, "stainedGlass");
    b->layer = LAYER_TRANSLUCENT;

    b = reg(97, "monster_egg", &CLS_SILVERFISH, &MAT_CLAY, &VI_SILVERFISH);
    block_set_hardness(b, 0.0f);
    block_set_hardness(b, 0.75f);
    b->translation_key = "monsterStoneEgg";

    b = reg(98, "stonebrick", &CLS_STONEBRICK, &MAT_ROCK, &VI_STONEBRICK);
    props(b, 1.5f, 10.0f, SOUND_STONE, "stonebricksmooth");

    b = reg(103, "melon_block", &CLS_MELON, &MAT_GOURD, NULL);
    props(b, 1.0f, 0, SOUND_WOOD, "melon");

    b = block_register(110, "mycelium", &CLS_MYCELIUM, &MAT_GRASS, 1, &PROP_SNOWY);
    b->flags |= BF_TICKS_RANDOMLY;
    props(b, 0.6f, 0, SOUND_PLANT, "mycel");

    b = reg(112, "nether_brick", &CLS_NETHER_BRICK, &MAT_ROCK, NULL);
    props(b, 2.0f, 10.0f, SOUND_STONE, "netherBrick");
    b = reg(121, "end_stone", NULL, &MAT_ROCK, NULL);
    props(b, 3.0f, 15.0f, SOUND_STONE, "whiteStone");
    b = reg(129, "emerald_ore", &CLS_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "oreEmerald");
    b = reg(133, "emerald_block", NULL, &MAT_IRON, NULL);
    props(b, 5.0f, 10.0f, SOUND_METAL, "blockEmerald");
    b = reg(152, "redstone_block", &CLS_COMPRESSED_POWERED, &MAT_IRON, NULL);
    props(b, 5.0f, 10.0f, SOUND_METAL, "blockRedstone");
    b = reg(153, "quartz_ore", &CLS_ORE, &MAT_ROCK, NULL);
    props(b, 3.0f, 5.0f, SOUND_STONE, "netherquartz");

    b = reg(155, "quartz_block", &CLS_QUARTZ, &MAT_ROCK, &VI_QUARTZ);
    b->sound = SOUND_STONE;
    block_set_hardness(b, 0.8f);
    b->translation_key = "quartzBlock";

    b = reg(159, "stained_hardened_clay", &CLS_STAINED_CLAY, &MAT_ROCK, &VI_STAINED_CLAY);
    props(b, 1.25f, 7.0f, SOUND_STONE, "clayHardenedStained");

    reg_leaves(161, "leaves2", &CLS_NEW_LEAF, &VI_NEW_LEAF);
    reg_log(162, "log2", &CLS_NEW_LOG, &VI_NEW_LOG);

    b = reg(165, "slime", &CLS_SLIME, &MAT_CLAY, NULL);
    b->slipperiness = 0.8f;
    b->translation_key = "slime";
    b->sound = SOUND_SLIME;
    b->layer = LAYER_TRANSLUCENT;

    b = reg(166, "barrier", &CLS_BARRIER, &MAT_BARRIER, NULL);
    B_UNBREAKABLE(b);
    block_set_resistance(b, 6000001.0f);
    b->flags |= BF_NO_STATS | BF_TRANSLUCENT;
    b->translation_key = "barrier";

    b = reg(168, "prismarine", &CLS_PRISMARINE, &MAT_ROCK, &VI_PRISMARINE);
    props(b, 1.5f, 10.0f, SOUND_STONE, "prismarine");

    b = reg(169, "sea_lantern", &CLS_SEA_LANTERN, &MAT_GLASS, NULL);
    block_set_hardness(b, 0.3f);
    b->sound = SOUND_GLASS;
    block_set_light_level(b, 1.0f);
    b->translation_key = "seaLantern";

    b = block_register(170, "hay_block", &CLS_HAY, &MAT_GRASS, 1, &PROP_AXIS);
    b->default_state = bs_with(BS_MAKE(170, 0), &PROP_AXIS, 1);
    props(b, 0.5f, 0, SOUND_PLANT, "hayBlock");

    b = reg(172, "hardened_clay", &CLS_HARDENED_CLAY, &MAT_ROCK, NULL);
    props(b, 1.25f, 7.0f, SOUND_STONE, "clayHardened");
    b = reg(173, "coal_block", NULL, &MAT_ROCK, NULL);
    props(b, 5.0f, 10.0f, SOUND_STONE, "blockCoal");

    b = reg(174, "packed_ice", &CLS_PACKED_ICE, &MAT_PACKED_ICE, NULL);
    b->slipperiness = 0.98f;
    props(b, 0.5f, 0, SOUND_GLASS, "icePacked");

    b = reg(179, "red_sandstone", &CLS_RED_SANDSTONE, &MAT_ROCK, &VI_RED_SANDSTONE);
    b->sound = SOUND_STONE;
    block_set_hardness(b, 0.8f);
    b->translation_key = "redSandStone";

    b = reg(201, "purpur_block", NULL, &MAT_ROCK, NULL);
    props(b, 1.5f, 10.0f, SOUND_STONE, "purpurBlock");

    b = block_register(202, "purpur_pillar", &CLS_PILLAR, &MAT_ROCK, 1, &PROP_AXIS);
    props(b, 1.5f, 10.0f, SOUND_STONE, "purpurPillar");

    b = reg(206, "end_bricks", NULL, &MAT_ROCK, NULL);
    b->sound = SOUND_STONE;
    block_set_hardness(b, 0.8f);
    b->translation_key = "endBricks";

    b = block_register(212, "frosted_ice", &CLS_FROSTED_ICE, &MAT_ICE, 1, &PROP_AGE3);
    b->slipperiness = 0.98f;
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    b->light_opacity = 3;
    b->sound = SOUND_GLASS;
    b->translation_key = "frostedIce";
    b->layer = LAYER_TRANSLUCENT;

    b = reg(213, "magma", &CLS_MAGMA, &MAT_ROCK, NULL);
    block_set_light_level(b, 0.2f);
    b->flags |= BF_TICKS_RANDOMLY;
    props(b, 0.5f, 0, SOUND_STONE, "magma");

    b = reg(214, "nether_wart_block", NULL, &MAT_GRASS, NULL);
    props(b, 1.0f, 0, SOUND_WOOD, "netherWartBlock");
    b = reg(215, "red_nether_brick", &CLS_NETHER_BRICK, &MAT_ROCK, NULL);
    props(b, 2.0f, 10.0f, SOUND_STONE, "redNetherBrick");

    b = block_register(216, "bone_block", &CLS_BONE, &MAT_ROCK, 1, &PROP_AXIS);
    props(b, 2.0f, 0, SOUND_STONE, "boneBlock");

    b = reg(217, "structure_void", &CLS_STRUCTURE_VOID, &MAT_STRUCTURE_VOID, NULL);
    b->translation_key = "structureVoid";

    for (int i = 0; i < 16; i++) {
        b = block_register(235 + i, glazed_names[i], &CLS_GLAZED_TERRACOTTA, &MAT_ROCK, 1, &PROP_HFACING);
        props(b, 1.4f, 0, SOUND_STONE, glazed_keys[i]);
    }

    b = reg(251, "concrete", &CLS_COLORED, &MAT_ROCK, &VI_CONCRETE);
    props(b, 1.8f, 0, SOUND_STONE, "concrete");

    b = reg(252, "concrete_powder", &CLS_CONCRETE_POWDER, &MAT_SAND, &VI_CONCRETE_POWDER);
    props(b, 0.5f, 0, SOUND_SAND, "concretePowder");

    b = block_register(255, "structure_block", &CLS_STRUCTURE, &MAT_IRON, 1, &PROP_MODE);
    b->flags |= BF_HAS_TILE_ENTITY;
    B_UNBREAKABLE(b);
    block_set_resistance(b, 6000000.0f);
    b->translation_key = "structureBlock";
    structure_block_install();   /* g_structure_block_action for the structure editor (SAVE / LOAD / DETECT) */
}

/* blocks_plants.c - plants and growables: saplings, web, grass, flowers, mushrooms, crops, farmland, cactus, reeds,
 * huge mushrooms, stems, vines, lily pads, nether wart, dragon egg, cocoa, double plants, chorus.
 * (net.minecraft.block.BlockBush and subclasses, BlockWeb, BlockFarmland, BlockCactus, BlockReed, BlockVine, ...)
 *
 * Public functions (not in a header yet):
 *   int block_try_bonemeal(World *w, int x, int y, int z, JRandom *rand);
 *   int block_plants_drop_with_chance(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune);
 *   int block_plants_harvest(const Block *b, World *w, Entity *player, int x, int y, int z, BState s, const ItemStack *tool);
 *   void block_farmland_turn_to_dirt(World *w, int x, int y, int z);   (BlockFarmland.turnToDirt, used by BlockGrassPath)
 */
#include "blocks_internal.h"
#include "gen.h"
#include "mods.h"
#include "player.h"
#include <math.h>
#include <stdlib.h>

void entity_set_in_web(Entity *e);
int treegen_generate(World *w, JRandom *rand, int x, int y, int z, int kind, int wood_variant, int notify, int param1, int param2);
int block_try_bonemeal(World *w, int x, int y, int z, JRandom *rand);
int block_plants_drop_with_chance(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune);
int block_plants_harvest(const Block *b, World *w, Entity *player, int x, int y, int z, BState s, const ItemStack *tool);

/* must match treegen.c */
enum { TREEGEN_OAK, TREEGEN_BIG_OAK, TREEGEN_BIRCH, TREEGEN_SPRUCE, TREEGEN_MEGA_PINE, TREEGEN_MEGA_JUNGLE,
       TREEGEN_SAVANNA, TREEGEN_CANOPY, TREEGEN_HUGE_MUSHROOM };

/* Items.* ids (Item.registerItems) */
enum {
    IT_STICK = 280, IT_STRING = 287, IT_WHEAT_SEEDS = 295, IT_WHEAT = 296, IT_REEDS = 338, IT_DYE = 351, IT_SHEARS = 359,
    IT_PUMPKIN_SEEDS = 361, IT_MELON_SEEDS = 362, IT_NETHER_WART = 372, IT_CARROT = 391, IT_POTATO = 392,
    IT_POISONOUS_POTATO = 394, IT_CHORUS_FRUIT = 432, IT_BEETROOT = 434, IT_BEETROOT_SEEDS = 435
};
enum { ID_STAINED_HARDENED_CLAY_ = 159, ID_HARDENED_CLAY_ = 172, ID_BROWN_MUSHROOM_BLOCK_ = 99, ID_RED_MUSHROOM_BLOCK_ = 100, ID_DRAGON_EGG_ = 122 };
/* DamageSource.CACTUS - no shared damage source enum exists yet */
enum { DMG_CACTUS = 3 };
enum { PARTICLE_PORTAL = 24 };

/* ------------------------------------------------------------------ properties */
static const char *const V_NUM[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15"};
static const char *const V_SAPLING_TYPE[] = {"oak", "spruce", "birch", "jungle", "acacia", "dark_oak"};
static const char *const V_GRASS_TYPE[] = {"dead_bush", "tall_grass", "fern"};
static const char *const V_YELLOW_TYPE[] = {"dandelion"};
static const char *const V_RED_TYPE[] = {"poppy", "blue_orchid", "allium", "houstonia", "red_tulip", "orange_tulip",
                                         "white_tulip", "pink_tulip", "oxeye_daisy"};
static const char *const V_HUGE_MUSHROOM[] = {"north_west", "north", "north_east", "west", "center", "east", "south_west",
                                              "south", "south_east", "stem", "all_inside", "all_outside", "all_stem"};
static const char *const V_STEM_FACING[] = {"up", "north", "south", "west", "east"};
static const char *const V_PLANT_VARIANT[] = {"sunflower", "syringa", "double_grass", "double_fern", "double_rose", "paeonia"};

static const Property P_SAPLING_TYPE = {"type", 6, V_SAPLING_TYPE};
static const Property P_STAGE = {"stage", 2, V_NUM};
static const Property P_GRASS_TYPE = {"type", 3, V_GRASS_TYPE};
static const Property P_YELLOW_TYPE = {"type", 1, V_YELLOW_TYPE};
static const Property P_RED_TYPE = {"type", 9, V_RED_TYPE};
static const Property P_HUGE_MUSHROOM = {"variant", 13, V_HUGE_MUSHROOM};
static const Property P_STEM_FACING = {"facing", 5, V_STEM_FACING};   /* BlockTorch.FACING (not down) */
static const Property P_COCOA_AGE = {"age", 3, V_NUM};
static const Property P_PLANT_VARIANT = {"variant", 6, V_PLANT_VARIANT};
/* BlockDoublePlant.HALF uses PROP_HALF_DOOR (upper=0, lower=1) */
enum { HALF_UPPER = 0, HALF_LOWER = 1 };
enum { PLANT_SUNFLOWER, PLANT_SYRINGA, PLANT_GRASS, PLANT_FERN, PLANT_ROSE, PLANT_PAEONIA };
enum { HM_STEM = 9, HM_ALL_INSIDE = 10, HM_ALL_OUTSIDE = 11 };

/* ------------------------------------------------------------------ small helpers */
static const Facing PLANE_H[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};  /* EnumFacing.Plane.HORIZONTAL */

static BState st_at(World *w, int x, int y, int z) { return world_get_state(w, x, y, z); }
static int id_at(World *w, int x, int y, int z) { return BS_ID(world_get_state(w, x, y, z)); }
static const Material *mat_at(World *w, int x, int y, int z) { return blk_material(world_get_state(w, x, y, z)); }
static int named_get(BState s, const char *name) {
    const Block *b = bs_block(s);
    for (int i = 0; i < b->prop_count; i++)
        if (!strcmp(b->props[i]->name, name)) return bs_get(s, b->props[i]);
    return -1;
}
static int rand_between(JRandom *r, int lo, int hi) { return lo >= hi ? lo : jr_next_int_n(r, hi - lo + 1) + lo; } /* MathHelper.getInt */
static int rand_diff(JRandom *r, int n) { int a = jr_next_int_n(r, n); return a - jr_next_int_n(r, n); }
static void spawn_item(World *w, int x, int y, int z, int id, int count, int damage) {
    block_spawn_as_entity(w, x, y, z, stack_make(id, count, damage));
}

static int f_false(const Block *b, BState s) { return 0; }
static int no_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) { return 0; }
static FaceShape shape_undefined(const Block *b, BState s, World *w, int x, int y, int z, Facing f) { return SHAPE_UNDEFINED; }
static int always_replaceable(const Block *b, World *w, int x, int y, int z) { return 1; }
static int base_can_place(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *h = bs_block(s);
    return h->cls->is_replaceable(h, w, x, y, z);
}

/* ------------------------------------------------------------------ drops */
/* Block.dropBlockAsItemWithChance */
static void default_drop(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune) {
    if (w->is_remote) return;
    int n = b->cls->quantity_dropped(b, s, fortune, &w->rand);
    for (int i = 0; i < n; i++) {
        if (jr_next_float(&w->rand) > chance) continue;
        int item = b->cls->item_dropped(b, s, &w->rand, fortune);
        if (item <= 0) continue;
        spawn_item(w, x, y, z, item, 1, b->cls->damage_dropped(b, s));
    }
}

static int is_crop(int id) { return id == ID_WHEAT || id == ID_CARROTS || id == ID_POTATOES || id == ID_BEETROOTS; }
static const Property *crop_prop(const Block *b) { return b->id == ID_BEETROOTS ? &PROP_AGE3 : &PROP_AGE7; }
static int crop_max_age(const Block *b) { return b->id == ID_BEETROOTS ? 3 : 7; }
static int crop_age(const Block *b, BState s) { return bs_get(s, crop_prop(b)); }
static int crop_seed(const Block *b) {
    switch (b->id) {
    case ID_CARROTS: return IT_CARROT;
    case ID_POTATOES: return IT_POTATO;
    case ID_BEETROOTS: return IT_BEETROOT_SEEDS;
    default: return IT_WHEAT_SEEDS;
    }
}
static int crop_crop(const Block *b) {
    switch (b->id) {
    case ID_CARROTS: return IT_CARROT;
    case ID_POTATOES: return IT_POTATO;
    case ID_BEETROOTS: return IT_BEETROOT;
    default: return IT_WHEAT;
    }
}

/* dispatches the overridden dropBlockAsItemWithChance implementations */
static void plant_drop(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune) {
    switch (b->id) {
    case ID_WHEAT: case ID_CARROTS: case ID_POTATOES: case ID_BEETROOTS: {
        default_drop(b, w, x, y, z, s, chance, 0);
        if (w->is_remote) return;
        int age = crop_age(b, s), max = crop_max_age(b);
        if (age >= max)
            for (int i = 0; i < 3 + fortune; i++)
                if (jr_next_int_n(&w->rand, 2 * max) <= age) spawn_item(w, x, y, z, crop_seed(b), 1, 0);
        if (b->id == ID_POTATOES && age >= max && jr_next_int_n(&w->rand, 50) == 0)
            spawn_item(w, x, y, z, IT_POISONOUS_POTATO, 1, 0);
        return;
    }
    case ID_PUMPKIN_STEM: case ID_MELON_STEM: {
        default_drop(b, w, x, y, z, s, chance, fortune);
        if (w->is_remote) return;
        int age = bs_get(s, &PROP_AGE7);
        for (int i = 0; i < 3; i++)
            if (jr_next_int_n(&w->rand, 15) <= age)
                spawn_item(w, x, y, z, b->id == ID_PUMPKIN_STEM ? IT_PUMPKIN_SEEDS : IT_MELON_SEEDS, 1, 0);
        return;
    }
    case ID_NETHER_WART: {
        if (w->is_remote) return;
        int n = 1;
        if (bs_get(s, &PROP_AGE3) >= 3) {
            n = 2 + jr_next_int_n(&w->rand, 3);
            if (fortune > 0) n += jr_next_int_n(&w->rand, fortune + 1);
        }
        for (int i = 0; i < n; i++) spawn_item(w, x, y, z, IT_NETHER_WART, 1, 0);
        return;
    }
    case ID_COCOA: {
        int n = bs_get(s, &P_COCOA_AGE) >= 2 ? 3 : 1;
        for (int i = 0; i < n; i++) spawn_item(w, x, y, z, IT_DYE, 1, 3); /* EnumDyeColor.BROWN.getDyeDamage() */
        return;
    }
    default:
        default_drop(b, w, x, y, z, s, chance, fortune);
    }
}

int block_plants_drop_with_chance(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune) {
    if (!is_crop(b->id) && b->id != ID_PUMPKIN_STEM && b->id != ID_MELON_STEM && b->id != ID_NETHER_WART && b->id != ID_COCOA)
        return 0;
    plant_drop(b, w, x, y, z, s, chance, fortune);
    return 1;
}

/* harvestBlock overrides. Returns 1 if the drops were fully handled (shears / chorus flower), 0 for the default path. */
int block_plants_harvest(const Block *b, World *w, Entity *player, int x, int y, int z, BState s, const ItemStack *tool) {
    int shears = !w->is_remote && !stack_empty(tool) && tool->id == IT_SHEARS;
    switch (b->id) {
    case ID_WEB:
        if (!shears) return 0;
        spawn_item(w, x, y, z, ID_WEB, 1, 0);
        return 1;
    case ID_TALLGRASS:
        if (!shears) return 0;
        spawn_item(w, x, y, z, ID_TALLGRASS, 1, bs_get(s, &P_GRASS_TYPE));
        return 1;
    case ID_DEADBUSH:
        if (!shears) return 0;
        spawn_item(w, x, y, z, ID_DEADBUSH, 1, 0);
        return 1;
    case ID_VINE:
        if (!shears) return 0;
        spawn_item(w, x, y, z, ID_VINE, 1, 0);
        return 1;
    case ID_DOUBLE_PLANT: {
        int v = bs_get(s, &P_PLANT_VARIANT);
        if (!shears || bs_get(s, &PROP_HALF_DOOR) != HALF_LOWER || (v != PLANT_GRASS && v != PLANT_FERN)) return 0;
        spawn_item(w, x, y, z, ID_TALLGRASS, 2, v == PLANT_GRASS ? 1 : 2);
        return 1;
    }
    case ID_CHORUS_FLOWER:
        plant_drop(b, w, x, y, z, s, 1.0f, 0);   /* super.harvestBlock: drops nothing (getItemDropped AIR) */
        spawn_item(w, x, y, z, ID_CHORUS_FLOWER, 1, 0);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ BlockBush */
/* BlockBush.canSustainBush and its overrides */
static int sustains(const Block *b, BState soil) {
    int id = BS_ID(soil);
    switch (b->id) {
    case ID_DEADBUSH: return id == ID_SAND || id == ID_HARDENED_CLAY_ || id == ID_STAINED_HARDENED_CLAY_ || id == ID_DIRT;
    case ID_BROWN_MUSHROOM: case ID_RED_MUSHROOM: { const Block *sb = bs_block(soil); return sb->cls->is_full_block(sb, soil); }
    case ID_WHEAT: case ID_CARROTS: case ID_POTATOES: case ID_BEETROOTS:
    case ID_PUMPKIN_STEM: case ID_MELON_STEM: return id == ID_FARMLAND;
    case ID_WATERLILY: return id == ID_WATER || blk_material(soil) == &MAT_ICE;
    case ID_NETHER_WART: return id == ID_SOUL_SAND;
    default: return block_can_sustain_plant_default(soil);
    }
}

/* World.getLight(pos) = Chunk.getLightSubtracted(pos, 0): the brighter of the stored sky and block light, without the
 * night-time skylightSubtracted (world_get_light subtracts it) */
static int light_unsubtracted(World *w, int x, int y, int z) {
    if (y < 0) return 0;
    if (y >= 256) y = 255;
    int sky = w->has_sky_light ? world_get_light_for(w, LIGHT_SKY, x, y, z) : 0;
    int blk = world_get_light_for(w, LIGHT_BLOCK, x, y, z);
    return blk > sky ? blk : sky;
}

/* BlockBush.canBlockStay and its overrides */
static int can_stay(const Block *b, World *w, int x, int y, int z, BState s) {
    switch (b->id) {
    case ID_BROWN_MUSHROOM: case ID_RED_MUSHROOM: {
        if (y < 0 || y >= 256) return 0;
        BState below = st_at(w, x, y - 1, z);
        if (BS_ID(below) == ID_MYCELIUM) return 1;
        if (BS_ID(below) == ID_DIRT && named_get(below, "variant") == 2) return 1;  /* podzol */
        return light_unsubtracted(w, x, y, z) < 13 && sustains(b, below);
    }
    case ID_WHEAT: case ID_CARROTS: case ID_POTATOES: case ID_BEETROOTS:
        return (light_unsubtracted(w, x, y, z) >= 8 || world_can_see_sky(w, x, y, z)) && sustains(b, st_at(w, x, y - 1, z));
    case ID_WATERLILY: {
        if (y < 0 || y >= 256) return 0;
        BState below = st_at(w, x, y - 1, z);
        const Material *m = blk_material(below);
        return (m == &MAT_WATER && named_get(below, "level") == 0) || m == &MAT_ICE;
    }
    case ID_DOUBLE_PLANT:
        if (bs_get(s, &PROP_HALF_DOOR) == HALF_UPPER) return id_at(w, x, y - 1, z) == b->id;
        return id_at(w, x, y + 1, z) == b->id && sustains(b, st_at(w, x, y - 1, z));
    default:
        return sustains(b, st_at(w, x, y - 1, z));
    }
}

static void check_and_drop(const Block *b, World *w, int x, int y, int z, BState s) {
    if (can_stay(b, w, x, y, z, s)) return;
    if (b->id == ID_DOUBLE_PLANT) {  /* BlockDoublePlant.checkAndDropBlock */
        int upper = bs_get(s, &PROP_HALF_DOOR) == HALF_UPPER;
        int uy = upper ? y : y + 1, ly = upper ? y - 1 : y;
        int upper_is = upper || id_at(w, x, uy, z) == b->id;
        int lower_is = !upper || id_at(w, x, ly, z) == b->id;
        if (upper_is) world_set_state(w, x, uy, z, BS_AIR, 2);
        if (lower_is) {
            world_set_state(w, x, ly, z, BS_AIR, 3);
            if (!upper) plant_drop(b, w, x, ly, z, s, 1.0f, 0);
        }
        return;
    }
    plant_drop(b, w, x, y, z, s, 1.0f, 0);
    world_set_state(w, x, y, z, BS_AIR, 3);
}

static int bush_can_place_at(const Block *b, World *w, int x, int y, int z) {
    return base_can_place(w, x, y, z) && sustains(b, st_at(w, x, y - 1, z));
}
static void bush_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    check_and_drop(b, w, x, y, z, s);
}
static void bush_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    check_and_drop(b, w, x, y, z, s);
}

/* ------------------------------------------------------------------ BlockSapling */
static AABB sapling_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    return aabb((double)0.1f, 0.0, (double)0.1f, (double)0.9f, (double)0.8f, (double)0.9f);
}
static BState sapling_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &P_SAPLING_TYPE, (meta & 7) < 6 ? meta & 7 : 0), &P_STAGE, (meta & 8) >> 3);
}
static int sapling_to_meta(const Block *b, BState s) { return bs_get(s, &P_SAPLING_TYPE) | bs_get(s, &P_STAGE) << 3; }
static int sapling_damage(const Block *b, BState s) { return bs_get(s, &P_SAPLING_TYPE); }

static int sapling_type_at(const Block *b, World *w, int x, int y, int z, int type) {
    BState s = st_at(w, x, y, z);
    return BS_ID(s) == b->id && bs_get(s, &P_SAPLING_TYPE) == type;
}
/* the isTwoByTwoOfType search loop; writes the offsets on success, (0,0) otherwise */
static int sapling_find_2x2(const Block *b, World *w, int x, int y, int z, int type, int *ox, int *oz) {
    for (int n = 0; n >= -1; n--)
        for (int m = 0; m >= -1; m--)
            if (sapling_type_at(b, w, x + n, y, z + m, type) && sapling_type_at(b, w, x + n + 1, y, z + m, type) &&
                sapling_type_at(b, w, x + n, y, z + m + 1, type) && sapling_type_at(b, w, x + n + 1, y, z + m + 1, type)) {
                *ox = n; *oz = m;
                return 1;
            }
    *ox = *oz = 0;
    return 0;
}

static void sapling_generate_tree(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (!gen_sapling_grow_tree_event(w, r, x, y, z)) return;   /* Forge's SaplingGrowTreeEvent, DENY */
    int kind = jr_next_int_n(r, 10) == 0 ? TREEGEN_BIG_OAK : TREEGEN_OAK;
    int variant = 0, notify = 1, p1 = 0, p2 = 0, ox = 0, oz = 0, big = 0;
    switch (bs_get(s, &P_SAPLING_TYPE)) {
    case 1:
        if ((big = sapling_find_2x2(b, w, x, y, z, 1, &ox, &oz))) { kind = TREEGEN_MEGA_PINE; notify = 0; p1 = jr_next_bool(r); }
        else kind = TREEGEN_SPRUCE;
        break;
    case 2: kind = TREEGEN_BIRCH; break;
    case 3:
        variant = 3;
        if ((big = sapling_find_2x2(b, w, x, y, z, 3, &ox, &oz))) { kind = TREEGEN_MEGA_JUNGLE; p1 = 10; p2 = 20; }
        else { kind = TREEGEN_OAK; p1 = 4 + jr_next_int_n(r, 7); }
        break;
    case 4: kind = TREEGEN_SAVANNA; break;
    case 5:
        if (!(big = sapling_find_2x2(b, w, x, y, z, 5, &ox, &oz))) return;
        kind = TREEGEN_CANOPY;
        break;
    }
    if (big) {
        world_set_state(w, x + ox, y, z + oz, BS_AIR, 4);
        world_set_state(w, x + ox + 1, y, z + oz, BS_AIR, 4);
        world_set_state(w, x + ox, y, z + oz + 1, BS_AIR, 4);
        world_set_state(w, x + ox + 1, y, z + oz + 1, BS_AIR, 4);
    } else {
        world_set_state(w, x, y, z, BS_AIR, 4);
    }
    if (!treegen_generate(w, r, x + ox, y, z + oz, kind, variant, notify, p1, p2)) {
        if (big) {
            world_set_state(w, x + ox, y, z + oz, s, 4);
            world_set_state(w, x + ox + 1, y, z + oz, s, 4);
            world_set_state(w, x + ox, y, z + oz + 1, s, 4);
            world_set_state(w, x + ox + 1, y, z + oz + 1, s, 4);
        } else {
            world_set_state(w, x, y, z, s, 4);
        }
    }
}

static void sapling_grow(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (bs_get(s, &P_STAGE) == 0) world_set_state(w, x, y, z, bs_cycle(s, &P_STAGE), 4);
    else sapling_generate_tree(b, w, x, y, z, s, r);
}

static void sapling_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (w->is_remote) return;
    check_and_drop(b, w, x, y, z, s);
    if (world_get_light(w, x, y + 1, z, 1) >= 9 && jr_next_int_n(r, 7) == 0) sapling_grow(b, w, x, y, z, s, r);
}

static int sapling_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    static const Property *const ignore[] = {&P_SAPLING_TYPE, NULL};
    snprintf(file, (size_t)flen, "%s_sapling", bs_value_name(s, &P_SAPLING_TYPE));
    block_property_string(s, ignore, variant, vlen);
    return 1;
}

static const BlockClass SAPLING = {
    .java_name = "BlockSapling",
    .state_from_meta = sapling_from_meta, .meta_from_state = sapling_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = sapling_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .model_location = sapling_model,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = sapling_update_tick, .random_tick = sapling_update_tick,
    .damage_dropped = sapling_damage,
};

/* ------------------------------------------------------------------ BlockWeb */
static void web_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) { entity_set_in_web(e); }
static int web_item(const Block *b, BState s, JRandom *r, int fortune) { return IT_STRING; }

static const BlockClass WEB = {
    .java_name = "BlockWeb",
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .collision_box = no_collision, .face_shape = shape_undefined,
    .on_entity_collision = web_collision, .item_dropped = web_item,
};

/* ------------------------------------------------------------------ BlockTallGrass */
static BState tallgrass_from_meta(const Block *b, int meta) {
    return bs_with(b->default_state, &P_GRASS_TYPE, meta < 0 || meta >= 3 ? 0 : meta);
}
static int tallgrass_to_meta(const Block *b, BState s) { return bs_get(s, &P_GRASS_TYPE); }
static int tallgrass_item(const Block *b, BState s, JRandom *r, int fortune) {
    return jr_next_int_n(r, 8) == 0 ? IT_WHEAT_SEEDS : -1;
}
static int tallgrass_quantity(const Block *b, BState s, int fortune, JRandom *r) { return 1 + jr_next_int_n(r, fortune * 2 + 1); }
static int tallgrass_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = bs_get(s, &P_GRASS_TYPE);
    return b->id;
}
static int tallgrass_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", bs_value_name(s, &P_GRASS_TYPE));
    snprintf(variant, (size_t)vlen, "normal");
    return 1;
}

static const BlockClass TALLGRASS = {
    .java_name = "BlockTallGrass",
    .state_from_meta = tallgrass_from_meta, .meta_from_state = tallgrass_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = sapling_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .is_replaceable = always_replaceable, .model_location = tallgrass_model,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = bush_update_tick, .random_tick = bush_update_tick,
    .item_dropped = tallgrass_item, .quantity_dropped = tallgrass_quantity, .pick_item = tallgrass_pick,
};

/* ------------------------------------------------------------------ BlockDeadBush */
static int deadbush_item(const Block *b, BState s, JRandom *r, int fortune) { return IT_STICK; }
static int deadbush_quantity(const Block *b, BState s, int fortune, JRandom *r) { return jr_next_int_n(r, 3); }
static int deadbush_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "dead_bush");
    snprintf(variant, (size_t)vlen, "normal");
    return 1;
}

static const BlockClass DEADBUSH = {
    .java_name = "BlockDeadBush",
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = sapling_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .is_replaceable = always_replaceable, .model_location = deadbush_model,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = bush_update_tick, .random_tick = bush_update_tick,
    .item_dropped = deadbush_item, .quantity_dropped = deadbush_quantity,
};

/* ------------------------------------------------------------------ BlockFlower (yellow / red) */
static const Property *flower_prop(const Block *b) { return b->id == ID_YELLOW_FLOWER ? &P_YELLOW_TYPE : &P_RED_TYPE; }
static AABB flower_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    Vec3d o = b->cls->get_offset(b, s, w, x, y, z);
    return aabb_offset(aabb((double)0.3f, 0.0, (double)0.3f, (double)0.7f, (double)0.6f, (double)0.7f), o.x, o.y, o.z);
}
static BState flower_from_meta(const Block *b, int meta) {
    const Property *p = flower_prop(b);
    return bs_with(b->default_state, p, meta < 0 || meta >= p->count ? 0 : meta);
}
static int flower_to_meta(const Block *b, BState s) { return bs_get(s, flower_prop(b)); }
static int flower_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", bs_value_name(s, flower_prop(b)));
    snprintf(variant, (size_t)vlen, "normal");
    return 1;
}

static const BlockClass YELLOW_FLOWER = {
    .java_name = "BlockYellowFlower",
    .state_from_meta = flower_from_meta, .meta_from_state = flower_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = flower_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .model_location = flower_model,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = bush_update_tick, .random_tick = bush_update_tick,
    .damage_dropped = flower_to_meta,
};
static const BlockClass RED_FLOWER = {
    .java_name = "BlockRedFlower",
    .state_from_meta = flower_from_meta, .meta_from_state = flower_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = flower_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .model_location = flower_model,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = bush_update_tick, .random_tick = bush_update_tick,
    .damage_dropped = flower_to_meta,
};

/* ------------------------------------------------------------------ BlockMushroom */
static AABB mushroom_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    return aabb((double)0.3f, 0.0, (double)0.3f, (double)0.7f, (double)0.4f, (double)0.7f);
}
static void mushroom_rand_offset(JRandom *r, int *dx, int *dy, int *dz) {
    *dx = jr_next_int_n(r, 3) - 1;
    *dy = rand_diff(r, 2);
    *dz = jr_next_int_n(r, 3) - 1;
}
static void mushroom_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (jr_next_int_n(r, 25) != 0) return;
    int n = 5;
    for (int i = -4; i <= 4; i++)
        for (int j = -1; j <= 1; j++)
            for (int k = -4; k <= 4; k++)
                if (id_at(w, x + i, y + j, z + k) == b->id && --n <= 0) return;
    int px = x, py = y, pz = z, dx, dy, dz;
    mushroom_rand_offset(r, &dx, &dy, &dz);
    int qx = px + dx, qy = py + dy, qz = pz + dz;
    for (int k = 0; k < 4; k++) {
        if (world_is_air(w, qx, qy, qz) && can_stay(b, w, qx, qy, qz, b->default_state)) { px = qx; py = qy; pz = qz; }
        mushroom_rand_offset(r, &dx, &dy, &dz);
        qx = px + dx; qy = py + dy; qz = pz + dz;
    }
    if (world_is_air(w, qx, qy, qz) && can_stay(b, w, qx, qy, qz, b->default_state))
        world_set_state(w, qx, qy, qz, b->default_state, 2);
}
static int mushroom_can_place_at(const Block *b, World *w, int x, int y, int z) {
    return bush_can_place_at(b, w, x, y, z) && can_stay(b, w, x, y, z, b->default_state);
}
/* BlockMushroom.generateBigMushroom */
static int mushroom_generate_big(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    world_set_air(w, x, y, z);
    if (treegen_generate(w, r, x, y, z, TREEGEN_HUGE_MUSHROOM, b->id == ID_BROWN_MUSHROOM ? 0 : 1, 1, 0, 0)) return 1;
    world_set_state(w, x, y, z, s, 3);
    return 0;
}

static const BlockClass MUSHROOM = {
    .java_name = "BlockMushroom",
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = mushroom_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .can_place_at = mushroom_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = mushroom_update_tick, .random_tick = mushroom_update_tick,
};

/* ------------------------------------------------------------------ BlockCrops / Carrot / Potato / Beetroot */
static const AABB CROPS_AABB[8] = {
    {0, 0, 0, 1, 0.125, 1}, {0, 0, 0, 1, 0.25, 1}, {0, 0, 0, 1, 0.375, 1}, {0, 0, 0, 1, 0.5, 1},
    {0, 0, 0, 1, 0.625, 1}, {0, 0, 0, 1, 0.75, 1}, {0, 0, 0, 1, 0.875, 1}, {0, 0, 0, 1, 1.0, 1}};
static const AABB CARROT_AABB[8] = {
    {0, 0, 0, 1, 0.125, 1}, {0, 0, 0, 1, 0.1875, 1}, {0, 0, 0, 1, 0.25, 1}, {0, 0, 0, 1, 0.3125, 1},
    {0, 0, 0, 1, 0.375, 1}, {0, 0, 0, 1, 0.4375, 1}, {0, 0, 0, 1, 0.5, 1}, {0, 0, 0, 1, 0.5625, 1}};
static const AABB BEETROOT_AABB[4] = {{0, 0, 0, 1, 0.125, 1}, {0, 0, 0, 1, 0.25, 1}, {0, 0, 0, 1, 0.375, 1}, {0, 0, 0, 1, 0.5, 1}};

static AABB crops_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    int age = crop_age(b, s);
    switch (b->id) {
    case ID_CARROTS: case ID_POTATOES: return CARROT_AABB[age];
    case ID_BEETROOTS: return BEETROOT_AABB[age];
    default: return CROPS_AABB[age];
    }
}

/* BlockCrops.getGrowthChance */
static float growth_chance(const Block *b, World *w, int x, int y, int z) {
    float f = 1.0f;
    for (int i = -1; i <= 1; i++)
        for (int j = -1; j <= 1; j++) {
            float f2 = 0.0f;
            BState t = st_at(w, x + i, y - 1, z + j);
            if (BS_ID(t) == ID_FARMLAND) {
                f2 = 1.0f;
                if (bs_get(t, &PROP_MOISTURE) > 0) f2 = 3.0f;
            }
            if (i != 0 || j != 0) f2 /= 4.0f;
            f += f2;
        }
    int id = b->id;
    int we = id_at(w, x - 1, y, z) == id || id_at(w, x + 1, y, z) == id;
    int ns = id_at(w, x, y, z - 1) == id || id_at(w, x, y, z + 1) == id;
    if (we && ns) f /= 2.0f;
    else if (id_at(w, x - 1, y, z - 1) == id || id_at(w, x + 1, y, z - 1) == id || id_at(w, x + 1, y, z + 1) == id ||
             id_at(w, x - 1, y, z + 1) == id)
        f /= 2.0f;
    return f;
}

static void crops_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    check_and_drop(b, w, x, y, z, s);
    int age;
    if (world_get_light(w, x, y + 1, z, 1) >= 9 && (age = crop_age(b, s)) < crop_max_age(b)) {
        float f = growth_chance(b, w, x, y, z);
        /* Forge: ForgeHooks.onCropsGrowPre(world, pos, state, <the draw>) - CropGrowEvent.Pre's ALLOW / DENY over
         * the draw, which is made either way - then CropGrowEvent.Post */
        int grow = jr_next_int_n(r, (int)(25.0f / f) + 1) == 0;
        int res = mods_event_crop_grow_pre(w, x, y, z, s);
        if (res > 0 || (res == 0 && grow)) {
            world_set_state(w, x, y, z, bs_with(b->default_state, crop_prop(b), age + 1), 2);
            mods_event_crop_grow_post(w, x, y, z, s, world_get_state(w, x, y, z));
        }
    }
}
static void beetroot_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (jr_next_int_n(r, 3) == 0) check_and_drop(b, w, x, y, z, s);
    else crops_tick(b, w, x, y, z, s, r);
}
static BState crops_from_meta(const Block *b, int meta) { return bs_with(b->default_state, crop_prop(b), meta); }
static int crops_to_meta(const Block *b, BState s) { return crop_age(b, s); }
static int crops_item(const Block *b, BState s, JRandom *r, int fortune) {
    return crop_age(b, s) >= crop_max_age(b) ? crop_crop(b) : crop_seed(b);
}
static int crops_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = 0;
    return crop_seed(b);
}

#define CROPS_CLASS(NAME, JNAME, TICK) \
    static const BlockClass NAME = { \
        .java_name = JNAME, \
        .state_from_meta = crops_from_meta, .meta_from_state = crops_to_meta, \
        .is_opaque_cube = f_false, .is_full_cube = f_false, \
        .bounding_box = crops_bb, .collision_box = no_collision, .face_shape = shape_undefined, \
        .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed, \
        .update_tick = TICK, .random_tick = TICK, \
        .item_dropped = crops_item, .pick_item = crops_pick, \
    }
CROPS_CLASS(CROPS, "BlockCrops", crops_tick);
CROPS_CLASS(CARROT, "BlockCarrot", crops_tick);
CROPS_CLASS(POTATO, "BlockPotato", crops_tick);
CROPS_CLASS(BEETROOT, "BlockBeetroot", beetroot_tick);

/* ------------------------------------------------------------------ BlockFarmland */
static AABB farmland_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0, 0, 0, 1, 0.9375, 1); }

/* World.isRainingAt (entity.c: precipitation height, biome snow / canRain and temperature by height) */
int world_is_raining_at(World *w, int x, int y, int z);
static int is_raining_at(World *w, int x, int y, int z) { return world_is_raining_at(w, x, y, z); }

/* BlockFarmland.turnToDirt (also used by BlockGrassPath.updateBlockState in blocks_shapes.c): the block becomes
 * dirt and every entity inside the top 1/16 slice is pushed up out of it. */
int entity_is_spectator(const Entity *e);   /* entity.c */
static int not_spectating(Entity *e, void *ctx) { (void)ctx; return !entity_is_spectator(e); }
void block_farmland_turn_to_dirt(World *w, int x, int y, int z) {
    world_set_state(w, x, y, z, block_by_id(ID_DIRT)->default_state, SET_DEFAULT);
    AABB box = aabb(x, y + 0.9375, z, x + 1.0, y + 1.0, z + 1.0);
    int cap = world_entity_count(w) + 1;                  /* every entity in the slice, not a fixed number */
    Entity **list = xmalloc(sizeof *list * (size_t)cap);
    int n = world_entities_in_aabb(w, NULL, box, not_spectating, NULL, list, cap);   /* EntitySelectors.NOT_SPECTATING */
    for (int i = 0; i < n; i++) {
        double h = box.maxY - box.minY;
        double d = box.maxY - list[i]->bb.minY;
        if (d > h) d = h;
        entity_set_position(list[i], list[i]->posX, list[i]->posY + d + 0.001, list[i]->posZ);
    }
    free(list);
}
static void farmland_turn_to_dirt(World *w, int x, int y, int z) { block_farmland_turn_to_dirt(w, x, y, z); }
static int farmland_has_crops(World *w, int x, int y, int z) {
    int id = id_at(w, x, y + 1, z);
    return is_crop(id) || id == ID_PUMPKIN_STEM || id == ID_MELON_STEM;
}
static int farmland_has_water(World *w, int x, int y, int z) {
    for (int i = -4; i <= 4; i++)
        for (int j = 0; j <= 1; j++)
            for (int k = -4; k <= 4; k++)
                if (mat_at(w, x + i, y + j, z + k) == &MAT_WATER) return 1;
    return 0;
}
static void farmland_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    int m = bs_get(s, &PROP_MOISTURE);
    if (farmland_has_water(w, x, y, z) || is_raining_at(w, x, y + 1, z)) {
        if (m < 7) world_set_state(w, x, y, z, bs_with(s, &PROP_MOISTURE, 7), 2);
    } else if (m > 0) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_MOISTURE, m - 1), 2);
    } else if (!farmland_has_crops(w, x, y, z)) {
        farmland_turn_to_dirt(w, x, y, z);
    }
}
int gamerule_bool(World *w, const char *name, int def);   /* entity.c */
static void farmland_fallen_upon(const Block *b, World *w, int x, int y, int z, Entity *e, float dist) {
    /* EntityLivingBase that is a player, or any living mob while the mobGriefing rule is on */
    if (!w->is_remote && jr_next_float(&w->rand) < dist - 0.5f &&
        (e->kind == ENT_PLAYER || (e->kind == ENT_OTHER && gamerule_bool(w, "mobGriefing", 1))) &&
        e->width * e->width * e->height > 0.512f &&
        mods_event_farmland_trample(w, x, y, z, e, dist))   /* Forge's FarmlandTrampleEvent, once it would trample */
        farmland_turn_to_dirt(w, x, y, z);
    entity_fall(e, dist, 1.0f);
}
static void farmland_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (mat_at(w, x, y + 1, z)->solid) farmland_turn_to_dirt(w, x, y, z);
}
static void farmland_added(const Block *b, World *w, int x, int y, int z, BState s) {
    if (mat_at(w, x, y + 1, z)->solid) farmland_turn_to_dirt(w, x, y, z);
}
static int farmland_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (side == FACE_UP) return 1;
    if (side == FACE_DOWN) return block_default_should_side_render(b, s, w, x, y, z, side);
    BState t = st_at(w, x + FACE_DX[side], y, z + FACE_DZ[side]);
    return !blk_opaque(t) && BS_ID(t) != ID_FARMLAND && BS_ID(t) != ID_GRASS_PATH;
}
static int farmland_item(const Block *b, BState s, JRandom *r, int fortune) {
    const Block *dirt = block_by_id(ID_DIRT);
    return dirt->cls->item_dropped(dirt, dirt->default_state, r, fortune);
}
static BState farmland_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_MOISTURE, meta & 7); }
static int farmland_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_MOISTURE); }
static FaceShape farmland_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing f) {
    return f == FACE_DOWN ? SHAPE_SOLID : SHAPE_UNDEFINED;
}

static const BlockClass FARMLAND = {
    .java_name = "BlockFarmland",
    .state_from_meta = farmland_from_meta, .meta_from_state = farmland_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = farmland_bb, .should_side_render = farmland_side, .face_shape = farmland_shape,
    .on_block_added = farmland_added, .neighbor_changed = farmland_neighbor_changed,
    .update_tick = farmland_update_tick, .random_tick = farmland_update_tick,
    .on_fallen_upon = farmland_fallen_upon, .item_dropped = farmland_item,
};

/* ------------------------------------------------------------------ BlockCactus */
static int cactus_can_stay(World *w, int x, int y, int z) {
    for (int i = 0; i < 4; i++) {
        const Material *m = mat_at(w, x + FACE_DX[PLANE_H[i]], y, z + FACE_DZ[PLANE_H[i]]);
        if (m->solid || m == &MAT_LAVA) return 0;
    }
    int below = id_at(w, x, y - 1, z);
    return below == ID_CACTUS || (below == ID_SAND && !mat_at(w, x, y + 1, z)->liquid);
}
static void cactus_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!cactus_can_stay(w, x, y, z)) world_destroy_block(w, x, y, z, 1);
}
static void cactus_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (!world_is_air(w, x, y + 1, z)) return;
    int n = 1;
    while (id_at(w, x, y - n, z) == b->id && n < 256) n++;
    if (n >= 3) return;
    int age = bs_get(s, &PROP_AGE15);
    if (age == 15) {
        world_set_state(w, x, y + 1, z, b->default_state, SET_DEFAULT);
        BState s2 = bs_with(s, &PROP_AGE15, 0);
        world_set_state(w, x, y, z, s2, 4);
        cactus_neighbor_changed(b, s2, w, x, y + 1, z, b, x, y, z);
    } else {
        world_set_state(w, x, y, z, bs_with(s, &PROP_AGE15, age + 1), 4);
    }
}
static int cactus_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    *out = aabb(0.0625, 0.0, 0.0625, 0.9375, 0.9375, 0.9375);
    return 1;
}
static int cactus_can_place_at(const Block *b, World *w, int x, int y, int z) {
    return base_can_place(w, x, y, z) && cactus_can_stay(w, x, y, z);
}
static void cactus_collide(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) { entity_attack(e, DMG_CACTUS, 1.0f); }
static BState age15_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_AGE15, meta); }
static int age15_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_AGE15); }
static int ignore_age_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    static const Property *const ignore[] = {&PROP_AGE15, NULL};
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, ignore, variant, vlen);
    return 1;
}

/* BlockCactus.getSelectedBoundingBox: CACTUS_AABB (the ray trace keeps the full getBoundingBox) */
static AABB cactus_selected_box(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, s, w, x, y, z);
    return aabb(0.0625, 0.0, 0.0625, 0.9375, 1.0, 0.9375);
}
static const BlockClass CACTUS = {
    .java_name = "BlockCactus",
    .state_from_meta = age15_from_meta, .meta_from_state = age15_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .collision_box = cactus_collision, .face_shape = shape_undefined, .model_location = ignore_age_model,
    .can_place_at = cactus_can_place_at, .neighbor_changed = cactus_neighbor_changed,
    .update_tick = cactus_update_tick, .random_tick = cactus_update_tick,
    .on_entity_collision = cactus_collide, .selected_box = cactus_selected_box,
};

/* ------------------------------------------------------------------ BlockReed */
static AABB reed_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0.125, 0, 0.125, 0.875, 1, 0.875); }
static int reed_can_place_at(const Block *b, World *w, int x, int y, int z) {
    int below = id_at(w, x, y - 1, z);
    if (below == b->id) return 1;
    if (below != ID_GRASS && below != ID_DIRT && below != ID_SAND) return 0;
    for (int i = 0; i < 4; i++) {
        BState t = st_at(w, x + FACE_DX[PLANE_H[i]], y - 1, z + FACE_DZ[PLANE_H[i]]);
        if (blk_material(t) == &MAT_WATER || BS_ID(t) == ID_FROSTED_ICE) return 1;
    }
    return 0;
}
static int reed_check_for_drop(const Block *b, World *w, int x, int y, int z, BState s) {
    if (reed_can_place_at(b, w, x, y, z)) return 1;
    plant_drop(b, w, x, y, z, s, 1.0f, 0);
    world_set_air(w, x, y, z);
    return 0;
}
static void reed_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (id_at(w, x, y - 1, z) != ID_REEDS && !reed_check_for_drop(b, w, x, y, z, s)) return;
    if (!world_is_air(w, x, y + 1, z)) return;
    int n = 1;
    while (id_at(w, x, y - n, z) == b->id && n < 256) n++;
    if (n >= 3) return;
    int age = bs_get(s, &PROP_AGE15);
    if (age == 15) {
        world_set_state(w, x, y + 1, z, b->default_state, SET_DEFAULT);
        world_set_state(w, x, y, z, bs_with(s, &PROP_AGE15, 0), 4);
    } else {
        world_set_state(w, x, y, z, bs_with(s, &PROP_AGE15, age + 1), 4);
    }
}
static void reed_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    reed_check_for_drop(b, w, x, y, z, s);
}
static int reed_item(const Block *b, BState s, JRandom *r, int fortune) { return IT_REEDS; }
static int reed_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return IT_REEDS; }

static const BlockClass REED = {
    .java_name = "BlockReed",
    .state_from_meta = age15_from_meta, .meta_from_state = age15_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = reed_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .model_location = ignore_age_model,
    .can_place_at = reed_can_place_at, .neighbor_changed = reed_neighbor_changed,
    .update_tick = reed_update_tick, .random_tick = reed_update_tick,
    .item_dropped = reed_item, .pick_item = reed_pick,
};

/* ------------------------------------------------------------------ BlockHugeMushroom */
static const int HM_BY_META[16] = {10, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 10, 11, 12};
static const int HM_TO_META[13] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0, 14, 15};
static BState huge_mushroom_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &P_HUGE_MUSHROOM, HM_BY_META[meta & 15]); }
static int huge_mushroom_to_meta(const Block *b, BState s) { return HM_TO_META[bs_get(s, &P_HUGE_MUSHROOM)]; }
static int huge_mushroom_quantity(const Block *b, BState s, int fortune, JRandom *r) {
    int n = jr_next_int_n(r, 10) - 7;
    return n > 0 ? n : 0;
}
static int huge_mushroom_item(const Block *b, BState s, JRandom *r, int fortune) { return b->data_int; }
static int huge_mushroom_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return b->data_int; }
static BState huge_mushroom_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                                      int meta, Entity *placer) {
    return b->default_state;
}

static const BlockClass HUGE_MUSHROOM = {
    .java_name = "BlockHugeMushroom",
    .state_from_meta = huge_mushroom_from_meta, .meta_from_state = huge_mushroom_to_meta,
    .state_for_placement = huge_mushroom_placement,
    .item_dropped = huge_mushroom_item, .quantity_dropped = huge_mushroom_quantity, .pick_item = huge_mushroom_pick,
};

/* ------------------------------------------------------------------ BlockStem */
static const AABB STEM_AABB[8] = {
    {0.375, 0, 0.375, 0.625, 0.125, 0.625}, {0.375, 0, 0.375, 0.625, 0.25, 0.625}, {0.375, 0, 0.375, 0.625, 0.375, 0.625},
    {0.375, 0, 0.375, 0.625, 0.5, 0.625}, {0.375, 0, 0.375, 0.625, 0.625, 0.625}, {0.375, 0, 0.375, 0.625, 0.75, 0.625},
    {0.375, 0, 0.375, 0.625, 0.875, 0.625}, {0.375, 0, 0.375, 0.625, 1.0, 0.625}};
static int stem_face_index(Facing f) { return f == FACE_UP ? 0 : (int)f - 1; }
static AABB stem_bb(const Block *b, BState s, World *w, int x, int y, int z) { return STEM_AABB[bs_get(s, &PROP_AGE7)]; }
static BState stem_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    int age = bs_get(s, &PROP_AGE7);
    s = bs_with(s, &P_STEM_FACING, 0);
    for (int i = 0; i < 4; i++) {
        Facing f = PLANE_H[i];
        if (id_at(w, x + FACE_DX[f], y, z + FACE_DZ[f]) != b->data_int || age != 7) continue;
        s = bs_with(s, &P_STEM_FACING, stem_face_index(f));
        break;
    }
    return s;
}
static void stem_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    check_and_drop(b, w, x, y, z, s);
    if (world_get_light(w, x, y + 1, z, 1) < 9) return;
    float f = growth_chance(b, w, x, y, z);
    /* Forge's BlockStem.updateTick: CropGrowEvent.Pre over the draw, CropGrowEvent.Post after whatever grew */
    int grow = jr_next_int_n(r, (int)(25.0f / f) + 1) == 0;
    int res = mods_event_crop_grow_pre(w, x, y, z, s);
    if (!(res > 0 || (res == 0 && grow))) return;
    int age = bs_get(s, &PROP_AGE7);
    if (age < 7) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_AGE7, age + 1), 2);
        mods_event_crop_grow_post(w, x, y, z, s, world_get_state(w, x, y, z));
        return;
    }
    int has_fruit = 0;
    for (int i = 0; i < 4; i++)
        if (id_at(w, x + FACE_DX[PLANE_H[i]], y, z + FACE_DZ[PLANE_H[i]]) == b->data_int) has_fruit = 1;
    if (!has_fruit) {
        Facing d = PLANE_H[jr_next_int_n(r, 4)];
        int px = x + FACE_DX[d], pz = z + FACE_DZ[d];
        int below = id_at(w, px, y - 1, pz);
        if (bs_block(st_at(w, px, y, pz))->material == &MAT_AIR && (below == ID_FARMLAND || below == ID_DIRT || below == ID_GRASS))
            world_set_state(w, px, y, pz, block_by_id(b->data_int)->default_state, SET_DEFAULT);
    }
    mods_event_crop_grow_post(w, x, y, z, s, world_get_state(w, x, y, z));
}
static BState stem_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_AGE7, meta); }
static int stem_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_AGE7); }
static int stem_item(const Block *b, BState s, JRandom *r, int fortune) { return -1; }
static int stem_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = 0;
    return b->id == ID_PUMPKIN_STEM ? IT_PUMPKIN_SEEDS : IT_MELON_SEEDS;
}
static int stem_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    static const Property *const ignore_age[] = {&PROP_AGE7, NULL};
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, bs_get(s, &P_STEM_FACING) != 0 ? ignore_age : NULL, variant, vlen);
    return 1;
}

static const BlockClass STEM = {
    .java_name = "BlockStem",
    .state_from_meta = stem_from_meta, .meta_from_state = stem_to_meta, .actual_state = stem_actual,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = stem_bb, .collision_box = no_collision, .face_shape = shape_undefined, .model_location = stem_model,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = stem_update_tick, .random_tick = stem_update_tick,
    .item_dropped = stem_item, .pick_item = stem_pick,
};

/* ------------------------------------------------------------------ BlockVine */
static const Property *vine_prop(Facing f) {
    switch (f) {
    case FACE_NORTH: return &PROP_NORTH;
    case FACE_SOUTH: return &PROP_SOUTH;
    case FACE_WEST: return &PROP_WEST;
    case FACE_EAST: return &PROP_EAST;
    default: return &PROP_UP;
    }
}
static int vine_any_side(BState s) {
    return bs_get(s, &PROP_NORTH) || bs_get(s, &PROP_EAST) || bs_get(s, &PROP_SOUTH) || bs_get(s, &PROP_WEST);
}
static BState vine_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    BState up = st_at(w, x, y + 1, z);
    const Block *ub = bs_block(up);
    return bs_with(s, &PROP_UP, ub->cls->face_shape(ub, up, w, x, y + 1, z, FACE_DOWN) == SHAPE_SOLID);
}
static AABB vine_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    s = b->cls->actual_state(b, s, w, x, y, z);
    int n = 0;
    AABB bb = aabb(0, 0, 0, 1, 1, 1);
    if (bs_get(s, &PROP_UP)) { bb = aabb(0, 0.9375, 0, 1, 1, 1); n++; }
    if (bs_get(s, &PROP_NORTH)) { bb = aabb(0, 0, 0, 1, 1, 0.0625); n++; }
    if (bs_get(s, &PROP_EAST)) { bb = aabb(0.9375, 0, 0, 1, 1, 1); n++; }
    if (bs_get(s, &PROP_SOUTH)) { bb = aabb(0, 0, 0.9375, 1, 1, 1); n++; }
    if (bs_get(s, &PROP_WEST)) { bb = aabb(0, 0, 0, 0.0625, 1, 1); n++; }
    return n == 1 ? bb : aabb(0, 0, 0, 1, 1, 1);
}
/* BlockVine.isExceptBlockForAttaching */
static int vine_except(int id) {
    return (id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX) || id == ID_BEACON || id == ID_CAULDRON || id == ID_GLASS ||
           id == ID_STAINED_GLASS || id == ID_PISTON || id == ID_STICKY_PISTON || id == ID_PISTON_HEAD || id == ID_TRAPDOOR;
}
static int vine_acceptable(World *w, int x, int y, int z, Facing f) {
    BState s = st_at(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->face_shape(b, s, w, x, y, z, f) == SHAPE_SOLID && !vine_except(b->id);
}
static int vine_can_attach(World *w, int x, int y, int z, Facing f) {
    int above = id_at(w, x, y + 1, z);
    Facing o = FACE_OPPOSITE[f];
    return vine_acceptable(w, x + FACE_DX[o], y + FACE_DY[o], z + FACE_DZ[o], f) &&
           (above == ID_AIR || above == ID_VINE || vine_acceptable(w, x, y + 1, z, FACE_UP));
}
static int vine_can_place_on_side(const Block *b, World *w, int x, int y, int z, Facing side) {
    return side != FACE_DOWN && side != FACE_UP && vine_can_attach(w, x, y, z, side);
}
static int vine_recheck(const Block *b, World *w, int x, int y, int z, BState s) {
    BState orig = s;
    for (int i = 0; i < 4; i++) {
        Facing f = PLANE_H[i];
        const Property *p = vine_prop(f);
        if (!bs_get(s, p) || vine_can_attach(w, x, y, z, FACE_OPPOSITE[f])) continue;
        BState up = st_at(w, x, y + 1, z);
        if (BS_ID(up) == b->id && bs_get(up, p)) continue;
        s = bs_with(s, p, 0);
    }
    if (!bs_get(s, &PROP_UP) && !vine_any_side(s)) return 0;
    if (orig != s) world_set_state(w, x, y, z, s, 2);
    return 1;
}
static void vine_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!w->is_remote && !vine_recheck(b, w, x, y, z, s)) {
        plant_drop(b, w, x, y, z, s, 1.0f, 0);
        world_set_air(w, x, y, z);
    }
}
static void vine_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (w->is_remote) return;
    if (jr_next_int_n(&w->rand, 4) != 0) return;
    int left = 5, crowded = 0;
    for (int i = -4; i <= 4 && !crowded; i++)
        for (int j = -4; j <= 4 && !crowded; j++)
            for (int k = -1; k <= 1; k++)
                if (id_at(w, x + i, y + k, z + j) == b->id && --left <= 0) { crowded = 1; break; }
    Facing f = (Facing)jr_next_int_n(r, 6);
    if (f == FACE_UP && y < 255 && world_is_air(w, x, y + 1, z)) {
        BState s2 = s;
        for (int i = 0; i < 4; i++) {
            Facing h = PLANE_H[i];
            if (jr_next_bool(r) && vine_can_attach(w, x, y + 1, z, FACE_OPPOSITE[h])) s2 = bs_with(s2, vine_prop(h), 1);
            else s2 = bs_with(s2, vine_prop(h), 0);
        }
        if (vine_any_side(s2)) world_set_state(w, x, y + 1, z, s2, 2);
        return;
    }
    if (f >= FACE_NORTH && !bs_get(s, vine_prop(f))) {
        if (crowded) return;
        int px = x + FACE_DX[f], pz = z + FACE_DZ[f];
        BState t = st_at(w, px, y, pz);
        const Block *tb = bs_block(t);
        if (tb->material == &MAT_AIR) {
            Facing f3 = facing_rotate_y(f), f4 = facing_rotate_y_ccw(f);
            int b2 = bs_get(s, vine_prop(f3)), b3 = bs_get(s, vine_prop(f4));
            int x4 = px + FACE_DX[f3], z4 = pz + FACE_DZ[f3], x5 = px + FACE_DX[f4], z5 = pz + FACE_DZ[f4];
            if (b2 && vine_can_attach(w, x4 + FACE_DX[f3], y, z4 + FACE_DZ[f3], f3))
                world_set_state(w, px, y, pz, bs_with(b->default_state, vine_prop(f3), 1), 2);
            else if (b3 && vine_can_attach(w, x5 + FACE_DX[f4], y, z5 + FACE_DZ[f4], f4))
                world_set_state(w, px, y, pz, bs_with(b->default_state, vine_prop(f4), 1), 2);
            else if (b2 && world_is_air(w, x4, y, z4) && vine_can_attach(w, x4, y, z4, f))
                world_set_state(w, x4, y, z4, bs_with(b->default_state, vine_prop(FACE_OPPOSITE[f]), 1), 2);
            else if (b3 && world_is_air(w, x5, y, z5) && vine_can_attach(w, x5, y, z5, f))
                world_set_state(w, x5, y, z5, bs_with(b->default_state, vine_prop(FACE_OPPOSITE[f]), 1), 2);
        } else if (tb->cls->face_shape(tb, t, w, px, y, pz, f) == SHAPE_SOLID) {
            world_set_state(w, x, y, z, bs_with(s, vine_prop(f), 1), 2);
        }
        return;
    }
    if (y > 1) {
        BState t = st_at(w, x, y - 1, z);
        const Block *tb = bs_block(t);
        if (tb->material == &MAT_AIR) {
            BState s5 = s;
            for (int i = 0; i < 4; i++)
                if (jr_next_bool(r)) s5 = bs_with(s5, vine_prop(PLANE_H[i]), 0);
            if (vine_any_side(s5)) world_set_state(w, x, y - 1, z, s5, 2);
        } else if (tb->id == b->id) {
            BState s6 = t;
            for (int i = 0; i < 4; i++) {
                const Property *p = vine_prop(PLANE_H[i]);
                if (!jr_next_bool(r) || !bs_get(s, p)) continue;
                s6 = bs_with(s6, p, 1);
            }
            if (vine_any_side(s6)) world_set_state(w, x, y - 1, z, s6, 2);
        }
    }
}
static BState vine_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                             int meta, Entity *placer) {
    BState s = b->default_state;
    if (face >= FACE_NORTH) return bs_with(s, vine_prop(FACE_OPPOSITE[face]), 1);
    return s;
}
static int vine_item(const Block *b, BState s, JRandom *r, int fortune) { return -1; }
static int zero_quantity(const Block *b, BState s, int fortune, JRandom *r) { return 0; }
static BState vine_from_meta(const Block *b, int meta) {
    BState s = b->default_state;
    s = bs_with(s, &PROP_SOUTH, (meta & 1) > 0);
    s = bs_with(s, &PROP_WEST, (meta & 2) > 0);
    s = bs_with(s, &PROP_NORTH, (meta & 4) > 0);
    return bs_with(s, &PROP_EAST, (meta & 8) > 0);
}
static int vine_to_meta(const Block *b, BState s) {
    return (bs_get(s, &PROP_SOUTH) ? 1 : 0) | (bs_get(s, &PROP_WEST) ? 2 : 0) | (bs_get(s, &PROP_NORTH) ? 4 : 0) |
           (bs_get(s, &PROP_EAST) ? 8 : 0);
}

static const BlockClass VINE = {
    .java_name = "BlockVine",
    .state_from_meta = vine_from_meta, .meta_from_state = vine_to_meta, .actual_state = vine_actual,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = vine_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .is_replaceable = always_replaceable,
    .can_place_on_side = vine_can_place_on_side, .state_for_placement = vine_placement,
    .neighbor_changed = vine_neighbor_changed, .update_tick = vine_update_tick, .random_tick = vine_update_tick,
    .item_dropped = vine_item, .quantity_dropped = zero_quantity,
};

/* ------------------------------------------------------------------ BlockLilyPad */
static AABB lily_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0.0625, 0, 0.0625, 0.9375, 0.09375, 0.9375); }
static int is_boat(const Entity *e) { return e && entity_is_type(e, "boat"); }
/* BlockLilyPad.addCollisionBoxToList: no box for an EntityBoat (the entity whose movement is being resolved is
 * published by world_get_collision_boxes in g_block_collision_entity) */
static void lily_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    if (is_boat(g_block_collision_entity)) return;
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.0625, 0, 0.0625, 0.9375, 0.09375, 0.9375));
}
/* BlockLilyPad.onEntityCollision: a boat breaks the pad (with drops) */
static void lily_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    if (is_boat(e)) world_destroy_block(w, x, y, z, 1);
}

static const BlockClass LILY_PAD = {
    .java_name = "BlockLilyPad",
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = lily_bb, .collision_box = no_collision, .add_collision_boxes = lily_boxes,
    .on_entity_collision = lily_collision,
    .face_shape = shape_undefined,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = bush_update_tick, .random_tick = bush_update_tick,
};

/* ------------------------------------------------------------------ BlockNetherWart */
static const AABB WART_AABB[4] = {{0, 0, 0, 1, 0.3125, 1}, {0, 0, 0, 1, 0.5, 1}, {0, 0, 0, 1, 0.6875, 1}, {0, 0, 0, 1, 0.875, 1}};
static AABB wart_bb(const Block *b, BState s, World *w, int x, int y, int z) { return WART_AABB[bs_get(s, &PROP_AGE3)]; }
static void wart_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    int age = bs_get(s, &PROP_AGE3);
    if (age < 3 && jr_next_int_n(r, 10) == 0) {
        s = bs_with(s, &PROP_AGE3, age + 1);
        world_set_state(w, x, y, z, s, 2);
    }
    check_and_drop(b, w, x, y, z, s);
}
static BState age3_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_AGE3, meta); }
static int age3_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_AGE3); }
static int no_item(const Block *b, BState s, JRandom *r, int fortune) { return -1; }
static int wart_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return IT_NETHER_WART; }

static const BlockClass NETHER_WART = {
    .java_name = "BlockNetherWart",
    .state_from_meta = age3_from_meta, .meta_from_state = age3_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = wart_bb, .collision_box = no_collision, .face_shape = shape_undefined,
    .can_place_at = bush_can_place_at, .neighbor_changed = bush_neighbor_changed,
    .update_tick = wart_update_tick, .random_tick = wart_update_tick,
    .item_dropped = no_item, .quantity_dropped = zero_quantity, .pick_item = wart_pick,
};

/* ------------------------------------------------------------------ BlockDragonEgg */
static AABB egg_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0.0625, 0, 0.0625, 0.9375, 1, 0.9375); }
static int egg_tick_rate(const Block *b, World *w) { return 5; }
static void egg_added(const Block *b, World *w, int x, int y, int z, BState s) {
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static void egg_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static int can_fall_through(BState s) {
    const Material *m = blk_material(s);
    return BS_ID(s) == ID_FIRE || m == &MAT_AIR || m == &MAT_WATER || m == &MAT_LAVA;
}
/* BlockDragonEgg.checkFall (BlockFalling.fallInstantly is false outside world generation) */
void entity_spawn_falling_block(World *w, double x, double y, double z, BState s);
static void egg_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (!can_fall_through(st_at(w, x, y - 1, z)) || y < 0) return;
    if (world_is_area_loaded(w, x - 32, y - 32, z - 32, x + 32, y + 32, z + 32)) {
        entity_spawn_falling_block(w, (double)x + 0.5, (double)y, (double)z + 0.5, b->default_state);
        return;
    }
    world_set_air(w, x, y, z);
    int py = y;
    while (can_fall_through(st_at(w, x, py, z)) && py > 0) py--;
    if (py > 0) world_set_state(w, x, py, z, b->default_state, 2);
}
static void egg_teleport(const Block *b, World *w, int x, int y, int z) {
    BState s = st_at(w, x, y, z);
    if (BS_ID(s) != b->id) return;
    JRandom *r = &w->rand;
    for (int i = 0; i < 1000; i++) {
        int dx = rand_diff(r, 16);
        int dy = rand_diff(r, 8);
        int dz = rand_diff(r, 16);
        int nx = x + dx, ny = y + dy, nz = z + dz;
        if (bs_block(st_at(w, nx, ny, nz))->material != &MAT_AIR) continue;
        if (w->is_remote) {
            for (int j = 0; j < 128; j++) {
                double d = jr_next_double(r);
                float f = (jr_next_float(r) - 0.5f) * 0.2f;
                float f2 = (jr_next_float(r) - 0.5f) * 0.2f;
                float f3 = (jr_next_float(r) - 0.5f) * 0.2f;
                double px = (double)nx + (double)(x - nx) * d + (jr_next_double(r) - 0.5) + 0.5;
                double py = (double)ny + (double)(y - ny) * d + jr_next_double(r) - 0.5;
                double pz = (double)nz + (double)(z - nz) * d + (jr_next_double(r) - 0.5) + 0.5;
                world_spawn_particle(w, PARTICLE_PORTAL, px, py, pz, (double)f, (double)f2, (double)f3, 0);
            }
        } else {
            world_set_state(w, nx, ny, nz, s, 2);
            world_set_air(w, x, y, z);
        }
        return;
    }
}
static int egg_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f,
                         float hx, float hy, float hz) {
    egg_teleport(b, w, x, y, z);
    return 1;
}
static void egg_clicked(const Block *b, World *w, int x, int y, int z, Entity *p) { egg_teleport(b, w, x, y, z); }
static int always_render_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return 1; }

static const BlockClass DRAGON_EGG = {
    .java_name = "BlockDragonEgg",
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = egg_bb, .should_side_render = always_render_side, .face_shape = shape_undefined,
    .on_activated = egg_activated, .on_clicked = egg_clicked, .on_block_added = egg_added,
    .neighbor_changed = egg_neighbor_changed, .update_tick = egg_update_tick, .random_tick = egg_update_tick,
    .tick_rate = egg_tick_rate,
};

/* ------------------------------------------------------------------ BlockCocoa */
static const AABB COCOA_EAST[3] = {{0.6875, 0.4375, 0.375, 0.9375, 0.75, 0.625}, {0.5625, 0.3125, 0.3125, 0.9375, 0.75, 0.6875},
                                   {0.4375, 0.1875, 0.25, 0.9375, 0.75, 0.75}};
static const AABB COCOA_WEST[3] = {{0.0625, 0.4375, 0.375, 0.3125, 0.75, 0.625}, {0.0625, 0.3125, 0.3125, 0.4375, 0.75, 0.6875},
                                   {0.0625, 0.1875, 0.25, 0.5625, 0.75, 0.75}};
static const AABB COCOA_NORTH[3] = {{0.375, 0.4375, 0.0625, 0.625, 0.75, 0.3125}, {0.3125, 0.3125, 0.0625, 0.6875, 0.75, 0.4375},
                                    {0.25, 0.1875, 0.0625, 0.75, 0.75, 0.5625}};
static const AABB COCOA_SOUTH[3] = {{0.375, 0.4375, 0.6875, 0.625, 0.75, 0.9375}, {0.3125, 0.3125, 0.5625, 0.6875, 0.75, 0.9375},
                                    {0.25, 0.1875, 0.4375, 0.75, 0.75, 0.9375}};
static Facing cocoa_facing(BState s) { return hf_to_face(bs_get(s, &PROP_HFACING)); }
static AABB cocoa_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    int age = bs_get(s, &P_COCOA_AGE);
    switch (cocoa_facing(s)) {
    case FACE_SOUTH: return COCOA_SOUTH[age];
    case FACE_WEST: return COCOA_WEST[age];
    case FACE_EAST: return COCOA_EAST[age];
    default: return COCOA_NORTH[age];
    }
}
static int cocoa_can_stay(World *w, int x, int y, int z, BState s) {
    Facing f = cocoa_facing(s);
    BState t = st_at(w, x + FACE_DX[f], y, z + FACE_DZ[f]);
    return BS_ID(t) == ID_LOG && named_get(t, "variant") == 3;
}
static void cocoa_drop_block(const Block *b, World *w, int x, int y, int z, BState s) {
    world_set_state(w, x, y, z, BS_AIR, 3);
    plant_drop(b, w, x, y, z, s, 1.0f, 0);
}
static void cocoa_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    int age;
    if (!cocoa_can_stay(w, x, y, z, s)) cocoa_drop_block(b, w, x, y, z, s);
    else if (jr_next_int_n(&w->rand, 5) == 0 && (age = bs_get(s, &P_COCOA_AGE)) < 2)
        world_set_state(w, x, y, z, bs_with(s, &P_COCOA_AGE, age + 1), 2);
}
static void cocoa_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!cocoa_can_stay(w, x, y, z, s)) cocoa_drop_block(b, w, x, y, z, s);
}
static void cocoa_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    Facing f = HORIZONTAL[floor_i((double)placer->rotationYaw / 90.0 + 0.5) & 3];  /* EnumFacing.fromAngle */
    world_set_state(w, x, y, z, bs_with(s, &PROP_HFACING, face_to_hf(f)), 2);
}
static BState cocoa_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                              int meta, Entity *placer) {
    if (face < FACE_NORTH) face = FACE_NORTH;
    return bs_with(bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_OPPOSITE[face])), &P_COCOA_AGE, 0);
}
static int cocoa_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 3; return IT_DYE; }
static BState cocoa_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_HFACING, hf_from_horizontal_index(meta)), &P_COCOA_AGE, (meta & 15) >> 2);
}
static int cocoa_to_meta(const Block *b, BState s) {
    return hf_to_horizontal_index(bs_get(s, &PROP_HFACING)) | bs_get(s, &P_COCOA_AGE) << 2;
}

static const BlockClass COCOA = {
    .java_name = "BlockCocoa",
    .state_from_meta = cocoa_from_meta, .meta_from_state = cocoa_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = cocoa_bb, .face_shape = shape_undefined,
    .state_for_placement = cocoa_placement, .on_placed_by = cocoa_placed_by,
    .neighbor_changed = cocoa_neighbor_changed, .update_tick = cocoa_update_tick, .random_tick = cocoa_update_tick,
    .pick_item = cocoa_pick,
};

/* ------------------------------------------------------------------ BlockDoublePlant */
static BState double_plant_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    if (bs_get(s, &PROP_HALF_DOOR) == HALF_UPPER) {
        BState below = st_at(w, x, y - 1, z);
        if (BS_ID(below) == b->id) s = bs_with(s, &P_PLANT_VARIANT, bs_get(below, &P_PLANT_VARIANT));
    }
    return s;
}
/* getType */
static int double_plant_type(const Block *b, World *w, int x, int y, int z, BState s) {
    if (BS_ID(s) != b->id) return PLANT_FERN;
    return bs_get(double_plant_actual(b, s, w, x, y, z), &P_PLANT_VARIANT);
}
static int double_plant_can_place_at(const Block *b, World *w, int x, int y, int z) {
    return bush_can_place_at(b, w, x, y, z) && world_is_air(w, x, y + 1, z);
}
static int double_plant_replaceable(const Block *b, World *w, int x, int y, int z) {
    BState s = st_at(w, x, y, z);
    if (BS_ID(s) != b->id) return 1;
    int v = bs_get(double_plant_actual(b, s, w, x, y, z), &P_PLANT_VARIANT);
    return v == PLANT_FERN || v == PLANT_GRASS;
}
static int double_plant_item(const Block *b, BState s, JRandom *r, int fortune) {
    if (bs_get(s, &PROP_HALF_DOOR) == HALF_UPPER) return -1;
    int v = bs_get(s, &P_PLANT_VARIANT);
    if (v == PLANT_FERN) return -1;
    if (v == PLANT_GRASS) return jr_next_int_n(r, 8) == 0 ? IT_WHEAT_SEEDS : -1;
    return b->item_id;
}
static int double_plant_damage(const Block *b, BState s) {
    if (bs_get(s, &PROP_HALF_DOOR) == HALF_UPPER || bs_get(s, &P_PLANT_VARIANT) == PLANT_GRASS) return 0;
    return bs_get(s, &P_PLANT_VARIANT);
}
static void double_plant_place_at(const Block *b, World *w, int x, int y, int z, int variant, int flags) {
    world_set_state(w, x, y, z, bs_with(bs_with(b->default_state, &PROP_HALF_DOOR, HALF_LOWER), &P_PLANT_VARIANT, variant), flags);
    world_set_state(w, x, y + 1, z, bs_with(b->default_state, &PROP_HALF_DOOR, HALF_UPPER), flags);
}
static void double_plant_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    world_set_state(w, x, y + 1, z, bs_with(b->default_state, &PROP_HALF_DOOR, HALF_UPPER), 2);
}
/* BlockDoublePlant.onBlockHarvested (BlockDoublePlant.java:154) incl. the onHarvest shears branch for the upper
 * half of double grass / large fern: 2 tall grass of the matching type, lower half removed without drops. */
static void double_plant_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *player) {
    if (bs_get(s, &PROP_HALF_DOOR) == HALF_UPPER) {
        if (id_at(w, x, y - 1, z) != b->id) return;
        if (entity_is_creative(player)) {
            world_set_air(w, x, y - 1, z);
        } else {
            int v = bs_get(st_at(w, x, y - 1, z), &P_PLANT_VARIANT);
            if (v == PLANT_FERN || v == PLANT_GRASS) {
                ItemStack *held = player && player->player ? player_held(player->player) : NULL;
                if (w->is_remote) {
                    world_set_air(w, x, y - 1, z);
                } else if (held && !stack_empty(held) && held->id == IT_SHEARS) {
                    spawn_item(w, x, y, z, ID_TALLGRASS, 2, v == PLANT_GRASS ? 1 : 2);
                    world_set_air(w, x, y - 1, z);
                } else {
                    world_destroy_block(w, x, y - 1, z, 1);
                }
            } else {
                world_destroy_block(w, x, y - 1, z, 1);
            }
        }
    } else if (id_at(w, x, y + 1, z) == b->id) {
        world_set_state(w, x, y + 1, z, BS_AIR, 2);
    }
}
static int double_plant_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = double_plant_type(b, w, x, y, z, s);
    return b->id;
}
static BState double_plant_from_meta(const Block *b, int meta) {
    if ((meta & 8) > 0) return bs_with(b->default_state, &PROP_HALF_DOOR, HALF_UPPER);
    int v = meta & 7;
    return bs_with(bs_with(b->default_state, &PROP_HALF_DOOR, HALF_LOWER), &P_PLANT_VARIANT, v < 6 ? v : 0);
}
static int double_plant_to_meta(const Block *b, BState s) {
    if (bs_get(s, &PROP_HALF_DOOR) == HALF_UPPER) return 8 | hf_to_horizontal_index(bs_get(s, &PROP_HFACING));
    return bs_get(s, &P_PLANT_VARIANT);
}
static int double_plant_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    static const Property *const ignore[] = {&P_PLANT_VARIANT, &PROP_HFACING, NULL};
    snprintf(file, (size_t)flen, "%s", bs_value_name(s, &P_PLANT_VARIANT));
    block_property_string(s, ignore, variant, vlen);
    return 1;
}

static const BlockClass DOUBLE_PLANT = {
    .java_name = "BlockDoublePlant",
    .state_from_meta = double_plant_from_meta, .meta_from_state = double_plant_to_meta, .actual_state = double_plant_actual,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .collision_box = no_collision, .face_shape = shape_undefined,
    .is_replaceable = double_plant_replaceable, .model_location = double_plant_model,
    .can_place_at = double_plant_can_place_at, .on_placed_by = double_plant_placed_by,
    .on_harvested = double_plant_harvested,
    .neighbor_changed = bush_neighbor_changed, .update_tick = bush_update_tick, .random_tick = bush_update_tick,
    .item_dropped = double_plant_item, .damage_dropped = double_plant_damage, .pick_item = double_plant_pick,
};

/* ------------------------------------------------------------------ BlockChorusPlant */
static BState chorus_plant_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    int d = id_at(w, x, y - 1, z), u = id_at(w, x, y + 1, z), n = id_at(w, x, y, z - 1);
    int e = id_at(w, x + 1, y, z), so = id_at(w, x, y, z + 1), we = id_at(w, x - 1, y, z);
    s = bs_with(s, &PROP_DOWN, d == b->id || d == ID_CHORUS_FLOWER || d == ID_END_STONE);
    s = bs_with(s, &PROP_UP, u == b->id || u == ID_CHORUS_FLOWER);
    s = bs_with(s, &PROP_NORTH, n == b->id || n == ID_CHORUS_FLOWER);
    s = bs_with(s, &PROP_EAST, e == b->id || e == ID_CHORUS_FLOWER);
    s = bs_with(s, &PROP_SOUTH, so == b->id || so == ID_CHORUS_FLOWER);
    return bs_with(s, &PROP_WEST, we == b->id || we == ID_CHORUS_FLOWER);
}
static AABB chorus_plant_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    s = b->cls->actual_state(b, s, w, x, y, z);
    double lo = (double)0.1875f, hi = (double)0.8125f;
    return aabb(bs_get(s, &PROP_WEST) ? 0.0 : lo, bs_get(s, &PROP_DOWN) ? 0.0 : lo, bs_get(s, &PROP_NORTH) ? 0.0 : lo,
                bs_get(s, &PROP_EAST) ? 1.0 : hi, bs_get(s, &PROP_UP) ? 1.0 : hi, bs_get(s, &PROP_SOUTH) ? 1.0 : hi);
}
static void chorus_plant_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    s = b->cls->actual_state(b, s, w, x, y, z);
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.1875, 0.1875, 0.1875, 0.8125, 0.8125, 0.8125));
    if (bs_get(s, &PROP_WEST)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.0, 0.1875, 0.1875, 0.1875, 0.8125, 0.8125));
    if (bs_get(s, &PROP_EAST)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.8125, 0.1875, 0.1875, 1.0, 0.8125, 0.8125));
    if (bs_get(s, &PROP_UP)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.1875, 0.8125, 0.1875, 0.8125, 1.0, 0.8125));
    if (bs_get(s, &PROP_DOWN)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.1875, 0.0, 0.1875, 0.8125, 0.1875, 0.8125));
    if (bs_get(s, &PROP_NORTH)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.1875, 0.1875, 0.0, 0.8125, 0.8125, 0.1875));
    if (bs_get(s, &PROP_SOUTH)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.1875, 0.1875, 0.8125, 0.8125, 0.8125, 1.0));
}
static int chorus_plant_can_survive(const Block *b, World *w, int x, int y, int z) {
    int up_air = world_is_air(w, x, y + 1, z), down_air = world_is_air(w, x, y - 1, z);
    for (int i = 0; i < 4; i++) {
        int nx = x + FACE_DX[PLANE_H[i]], nz = z + FACE_DZ[PLANE_H[i]];
        if (id_at(w, nx, y, nz) != b->id) continue;
        if (!up_air && !down_air) return 0;
        int b2 = id_at(w, nx, y - 1, nz);
        if (b2 == b->id || b2 == ID_END_STONE) return 1;
    }
    int below = id_at(w, x, y - 1, z);
    return below == b->id || below == ID_END_STONE;
}
static void chorus_plant_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (!chorus_plant_can_survive(b, w, x, y, z)) world_destroy_block(w, x, y, z, 1);
}
static int chorus_plant_item(const Block *b, BState s, JRandom *r, int fortune) { return IT_CHORUS_FRUIT; }
static int chorus_plant_quantity(const Block *b, BState s, int fortune, JRandom *r) { return jr_next_int_n(r, 2); }
static int chorus_plant_can_place_at(const Block *b, World *w, int x, int y, int z) {
    return base_can_place(w, x, y, z) && chorus_plant_can_survive(b, w, x, y, z);
}
static void chorus_plant_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!chorus_plant_can_survive(b, w, x, y, z)) world_schedule_update(w, x, y, z, b, 1, 0);
}
static int chorus_plant_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    int id = id_at(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]);
    return id != b->id && id != ID_CHORUS_FLOWER && (side != FACE_DOWN || id != ID_END_STONE);
}
static int never_passable(const Block *b, World *w, int x, int y, int z) { return 0; }

static const BlockClass CHORUS_PLANT = {
    .java_name = "BlockChorusPlant",
    .actual_state = chorus_plant_actual,
    .is_opaque_cube = f_false, .is_full_cube = f_false,
    .bounding_box = chorus_plant_bb, .add_collision_boxes = chorus_plant_boxes,
    .should_side_render = chorus_plant_side, .face_shape = shape_undefined, .is_passable = never_passable,
    .can_place_at = chorus_plant_can_place_at, .neighbor_changed = chorus_plant_neighbor_changed,
    .update_tick = chorus_plant_update_tick, .random_tick = chorus_plant_update_tick,
    .item_dropped = chorus_plant_item, .quantity_dropped = chorus_plant_quantity,
};

/* ------------------------------------------------------------------ BlockChorusFlower */
static int chorus_all_neighbors_empty(World *w, int x, int y, int z, int except) {
    for (int i = 0; i < 4; i++) {
        Facing f = PLANE_H[i];
        if ((int)f == except || world_is_air(w, x + FACE_DX[f], y, z + FACE_DZ[f])) continue;
        return 0;
    }
    return 1;
}
static void chorus_place_grown(const Block *b, World *w, int x, int y, int z, int age) {
    world_set_state(w, x, y, z, bs_with(b->default_state, &PROP_AGE5, age), 2);
    world_play_event(w, NULL, 1033, x, y, z, 0);
}
static void chorus_place_dead(const Block *b, World *w, int x, int y, int z) {
    world_set_state(w, x, y, z, bs_with(b->default_state, &PROP_AGE5, 5), 2);
    world_play_event(w, NULL, 1034, x, y, z, 0);
}
static int chorus_flower_can_survive(World *w, int x, int y, int z) {
    BState below = st_at(w, x, y - 1, z);
    if (BS_ID(below) == ID_CHORUS_PLANT || BS_ID(below) == ID_END_STONE) return 1;
    if (blk_material(below) != &MAT_AIR) return 0;
    int n = 0;
    for (int i = 0; i < 4; i++) {
        BState t = st_at(w, x + FACE_DX[PLANE_H[i]], y, z + FACE_DZ[PLANE_H[i]]);
        if (BS_ID(t) == ID_CHORUS_PLANT) { n++; continue; }
        if (blk_material(t) != &MAT_AIR) return 0;
    }
    return n == 1;
}
static void chorus_flower_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (!chorus_flower_can_survive(w, x, y, z)) {
        world_destroy_block(w, x, y, z, 1);
        return;
    }
    if (!world_is_air(w, x, y + 1, z) || y + 1 >= 256) return;
    int age = bs_get(s, &PROP_AGE5);
    if (age >= 5 || jr_next_int_n(r, 1) != 0) return;
    int grow_up = 0, near_end = 0;
    BState below = st_at(w, x, y - 1, z);
    if (BS_ID(below) == ID_END_STONE) {
        grow_up = 1;
    } else if (BS_ID(below) == ID_CHORUS_PLANT) {
        int height = 1;
        for (int i = 0; i < 4; i++) {
            int b2 = id_at(w, x, y - (height + 1), z);
            if (b2 == ID_CHORUS_PLANT) { height++; continue; }
            if (b2 == ID_END_STONE) near_end = 1;
            break;
        }
        int bound = 4;
        if (near_end) bound++;
        if (height < 2 || jr_next_int_n(r, bound) >= height) grow_up = 1;
    } else if (blk_material(below) == &MAT_AIR) {
        grow_up = 1;
    }
    BState plant = block_by_id(ID_CHORUS_PLANT)->default_state;
    if (grow_up && chorus_all_neighbors_empty(w, x, y + 1, z, -1) && world_is_air(w, x, y + 2, z)) {
        world_set_state(w, x, y, z, plant, 2);
        chorus_place_grown(b, w, x, y + 1, z, age);
    } else if (age < 4) {
        int tries = jr_next_int_n(r, 4), placed = 0;
        if (near_end) tries++;
        for (int i = 0; i < tries; i++) {
            Facing f = PLANE_H[jr_next_int_n(r, 4)];
            int px = x + FACE_DX[f], pz = z + FACE_DZ[f];
            if (!world_is_air(w, px, y, pz) || !world_is_air(w, px, y - 1, pz) ||
                !chorus_all_neighbors_empty(w, px, y, pz, (int)FACE_OPPOSITE[f])) continue;
            chorus_place_grown(b, w, px, y, pz, age + 1);
            placed = 1;
        }
        if (placed) world_set_state(w, x, y, z, plant, 2);
        else chorus_place_dead(b, w, x, y, z);
    } else if (age == 4) {
        chorus_place_dead(b, w, x, y, z);
    }
}
static int chorus_flower_can_place_at(const Block *b, World *w, int x, int y, int z) {
    return base_can_place(w, x, y, z) && chorus_flower_can_survive(w, x, y, z);
}
static void chorus_flower_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!chorus_flower_can_survive(w, x, y, z)) world_schedule_update(w, x, y, z, b, 1, 0);
}
static BState age5_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_AGE5, meta); }
static int age5_to_meta(const Block *b, BState s) { return bs_get(s, &PROP_AGE5); }

static const BlockClass CHORUS_FLOWER = {
    .java_name = "BlockChorusFlower",
    .state_from_meta = age5_from_meta, .meta_from_state = age5_to_meta,
    .is_opaque_cube = f_false, .is_full_cube = f_false, .face_shape = shape_undefined,
    .can_place_at = chorus_flower_can_place_at, .neighbor_changed = chorus_flower_neighbor_changed,
    .update_tick = chorus_flower_update_tick, .random_tick = chorus_flower_update_tick,
    .item_dropped = no_item,
};

/* ------------------------------------------------------------------ IGrowable (ItemDye.applyBonemeal) */
int gen_pick_random_flower(int biome, JRandom *rand, int x, int z);   /* gen_features.c: Biome.pickRandomFlower */

/* BlockGrass.grow: 128 random walks from the block above, walk i taking i/16 steps that must stay on top of grass
 * and out of normal cubes; a walk ending in air plants grass (tall grass type) or, 1 time in 8, the biome's
 * pickRandomFlower, if it can stay there (flag 3). */
static void grass_grow(World *w, int x, int y, int z, JRandom *r) {
    for (int i = 0; i < 128; i++) {
        int px = x, py = y + 1, pz = z, ok = 1;
        for (int j = 0; j < i / 16; j++) {
            int dx = jr_next_int_n(r, 3) - 1;                 /* BlockPos.add(x, y, z): arguments left to right */
            int dy = jr_next_int_n(r, 3) - 1;
            dy = dy * jr_next_int_n(r, 3) / 2;
            int dz = jr_next_int_n(r, 3) - 1;
            px += dx; py += dy; pz += dz;
            if (id_at(w, px, py - 1, pz) != ID_GRASS || blk_is_normal_cube(st_at(w, px, py, pz))) { ok = 0; break; }
        }
        if (!ok || blk_material(st_at(w, px, py, pz)) != &MAT_AIR) continue;
        if (jr_next_int_n(r, 8) == 0) {
            int t = gen_pick_random_flower(world_get_biome(w, px, pz), r, px, pz);
            const Block *fb = block_by_id(t == 0 ? ID_YELLOW_FLOWER : ID_RED_FLOWER);
            BState fs = bs_with(fb->default_state, flower_prop(fb), t == 0 ? 0 : t - 1);
            if (can_stay(fb, w, px, py, pz, fs)) world_set_state(w, px, py, pz, fs, 3);
        } else {
            const Block *tg = block_by_id(ID_TALLGRASS);
            BState ts = bs_with(tg->default_state, &P_GRASS_TYPE, 1);
            if (can_stay(tg, w, px, py, pz, ts)) world_set_state(w, px, py, pz, ts, 3);
        }
    }
}

int block_try_bonemeal(World *w, int x, int y, int z, JRandom *rand) {
    BState s = st_at(w, x, y, z);
    const Block *b = bs_block(s);
    int can;
    switch (b->id) {
    case ID_SAPLING: case ID_BROWN_MUSHROOM: case ID_RED_MUSHROOM: case ID_GRASS: can = 1; break;
    case ID_TALLGRASS: can = bs_get(s, &P_GRASS_TYPE) != 0; break;
    case ID_WHEAT: case ID_CARROTS: case ID_POTATOES: case ID_BEETROOTS: can = crop_age(b, s) < crop_max_age(b); break;
    case ID_PUMPKIN_STEM: case ID_MELON_STEM: can = bs_get(s, &PROP_AGE7) != 7; break;
    case ID_COCOA: can = bs_get(s, &P_COCOA_AGE) < 2; break;
    case ID_DOUBLE_PLANT: {
        int v = double_plant_type(b, w, x, y, z, s);
        can = v != PLANT_GRASS && v != PLANT_FERN;
        break;
    }
    default: return mods_block_bonemeal(w, x, y, z);   /* a mod's IGrowable (IndustrialCraft's rubber sapling) */
    }
    if (!can) return 0;
    if (w->is_remote) return 1;
    switch (b->id) {
    case ID_SAPLING:
        if ((double)jr_next_float(&w->rand) < 0.45) sapling_grow(b, w, x, y, z, s, rand);
        break;
    case ID_BROWN_MUSHROOM: case ID_RED_MUSHROOM:
        if ((double)jr_next_float(rand) < 0.4) mushroom_generate_big(b, w, x, y, z, s, rand);
        break;
    case ID_TALLGRASS: {
        int v = bs_get(s, &P_GRASS_TYPE) == 2 ? PLANT_FERN : PLANT_GRASS;
        const Block *dp = block_by_id(ID_DOUBLE_PLANT);
        if (dp->cls->can_place_at(dp, w, x, y, z)) double_plant_place_at(dp, w, x, y, z, v, 2);
        break;
    }
    case ID_WHEAT: case ID_CARROTS: case ID_POTATOES: case ID_BEETROOTS: {
        int inc = rand_between(&w->rand, 2, 5);
        if (b->id == ID_BEETROOTS) inc /= 3;
        int age = crop_age(b, s) + inc, max = crop_max_age(b);
        if (age > max) age = max;
        world_set_state(w, x, y, z, bs_with(b->default_state, crop_prop(b), age), 2);
        break;
    }
    case ID_PUMPKIN_STEM: case ID_MELON_STEM: {
        int age = bs_get(s, &PROP_AGE7) + rand_between(&w->rand, 2, 5);
        world_set_state(w, x, y, z, bs_with(s, &PROP_AGE7, age < 7 ? age : 7), 2);
        break;
    }
    case ID_COCOA:
        world_set_state(w, x, y, z, bs_with(s, &P_COCOA_AGE, bs_get(s, &P_COCOA_AGE) + 1), 2);
        break;
    case ID_DOUBLE_PLANT:
        spawn_item(w, x, y, z, b->id, 1, double_plant_type(b, w, x, y, z, s));
        break;
    case ID_GRASS:
        grass_grow(w, x, y, z, rand);
        break;
    }
    return 1;
}

/* ------------------------------------------------------------------ registration */
static void plant_defaults(Block *b, const char *key, SoundTypeId sound) {
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.0f);
    b->sound = sound;
    b->translation_key = key;
    b->layer = LAYER_CUTOUT;
}

void blocks_register_plants(void) {
    Block *b;

    b = block_register(ID_SAPLING, "sapling", &SAPLING, &MAT_PLANTS, 2, &P_SAPLING_TYPE, &P_STAGE);
    b->default_state = bs_with(bs_with(b->default_state, &P_SAPLING_TYPE, 0), &P_STAGE, 0);
    plant_defaults(b, "sapling", SOUND_PLANT);

    b = block_register(ID_WEB, "web", &WEB, &MAT_WEB, 0);
    b->light_opacity = 1;
    block_set_hardness(b, 4.0f);
    b->translation_key = "web";
    b->layer = LAYER_CUTOUT;

    b = block_register(ID_TALLGRASS, "tallgrass", &TALLGRASS, &MAT_VINE, 1, &P_GRASS_TYPE);
    b->default_state = bs_with(b->default_state, &P_GRASS_TYPE, 0);
    plant_defaults(b, "tallgrass", SOUND_PLANT);
    b->offset = OFFSET_XYZ;

    b = block_register(ID_DEADBUSH, "deadbush", &DEADBUSH, &MAT_VINE, 0);
    plant_defaults(b, "deadbush", SOUND_PLANT);

    b = block_register(ID_YELLOW_FLOWER, "yellow_flower", &YELLOW_FLOWER, &MAT_PLANTS, 1, &P_YELLOW_TYPE);
    b->default_state = bs_with(b->default_state, &P_YELLOW_TYPE, 0);
    plant_defaults(b, "flower1", SOUND_PLANT);
    b->offset = OFFSET_XZ;

    b = block_register(ID_RED_FLOWER, "red_flower", &RED_FLOWER, &MAT_PLANTS, 1, &P_RED_TYPE);
    b->default_state = bs_with(b->default_state, &P_RED_TYPE, 0);
    plant_defaults(b, "flower2", SOUND_PLANT);
    b->offset = OFFSET_XZ;

    b = block_register(ID_BROWN_MUSHROOM, "brown_mushroom", &MUSHROOM, &MAT_PLANTS, 0);
    plant_defaults(b, "mushroom", SOUND_PLANT);
    block_set_light_level(b, 0.125f);

    b = block_register(ID_RED_MUSHROOM, "red_mushroom", &MUSHROOM, &MAT_PLANTS, 0);
    plant_defaults(b, "mushroom", SOUND_PLANT);

    b = block_register(ID_WHEAT, "wheat", &CROPS, &MAT_PLANTS, 1, &PROP_AGE7);
    b->default_state = bs_with(b->default_state, &PROP_AGE7, 0);
    plant_defaults(b, "crops", SOUND_PLANT);
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    b = block_register(ID_FARMLAND, "farmland", &FARMLAND, &MAT_GROUND, 1, &PROP_MOISTURE);
    b->default_state = bs_with(b->default_state, &PROP_MOISTURE, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    b->light_opacity = 255;
    block_set_hardness(b, 0.6f);
    b->sound = SOUND_GROUND;
    b->translation_key = "farmland";

    b = block_register(ID_CACTUS, "cactus", &CACTUS, &MAT_CACTUS, 1, &PROP_AGE15);
    b->default_state = bs_with(b->default_state, &PROP_AGE15, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.4f);
    b->sound = SOUND_CLOTH;
    b->translation_key = "cactus";
    b->layer = LAYER_CUTOUT;

    b = block_register(ID_REEDS, "reeds", &REED, &MAT_PLANTS, 1, &PROP_AGE15);
    b->default_state = bs_with(b->default_state, &PROP_AGE15, 0);
    plant_defaults(b, "reeds", SOUND_PLANT);
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    b = block_register(ID_BROWN_MUSHROOM_BLOCK_, "brown_mushroom_block", &HUGE_MUSHROOM, &MAT_WOOD, 1, &P_HUGE_MUSHROOM);
    b->default_state = bs_with(b->default_state, &P_HUGE_MUSHROOM, HM_ALL_OUTSIDE);
    b->data_int = ID_BROWN_MUSHROOM;
    block_set_hardness(b, 0.2f);
    b->sound = SOUND_WOOD;
    b->translation_key = "mushroom";

    b = block_register(ID_RED_MUSHROOM_BLOCK_, "red_mushroom_block", &HUGE_MUSHROOM, &MAT_WOOD, 1, &P_HUGE_MUSHROOM);
    b->default_state = bs_with(b->default_state, &P_HUGE_MUSHROOM, HM_ALL_OUTSIDE);
    b->data_int = ID_RED_MUSHROOM;
    block_set_hardness(b, 0.2f);
    b->sound = SOUND_WOOD;
    b->translation_key = "mushroom";

    b = block_register(ID_PUMPKIN_STEM, "pumpkin_stem", &STEM, &MAT_PLANTS, 2, &PROP_AGE7, &P_STEM_FACING);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_AGE7, 0), &P_STEM_FACING, 0);
    b->data_int = ID_PUMPKIN;
    plant_defaults(b, "pumpkinStem", SOUND_WOOD);
    b->item_id = -1;

    b = block_register(ID_MELON_STEM, "melon_stem", &STEM, &MAT_PLANTS, 2, &PROP_AGE7, &P_STEM_FACING);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_AGE7, 0), &P_STEM_FACING, 0);
    b->data_int = ID_MELON_BLOCK;
    plant_defaults(b, "pumpkinStem", SOUND_WOOD);
    b->item_id = -1;

    b = block_register(ID_VINE, "vine", &VINE, &MAT_VINE, 5, &PROP_UP, &PROP_NORTH, &PROP_EAST, &PROP_SOUTH, &PROP_WEST);
    b->default_state = bs_with(bs_with(bs_with(bs_with(bs_with(b->default_state, &PROP_UP, 0), &PROP_NORTH, 0),
                                               &PROP_EAST, 0), &PROP_SOUTH, 0), &PROP_WEST, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.2f);
    b->sound = SOUND_PLANT;
    b->translation_key = "vine";
    b->layer = LAYER_CUTOUT;

    b = block_register(ID_WATERLILY, "waterlily", &LILY_PAD, &MAT_PLANTS, 0);
    plant_defaults(b, "waterlily", SOUND_PLANT);

    b = block_register(ID_NETHER_WART, "nether_wart", &NETHER_WART, &MAT_PLANTS, 1, &PROP_AGE3);
    b->default_state = bs_with(b->default_state, &PROP_AGE3, 0);
    plant_defaults(b, "netherStalk", SOUND_STONE);
    b->item_id = -1;

    b = block_register(ID_DRAGON_EGG_, "dragon_egg", &DRAGON_EGG, &MAT_DRAGON_EGG, 0);
    block_set_hardness(b, 3.0f);
    block_set_resistance(b, 15.0f);
    b->sound = SOUND_STONE;
    block_set_light_level(b, 0.125f);
    b->translation_key = "dragonEgg";

    b = block_register(ID_COCOA, "cocoa", &COCOA, &MAT_PLANTS, 2, &PROP_HFACING, &P_COCOA_AGE);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_HFACING, face_to_hf(FACE_NORTH)), &P_COCOA_AGE, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.2f);
    block_set_resistance(b, 5.0f);
    b->sound = SOUND_WOOD;
    b->translation_key = "cocoa";
    b->layer = LAYER_CUTOUT;
    b->item_id = -1;

    b = block_register(ID_CARROTS, "carrots", &CARROT, &MAT_PLANTS, 1, &PROP_AGE7);
    b->default_state = bs_with(b->default_state, &PROP_AGE7, 0);
    plant_defaults(b, "carrots", SOUND_PLANT);
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    b = block_register(ID_POTATOES, "potatoes", &POTATO, &MAT_PLANTS, 1, &PROP_AGE7);
    b->default_state = bs_with(b->default_state, &PROP_AGE7, 0);
    plant_defaults(b, "potatoes", SOUND_PLANT);
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    b = block_register(ID_DOUBLE_PLANT, "double_plant", &DOUBLE_PLANT, &MAT_VINE, 3, &PROP_HALF_DOOR, &P_PLANT_VARIANT, &PROP_HFACING);
    b->default_state = bs_with(bs_with(bs_with(b->default_state, &P_PLANT_VARIANT, PLANT_SUNFLOWER), &PROP_HALF_DOOR, HALF_LOWER),
                               &PROP_HFACING, face_to_hf(FACE_NORTH));
    plant_defaults(b, "doublePlant", SOUND_PLANT);
    b->offset = OFFSET_XZ;

    b = block_register(ID_CHORUS_PLANT, "chorus_plant", &CHORUS_PLANT, &MAT_PLANTS, 6, &PROP_NORTH, &PROP_EAST, &PROP_SOUTH,
                       &PROP_WEST, &PROP_UP, &PROP_DOWN);
    b->default_state = bs_with(bs_with(bs_with(bs_with(bs_with(bs_with(b->default_state, &PROP_NORTH, 0), &PROP_EAST, 0),
                                                       &PROP_SOUTH, 0), &PROP_WEST, 0), &PROP_UP, 0), &PROP_DOWN, 0);
    block_set_hardness(b, 0.4f);
    b->sound = SOUND_WOOD;
    b->translation_key = "chorusPlant";
    b->layer = LAYER_CUTOUT;

    b = block_register(ID_CHORUS_FLOWER, "chorus_flower", &CHORUS_FLOWER, &MAT_PLANTS, 1, &PROP_AGE5);
    b->default_state = bs_with(b->default_state, &PROP_AGE5, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.4f);
    b->sound = SOUND_WOOD;
    b->translation_key = "chorusFlower";
    b->layer = LAYER_CUTOUT;

    b = block_register(ID_BEETROOTS, "beetroots", &BEETROOT, &MAT_PLANTS, 1, &PROP_AGE3);
    b->default_state = bs_with(b->default_state, &PROP_AGE3, 0);
    plant_defaults(b, "beetroots", SOUND_PLANT);
    b->flags |= BF_NO_STATS;
    b->item_id = -1;
}

/* blocks_containers.c - tile-entity blocks: chests, furnaces, jukebox, spawner, enchanting table, brewing stand,
 * cauldron, beacon, shulker boxes, bed, signs, skull, banners, flower pot (1.12.2 Block* classes). */
#include "blocks_internal.h"
#include <stdlib.h>

/* ------------------------------------------------------------------ GUI kinds for player_open_container */
typedef enum {
    GUI_CHEST,            /* minecraft:chest (single or double, resolved by the GUI side) */
    GUI_ENDER_CHEST,      /* player ender inventory bound to the ender chest tile */
    GUI_CRAFTING_TABLE,   /* minecraft:crafting_table */
    GUI_FURNACE,          /* minecraft:furnace */
    GUI_ENCHANTING_TABLE, /* minecraft:enchanting_table */
    GUI_BREWING_STAND,    /* minecraft:brewing_stand */
    GUI_BEACON,           /* minecraft:beacon */
    GUI_HOPPER,           /* minecraft:hopper */
    GUI_DISPENSER,        /* minecraft:dispenser / minecraft:dropper */
    GUI_SHULKER_BOX,      /* minecraft:shulker_box */
    GUI_ANVIL             /* minecraft:anvil */
} GuiKind;

/* ------------------------------------------------------------------ externs (player / tile entity side) */
void    player_open_container(Entity *player, World *w, int x, int y, int z, int gui_kind);
int     player_try_sleep(Entity *player, int x, int y, int z);            /* EntityPlayer.SleepResult ordinal */
ItemStack *player_held_item(Entity *player, int hand);                    /* never NULL */
void    player_set_held_item(Entity *player, int hand, ItemStack st);     /* takes ownership of st */
int     player_add_item_to_inventory(Entity *player, ItemStack *st);      /* 1 if fully added (takes ownership) */
void    player_drop_item(Entity *player, ItemStack st);                   /* EntityPlayer.dropItem(st, false) */
void    player_send_status_key(Entity *player, const char *key, const char *color, int action_bar);   /* glue.c */
Entity *world_player_in_bed(World *w, int x, int y, int z);               /* sleeping player whose bedLocation == pos */
void    world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float strength, int flaming, int smoking);
void    world_update_comparator_output(World *w, int x, int y, int z, const Block *b);
int     tile_receive_client_event(World *w, int x, int y, int z, int id, int param); /* 0 if no tile entity */
int     tile_chest_viewers(World *w, int x, int y, int z);
int     tile_try_open(World *w, int x, int y, int z, Entity *player);   /* Lock check + fillWithLoot(player) */
int     tile_comparator_output(World *w, int x, int y, int z);  /* Container.calcRedstone; chests merge the adjacent chest */
void    tile_drop_inventory(World *w, int x, int y, int z);     /* InventoryHelper.dropInventoryItems */
void    tile_set_custom_name(World *w, int x, int y, int z, const char *name);
ItemStack tile_jukebox_get_record(World *w, int x, int y, int z);  /* copy; empty if none / no tile */
void    tile_jukebox_set_record(World *w, int x, int y, int z, ItemStack record);
int     tile_shulker_animation_status(World *w, int x, int y, int z);   /* CLOSED,OPENING,OPENED,CLOSING; -1 no tile */
float   tile_shulker_progress(World *w, int x, int y, int z, float partial);
void    tile_shulker_on_harvested(World *w, int x, int y, int z, Entity *player);  /* setDestroyedByCreativePlayer + fillWithLoot */
int     tile_shulker_make_drop(World *w, int x, int y, int z, int block_id, ItemStack *out); /* -1 no tile, 0 no drop, 1 drop */
int     tile_bed_color(World *w, int x, int y, int z);            /* EnumDyeColor meta, -1 if no tile */
int     tile_skull_type(World *w, int x, int y, int z);           /* -1 if no tile */
Nbt    *tile_skull_owner(World *w, int x, int y, int z);          /* newly allocated GameProfile compound or NULL */
ItemStack tile_banner_item(World *w, int x, int y, int z);        /* TileEntityBanner.getItem; empty if no tile */
int     tile_sign_execute_command(World *w, int x, int y, int z, Entity *player); /* 0 if no tile */
int     tile_beacon_update(World *w, int x, int y, int z);        /* 0 if no tile */
int     tile_flower_pot_contents(World *w, int x, int y, int z, int *item_damage); /* item id, 0 empty, -1 no tile */
void    tile_flower_pot_set(World *w, int x, int y, int z, int item_id, int damage);
float   block_biome_temperature(World *w, int x, int y, int z);   /* blocks_liquids.c */

/* ------------------------------------------------------------------ exported */
void furnace_set_lit(World *w, int x, int y, int z, int lit);
void jukebox_insert_record(World *w, int x, int y, int z, BState s, const ItemStack *record);
void cauldron_fill_with_rain(World *w, int x, int y, int z);
int  bed_get_safe_exit_location(World *w, int x, int y, int z, int tries, int *ox, int *oy, int *oz);

enum { CAT_BLOCKS = 4 };
enum { P_SMOKE_NORMAL = 11, P_PORTAL = 24, P_ENCHANTMENT_TABLE = 25, P_FLAME = 26 };
enum { ID_BOOKSHELF = 47, ID_ENCHANTING_TABLE = 116, ID_BREWING_STAND = 117, ID_ENDER_CHEST = 130 };
enum {
    IT_SIGN = 323, IT_BUCKET = 325, IT_WATER_BUCKET = 326, IT_BED = 355, IT_POTION = 373, IT_GLASS_BOTTLE = 374,
    IT_BREWING_STAND = 379, IT_CAULDRON = 380, IT_FLOWER_POT = 390, IT_SKULL = 397, IT_BANNER = 425, IT_RECORD_13 = 2256,
    IT_LEATHER_HELMET = 298, IT_LEATHER_BOOTS = 301
};
enum { SHULKER_CLOSED, SHULKER_OPENING, SHULKER_OPENED, SHULKER_CLOSING };
enum { SLEEP_OK, SLEEP_NOT_POSSIBLE_HERE, SLEEP_NOT_POSSIBLE_NOW, SLEEP_TOO_FAR_AWAY, SLEEP_OTHER_PROBLEM, SLEEP_NOT_SAFE };
enum { PART_HEAD = 0, PART_FOOT = 1 };

static const Facing PLANE[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};

/* ------------------------------------------------------------------ local properties */
static const char *const V_BOOL[] = {"false", "true"};
static const char *const V_INT16[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15"};
static const char *const V_POT[] = {"empty", "rose", "blue_orchid", "allium", "houstonia", "red_tulip", "orange_tulip",
                                    "white_tulip", "pink_tulip", "oxeye_daisy", "dandelion", "oak_sapling", "spruce_sapling",
                                    "birch_sapling", "jungle_sapling", "acacia_sapling", "dark_oak_sapling", "mushroom_red",
                                    "mushroom_brown", "dead_bush", "fern", "cactus"};
static const Property PROP_BOTTLE[3] = {{"has_bottle_0", 2, V_BOOL}, {"has_bottle_1", 2, V_BOOL}, {"has_bottle_2", 2, V_BOOL}};
static const Property PROP_LEGACY_DATA = {"legacy_data", 16, V_INT16};
static const Property PROP_CONTENTS = {"contents", 22, V_POT};
enum { POT_EMPTY, POT_ROSE, POT_DANDELION = 10, POT_OAK_SAPLING = 11, POT_MUSHROOM_RED = 17, POT_MUSHROOM_BROWN,
       POT_DEAD_BUSH, POT_FERN, POT_CACTUS };

/* ------------------------------------------------------------------ small helpers */
#define A(x0, y0, z0, x1, y1, z1) {x0, y0, z0, x1, y1, z1}
static const AABB FULL = A(0, 0, 0, 1, 1, 1);

static int id_at(World *w, int x, int y, int z) { return BS_ID(world_get_state(w, x, y, z)); }
static int full_block(BState s) { const Block *b = bs_block(s); return b->cls->is_full_block(b, s); }
static int top_solid(BState s) { const Block *b = bs_block(s); return b->cls->is_top_solid(b, s); }
static Facing hfacing(BState s) { return hf_to_face(bs_get(s, &PROP_HFACING)); }
static BState with_hfacing(BState s, Facing f) { return bs_with(s, &PROP_HFACING, face_to_hf(f)); }
static int is_spectator(World *w) { return w->info.game_type == 3; }
/* EnumFacing.byIndex(meta) = VALUES[abs(meta % 6)] */
static Facing facing_by_index(int meta) { int i = meta % 6; return (Facing)(i < 0 ? -i : i); }

static const char *stack_display_name(const ItemStack *st) {
    if (!st || !st->tag) return NULL;
    Nbt *d = nbt_get(st->tag, "display");
    if (!d || d->type != TAG_COMPOUND) return NULL;
    Nbt *n = nbt_get(d, "Name");
    return n && n->type == TAG_STRING ? n->str : NULL;
}
static void apply_custom_name(World *w, int x, int y, int z, const ItemStack *st) {
    const char *name = stack_display_name(st);
    if (name) tile_set_custom_name(w, x, y, z, name);
}

static void nbt_remove(Nbt *parent, const char *name) {
    if (!parent) return;
    for (int i = 0; i < parent->count; i++) {
        if (!parent->children[i]->name || strcmp(parent->children[i]->name, name)) continue;
        nbt_free(parent->children[i]);
        memmove(parent->children + i, parent->children + i + 1, sizeof(Nbt *) * (size_t)(parent->count - i - 1));
        parent->count--;
        return;
    }
}

/* shared class entries */
static int no(const Block *b, BState s) { UNUSED(b, s); return 0; }
static int yes(const Block *b, BState s) { UNUSED(b, s); return 1; }
static RenderType render_animated(const Block *b, BState s) { UNUSED(b, s); return RENDER_ENTITYBLOCK_ANIMATED; }
static RenderType render_invisible(const Block *b, BState s) { UNUSED(b, s); return RENDER_INVISIBLE; }
static int no_model(const Block *b, BState s, char *file, int fl, char *variant, int vl) { UNUSED(b, s, file, fl, variant, vl); return 0; }
static int no_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) { UNUSED(b, s, w, x, y, z, out); return 0; }
static FaceShape shape_undefined(const Block *b, BState s, World *w, int x, int y, int z, Facing f) { UNUSED(b, s, w, x, y, z, f); return SHAPE_UNDEFINED; }
static int passable(const Block *b, World *w, int x, int y, int z) { UNUSED(b, w, x, y, z); return 1; }
static int no_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return -1; }
static int zero_quantity(const Block *b, BState s, int fortune, JRandom *r) { UNUSED(b, s, fortune, r); return 0; }
static int no_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return -1; }
static int comparator_from_tile(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s); return tile_comparator_output(w, x, y, z); }
/* BlockContainer.eventReceived */
static int container_event(const Block *b, BState s, World *w, int x, int y, int z, int id, int param) {
    UNUSED(b, s);
    return tile_receive_client_event(w, x, y, z, id, param);
}
/* BlockContainer.hasInvalidNeighbor */
static int has_invalid_neighbor(World *w, int x, int y, int z) {
    for (int i = 0; i < 4; i++)
        if (blk_material(world_get_state(w, x + FACE_DX[PLANE[i]], y, z + FACE_DZ[PLANE[i]])) == &MAT_CACTUS) return 1;
    return 0;
}
/* Block.canPlaceBlockAt */
static int base_can_place(World *w, int x, int y, int z) {
    const Block *here = bs_block(world_get_state(w, x, y, z));
    return here->cls->is_replaceable(here, w, x, y, z);
}
static BState facing6_from_meta(const Block *b, int meta) {
    Facing f = facing_by_index(meta);
    if (f == FACE_DOWN || f == FACE_UP) f = FACE_NORTH;
    return with_hfacing(b->default_state, f);
}
static int facing6_to_meta(const Block *b, BState s) { UNUSED(b); return (int)hfacing(s); }

/* ================================================================== BlockChest */
static const AABB CHEST_N = A(0.0625, 0.0, 0.0, 0.9375, 0.875, 0.9375), CHEST_S = A(0.0625, 0.0, 0.0625, 0.9375, 0.875, 1.0),
                  CHEST_W = A(0.0, 0.0, 0.0625, 0.9375, 0.875, 0.9375), CHEST_E = A(0.0625, 0.0, 0.0625, 1.0, 0.875, 0.9375),
                  CHEST_SINGLE = A(0.0625, 0.0, 0.0625, 0.9375, 0.875, 0.9375);

static AABB chest_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(s);
    if (id_at(w, x, y, z - 1) == b->id) return CHEST_N;
    if (id_at(w, x, y, z + 1) == b->id) return CHEST_S;
    if (id_at(w, x - 1, y, z) == b->id) return CHEST_W;
    if (id_at(w, x + 1, y, z) == b->id) return CHEST_E;
    return CHEST_SINGLE;
}

static BState chest_check_surrounding(const Block *b, World *w, int x, int y, int z, BState s) {
    if (w->is_remote) return s;
    BState n = world_get_state(w, x, y, z - 1), so = world_get_state(w, x, y, z + 1);
    BState we = world_get_state(w, x - 1, y, z), ea = world_get_state(w, x + 1, y, z);
    Facing f = hfacing(s);
    if (BS_ID(n) == b->id || BS_ID(so) == b->id) {
        int pz = BS_ID(n) == b->id ? z - 1 : z + 1;
        BState w2 = world_get_state(w, x - 1, y, pz), e2 = world_get_state(w, x + 1, y, pz);
        f = FACE_EAST;
        if (hfacing(BS_ID(n) == b->id ? n : so) == FACE_WEST) f = FACE_WEST;
        if ((full_block(we) || full_block(w2)) && !full_block(ea) && !full_block(e2)) f = FACE_EAST;
        if ((full_block(ea) || full_block(e2)) && !full_block(we) && !full_block(w2)) f = FACE_WEST;
    } else {
        int bn = full_block(n), bs = full_block(so);
        if (BS_ID(we) == b->id || BS_ID(ea) == b->id) {
            int px = BS_ID(we) == b->id ? x - 1 : x + 1;
            BState n2 = world_get_state(w, px, y, z - 1), s2 = world_get_state(w, px, y, z + 1);
            f = FACE_SOUTH;
            if (hfacing(BS_ID(we) == b->id ? we : ea) == FACE_NORTH) f = FACE_NORTH;
            if ((bn || full_block(n2)) && !bs && !full_block(s2)) f = FACE_SOUTH;
            if ((bs || full_block(s2)) && !bn && !full_block(n2)) f = FACE_NORTH;
        }
    }
    s = with_hfacing(s, f);
    world_set_state(w, x, y, z, s, SET_DEFAULT);
    return s;
}

static void chest_added(const Block *b, World *w, int x, int y, int z, BState s) {
    chest_check_surrounding(b, w, x, y, z, s);
    for (int i = 0; i < 4; i++) {
        int nx = x + FACE_DX[PLANE[i]], nz = z + FACE_DZ[PLANE[i]];
        BState ns = world_get_state(w, nx, y, nz);
        if (BS_ID(ns) == b->id) chest_check_surrounding(b, w, nx, y, nz, ns);
    }
}

static BState chest_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, face, hx, hy, hz, meta);
    return with_hfacing(b->default_state, entity_horizontal_facing(placer));
}

static void chest_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    Facing f = FACE_OPPOSITE[entity_horizontal_facing(placer)];
    s = with_hfacing(s, f);
    int bn = id_at(w, x, y, z - 1) == b->id, bs = id_at(w, x, y, z + 1) == b->id;
    int bw = id_at(w, x - 1, y, z) == b->id, be = id_at(w, x + 1, y, z) == b->id;
    int axis_x = f == FACE_WEST || f == FACE_EAST;
    if (bn || bs || bw || be) {
        if (axis_x && (bn || bs)) {
            world_set_state(w, x, y, bn ? z - 1 : z + 1, s, SET_DEFAULT);
            world_set_state(w, x, y, z, s, SET_DEFAULT);
        } else if (!axis_x && (bw || be)) {
            world_set_state(w, bw ? x - 1 : x + 1, y, z, s, SET_DEFAULT);
            world_set_state(w, x, y, z, s, SET_DEFAULT);
        }
    } else {
        world_set_state(w, x, y, z, s, SET_DEFAULT);
    }
    apply_custom_name(w, x, y, z, st);
}

static int chest_is_double(const Block *b, World *w, int x, int y, int z) {
    if (id_at(w, x, y, z) != b->id) return 0;
    for (int i = 0; i < 4; i++) if (id_at(w, x + FACE_DX[PLANE[i]], y, z + FACE_DZ[PLANE[i]]) == b->id) return 1;
    return 0;
}

static int chest_can_place(const Block *b, World *w, int x, int y, int z) {
    static const int off[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};  /* west, east, north, south */
    int n = 0;
    for (int i = 0; i < 4; i++) {
        int nx = x + off[i][0], nz = z + off[i][1];
        if (id_at(w, nx, y, nz) != b->id) continue;
        if (chest_is_double(b, w, nx, y, nz)) return 0;
        n++;
    }
    return n <= 1;
}

/* BlockChest.isBlocked = isBelowSolidBlock || isOcelotSittingOnChest */
static int sitting_ocelot(Entity *e, void *ctx) {
    UNUSED(ctx);
    return entity_is_type(e, "ocelot") && entity_get_int(e, "cat.sitting", 0);
}
static int chest_blocked(World *w, int x, int y, int z) {
    if (blk_is_normal_cube(world_get_state(w, x, y + 1, z))) return 1;
    Entity *list[4];
    return world_entities_in_aabb(w, NULL, aabb(x, y + 1, z, x + 1.0, y + 2.0, z + 1.0), sitting_ocelot, NULL, list, 4) > 0;
}

/* getContainer(..., false) != null */
static int chest_container_available(const Block *b, World *w, int x, int y, int z) {
    if (chest_blocked(w, x, y, z)) return 0;
    for (int i = 0; i < 4; i++) {
        int nx = x + FACE_DX[PLANE[i]], nz = z + FACE_DZ[PLANE[i]];
        if (id_at(w, nx, y, nz) == b->id && chest_blocked(w, nx, y, nz)) return 0;
    }
    return 1;
}

static void chest_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(s);
    tile_drop_inventory(w, x, y, z);
    world_update_comparator_output(w, x, y, z, b);
}

static int chest_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(s, hand, f, hx, hy, hz);
    if (w->is_remote) return 1;
    if (chest_container_available(b, w, x, y, z) && tile_try_open(w, x, y, z, p)) player_open_container(p, w, x, y, z, GUI_CHEST);
    return 1;
}

/* PlayerInteractionManager.processRightClickBlock, GameType.SPECTATOR branch (integrated server). Only tile entities
 * that are ILockableContainer (every TileEntityLockable: chest, trapped chest, furnace, brewing stand, beacon,
 * dispenser, dropper, hopper, shulker box) open, through EntityPlayerMP.displayGUIChest: a chest resolves
 * BlockChest.getLockableContainer (getContainer(.., false): null when blocked -> PASS); an ILootContainer whose loot
 * table is still pending shows "container.spectatorCantOpen" in red on the action bar (an InventoryLargeChest is not
 * an ILootContainer, so a double chest opens and rolls its loot); locks do not apply to spectators. No stat, no
 * sound and no lid animation (TileEntityChest / TileEntityShulkerBox.openInventory skip spectators). Returns 1 for
 * EnumActionResult.SUCCESS, 0 for PASS. */
Nbt *tile_get(World *w, int x, int y, int z);
const char *i18n(const char *key);
int block_spectator_open_container(World *w, int x, int y, int z, Entity *player) {
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return 0;
    const char *id = nbt_string(t, "id", "");
    if (!strncmp(id, "minecraft:", 10)) id += 10;
    static const struct { const char *id; int kind; int loot; } K[] = {
        {"chest", GUI_CHEST, 1},         {"furnace", GUI_FURNACE, 0}, {"brewing_stand", GUI_BREWING_STAND, 0},
        {"beacon", GUI_BEACON, 0},       {"hopper", GUI_HOPPER, 1},   {"dispenser", GUI_DISPENSER, 1},
        {"dropper", GUI_DISPENSER, 1},   {"shulker_box", GUI_SHULKER_BOX, 1}};
    int k = -1;
    for (int i = 0; i < (int)(sizeof K / sizeof K[0]); i++) if (!strcmp(id, K[i].id)) { k = i; break; }
    if (k < 0) return 0;
    const Block *b = bs_block(world_get_state(w, x, y, z));
    int large = 0;
    if (K[k].kind == GUI_CHEST && (b->id == ID_CHEST || b->id == ID_TRAPPED_CHEST)) {
        if (!chest_container_available(b, w, x, y, z)) return 0;
        large = chest_is_double(b, w, x, y, z);
    }
    if (K[k].loot && !large && nbt_get(t, "LootTable")) {
        /* sendStatusMessage(.., true): the action bar, "container.spectatorCantOpen" in red (see mobs_misc.c) */
        player_send_status_key(player, "container.spectatorCantOpen", "red", 1);
        return 1;
    }
    if (tile_try_open(w, x, y, z, player)) player_open_container(player, w, x, y, z, K[k].kind);
    return 1;
}

static int chest_provides_power(const Block *b, BState s) { UNUSED(s); return b->id == ID_TRAPPED_CHEST; }
static int chest_weak_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(side);
    if (!b->cls->can_provide_power(b, s)) return 0;
    return clampi(tile_chest_viewers(w, x, y, z), 0, 15);
}
static int chest_strong_power(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_UP ? b->cls->weak_power(b, s, w, x, y, z, side) : 0;
}
static int chest_comparator(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(s);
    return chest_container_available(b, w, x, y, z) ? tile_comparator_output(w, x, y, z) : 0;
}

static const BlockClass CHEST = {
    .java_name = "BlockChest",
    .state_from_meta = facing6_from_meta,
    .meta_from_state = facing6_to_meta,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .render_type = render_animated,
    .bounding_box = chest_bb,
    .face_shape = shape_undefined,
    .model_location = no_model,
    .can_place_at = chest_can_place,
    .state_for_placement = chest_placement,
    .on_placed_by = chest_placed_by,
    .on_activated = chest_activated,
    .on_block_added = chest_added,
    .break_block = chest_break,
    .weak_power = chest_weak_power,
    .strong_power = chest_strong_power,
    .can_provide_power = chest_provides_power,
    .event_received = container_event,
    .has_comparator_output = yes,
    .comparator_output = chest_comparator,
};

/* ================================================================== BlockEnderChest */
static AABB ender_chest_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return CHEST_SINGLE; }
static int obsidian_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ID_OBSIDIAN; }
static int eight(const Block *b, BState s, int fortune, JRandom *r) { UNUSED(b, s, fortune, r); return 8; }
static BState opposite_facing_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, face, hx, hy, hz, meta);
    return with_hfacing(b->default_state, FACE_OPPOSITE[entity_horizontal_facing(placer)]);
}
static void ender_chest_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(b, st);
    world_set_state(w, x, y, z, with_hfacing(s, FACE_OPPOSITE[entity_horizontal_facing(placer)]), SET_SEND_TO_CLIENT);
}
static int ender_chest_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, hand, f, hx, hy, hz);
    if (blk_is_normal_cube(world_get_state(w, x, y + 1, z)) || w->is_remote) return 1;
    player_open_container(p, w, x, y, z, GUI_ENDER_CHEST);
    return 1;
}
static void ender_chest_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(b, s);
    for (int i = 0; i < 3; i++) {
        int n = jr_next_int_n(r, 2) * 2 - 1;
        int n2 = jr_next_int_n(r, 2) * 2 - 1;
        double d = x + 0.5 + 0.25 * (double)n;
        double d2 = (float)y + jr_next_float(r);
        double d3 = z + 0.5 + 0.25 * (double)n2;
        double d4 = jr_next_float(r) * (float)n;
        double d5 = ((double)jr_next_float(r) - 0.5) * 0.125;
        double d6 = jr_next_float(r) * (float)n2;
        world_spawn_particle(w, P_PORTAL, d, d2, d3, d4, d5, d6, 0);
    }
}

static const BlockClass ENDER_CHEST = {
    .java_name = "BlockEnderChest",
    .state_from_meta = facing6_from_meta,
    .meta_from_state = facing6_to_meta,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .render_type = render_animated,
    .bounding_box = ender_chest_bb,
    .face_shape = shape_undefined,
    .model_location = no_model,
    .state_for_placement = opposite_facing_placement,
    .on_placed_by = ender_chest_placed_by,
    .on_activated = ender_chest_activated,
    .random_display_tick = ender_chest_display_tick,
    .item_dropped = obsidian_item,
    .quantity_dropped = eight,
    .event_received = container_event,
};

/* ================================================================== BlockWorkbench */
static int workbench_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, hand, f, hx, hy, hz);
    if (w->is_remote) return 1;
    player_open_container(p, w, x, y, z, GUI_CRAFTING_TABLE);
    return 1;
}
static const BlockClass WORKBENCH = {.java_name = "BlockWorkbench", .on_activated = workbench_activated};

/* ================================================================== BlockFurnace */
static __thread int furnace_keep_inventory;   /* per thread: the client and the integrated server run this at once */

static void furnace_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    if (w->is_remote) return;
    int n = full_block(world_get_state(w, x, y, z - 1)), so = full_block(world_get_state(w, x, y, z + 1));
    int we = full_block(world_get_state(w, x - 1, y, z)), ea = full_block(world_get_state(w, x + 1, y, z));
    Facing f = hfacing(s);
    if (f == FACE_NORTH && n && !so) f = FACE_SOUTH;
    else if (f == FACE_SOUTH && so && !n) f = FACE_NORTH;
    else if (f == FACE_WEST && we && !ea) f = FACE_EAST;
    else if (f == FACE_EAST && ea && !we) f = FACE_WEST;
    world_set_state(w, x, y, z, with_hfacing(s, f), SET_SEND_TO_CLIENT);
}

static void furnace_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (b->id != ID_LIT_FURNACE) return;
    Facing f = hfacing(s);
    double d = x + 0.5;
    double d2 = y + jr_next_double(r) * 6.0 / 16.0;
    double d3 = z + 0.5;
    double d5 = jr_next_double(r) * 0.6 - 0.3;
    if (jr_next_double(r) < 0.1) world_play_sound(w, NULL, x + 0.5, y, z + 0.5, "block.furnace.fire_crackle", CAT_BLOCKS, 1.0f, 1.0f);
    double px = d, pz = d3;
    switch (f) {
    case FACE_WEST: px = d - 0.52; pz = d3 + d5; break;
    case FACE_EAST: px = d + 0.52; pz = d3 + d5; break;
    case FACE_NORTH: px = d + d5; pz = d3 - 0.52; break;
    case FACE_SOUTH: px = d + d5; pz = d3 + 0.52; break;
    default: return;
    }
    world_spawn_particle(w, P_SMOKE_NORMAL, px, d2, pz, 0, 0, 0, 0);
    world_spawn_particle(w, P_FLAME, px, d2, pz, 0, 0, 0, 0);
}

static int furnace_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, hand, f, hx, hy, hz);
    if (w->is_remote) return 1;
    if (tile_try_open(w, x, y, z, p)) player_open_container(p, w, x, y, z, GUI_FURNACE);
    return 1;
}

/* BlockFurnace.setState; the tile entity itself must be kept alive by the caller (tile side). */
void furnace_set_lit(World *w, int x, int y, int z, int lit) {
    BState s = world_get_state(w, x, y, z);
    BState ns = with_hfacing(block_by_id(lit ? ID_LIT_FURNACE : ID_FURNACE)->default_state, hfacing(s));
    furnace_keep_inventory = 1;
    world_set_state(w, x, y, z, ns, SET_DEFAULT);
    world_set_state(w, x, y, z, ns, SET_DEFAULT);
    furnace_keep_inventory = 0;
}

static void furnace_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(b);
    world_set_state(w, x, y, z, with_hfacing(s, FACE_OPPOSITE[entity_horizontal_facing(placer)]), SET_SEND_TO_CLIENT);
    apply_custom_name(w, x, y, z, st);
}

static void furnace_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(s);
    if (furnace_keep_inventory) return;
    tile_drop_inventory(w, x, y, z);
    world_update_comparator_output(w, x, y, z, b);
}

static int furnace_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return ID_FURNACE; }
static int furnace_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return ID_FURNACE; }

static const BlockClass FURNACE = {
    .java_name = "BlockFurnace",
    .state_from_meta = facing6_from_meta,
    .meta_from_state = facing6_to_meta,
    .state_for_placement = opposite_facing_placement,
    .on_placed_by = furnace_placed_by,
    .on_activated = furnace_activated,
    .on_block_added = furnace_added,
    .break_block = furnace_break,
    .random_display_tick = furnace_display_tick,
    .item_dropped = furnace_item,
    .pick_item = furnace_pick,
    .event_received = container_event,
    .has_comparator_output = yes,
    .comparator_output = comparator_from_tile,
};

/* ================================================================== BlockJukebox */
static void jukebox_drop_record(World *w, int x, int y, int z) {
    if (w->is_remote) return;
    ItemStack rec = tile_jukebox_get_record(w, x, y, z);
    if (stack_empty(&rec)) return;
    world_play_event(w, NULL, 1010, x, y, z, 0);
    tile_jukebox_set_record(w, x, y, z, stack_make(0, 0, 0));
    double d = (double)(jr_next_float(&w->rand) * 0.7f) + (double)0.15f;
    double d2 = (double)(jr_next_float(&w->rand) * 0.7f) + 0.06000000238418579 + 0.6;
    double d3 = (double)(jr_next_float(&w->rand) * 0.7f) + (double)0.15f;
    world_spawn_item(w, x + d, y + d2, z + d3, rec);
}

void jukebox_insert_record(World *w, int x, int y, int z, BState s, const ItemStack *record) {
    tile_jukebox_set_record(w, x, y, z, stack_copy(record));
    world_set_state(w, x, y, z, bs_with(s, &PROP_HAS_RECORD, 1), SET_SEND_TO_CLIENT);
}

static int jukebox_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, p, hand, f, hx, hy, hz);
    if (bs_get(s, &PROP_HAS_RECORD) != 1) return 0;
    jukebox_drop_record(w, x, y, z);
    world_set_state(w, x, y, z, bs_with(s, &PROP_HAS_RECORD, 0), SET_SEND_TO_CLIENT);
    return 1;
}
static void jukebox_break(const Block *b, World *w, int x, int y, int z, BState s) { UNUSED(b, s); jukebox_drop_record(w, x, y, z); }
static int jukebox_comparator(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, s);
    ItemStack rec = tile_jukebox_get_record(w, x, y, z);
    int out = stack_empty(&rec) ? 0 : rec.id + 1 - IT_RECORD_13;
    stack_free(&rec);
    return out;
}
static BState jukebox_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_HAS_RECORD, meta > 0); }
static int jukebox_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_HAS_RECORD) == 1 ? 1 : 0; }
static int jukebox_model(const Block *b, BState s, char *file, int fl, char *variant, int vl) {
    static const Property *const ignore[] = {&PROP_HAS_RECORD, NULL};
    snprintf(file, (size_t)fl, "%s", b->name);
    block_property_string(s, ignore, variant, vl);
    return 1;
}

static const BlockClass JUKEBOX = {
    .java_name = "BlockJukebox",
    .state_from_meta = jukebox_from_meta,
    .meta_from_state = jukebox_to_meta,
    .model_location = jukebox_model,
    .on_activated = jukebox_activated,
    .break_block = jukebox_break,
    .event_received = container_event,
    .has_comparator_output = yes,
    .comparator_output = jukebox_comparator,
};

/* ================================================================== BlockMobSpawner */
static const BlockClass MOB_SPAWNER = {
    .java_name = "BlockMobSpawner",
    .is_opaque_cube = no,
    .item_dropped = no_item,
    .quantity_dropped = zero_quantity,
    .pick_item = no_pick,
    .event_received = container_event,
};

/* ================================================================== BlockEnchantmentTable */
static AABB enchanting_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return aabb(0, 0, 0, 1, 0.75, 1); }
static void enchanting_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(b, s);
    for (int i = -2; i <= 2; i++) {
        for (int j = -2; j <= 2; j++) {
            if (i > -2 && i < 2 && j == -1) j = 2;
            if (jr_next_int_n(r, 16) != 0) continue;
            for (int k = 0; k <= 1; k++) {
                if (id_at(w, x + i, y + k, z + j) != ID_BOOKSHELF) continue;
                if (!world_is_air(w, x + i / 2, y, z + j / 2)) break;
                double vx = (double)((float)i + jr_next_float(r)) - 0.5;
                double vy = (double)((float)k - jr_next_float(r) - 1.0f);
                double vz = (double)((float)j + jr_next_float(r)) - 0.5;
                world_spawn_particle(w, P_ENCHANTMENT_TABLE, x + 0.5, y + 2.0, z + 0.5, vx, vy, vz, 0);
            }
        }
    }
}
static int enchanting_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, hand, f, hx, hy, hz);
    if (w->is_remote) return 1;
    player_open_container(p, w, x, y, z, GUI_ENCHANTING_TABLE);
    return 1;
}
static void named_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *st) {
    UNUSED(b, s, placer);
    apply_custom_name(w, x, y, z, st);
}
static FaceShape shape_solid_bottom(const Block *b, BState s, World *w, int x, int y, int z, Facing f) {
    UNUSED(b, s, w, x, y, z);
    return f == FACE_DOWN ? SHAPE_SOLID : SHAPE_UNDEFINED;
}

static const BlockClass ENCHANTING_TABLE = {
    .java_name = "BlockEnchantmentTable",
    .is_opaque_cube = no,
    .is_full_cube = no,
    .bounding_box = enchanting_bb,
    .face_shape = shape_solid_bottom,
    .on_placed_by = named_placed_by,
    .on_activated = enchanting_activated,
    .random_display_tick = enchanting_display_tick,
    .event_received = container_event,
};

/* ================================================================== BlockBrewingStand */
static const AABB BREWING_BASE = A(0.0, 0.0, 0.0, 1.0, 0.125, 1.0), BREWING_STICK = A(0.4375, 0.0, 0.4375, 0.5625, 0.875, 0.5625);

static AABB brewing_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return BREWING_BASE; }
static void brewing_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    UNUSED(b, s, w);
    block_add_box_if_intersects(x, y, z, mask, out, BREWING_STICK);
    block_add_box_if_intersects(x, y, z, mask, out, BREWING_BASE);
}
static int brewing_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, hand, f, hx, hy, hz);
    if (w->is_remote) return 1;
    if (tile_try_open(w, x, y, z, p)) player_open_container(p, w, x, y, z, GUI_BREWING_STAND);
    return 1;
}
static void brewing_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    UNUSED(b, s);
    double d = (float)x + 0.4f + jr_next_float(r) * 0.2f;
    double d2 = (float)y + 0.7f + jr_next_float(r) * 0.3f;
    double d3 = (float)z + 0.4f + jr_next_float(r) * 0.2f;
    world_spawn_particle(w, P_SMOKE_NORMAL, d, d2, d3, 0, 0, 0, 0);
}
static void brewing_break(const Block *b, World *w, int x, int y, int z, BState s) { UNUSED(b, s); tile_drop_inventory(w, x, y, z); }
static int brewing_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return IT_BREWING_STAND; }
static int brewing_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return IT_BREWING_STAND; }
static BState brewing_from_meta(const Block *b, int meta) {
    BState s = b->default_state;
    for (int i = 0; i < 3; i++) s = bs_with(s, &PROP_BOTTLE[i], (meta & 1 << i) > 0);
    return s;
}
static int brewing_to_meta(const Block *b, BState s) {
    UNUSED(b);
    int n = 0;
    for (int i = 0; i < 3; i++) if (bs_get(s, &PROP_BOTTLE[i]) == 1) n |= 1 << i;
    return n;
}

static const BlockClass BREWING_STAND = {
    .java_name = "BlockBrewingStand",
    .state_from_meta = brewing_from_meta,
    .meta_from_state = brewing_to_meta,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .bounding_box = brewing_bb,
    .add_collision_boxes = brewing_boxes,
    .face_shape = shape_undefined,
    .on_placed_by = named_placed_by,
    .on_activated = brewing_activated,
    .break_block = brewing_break,
    .random_display_tick = brewing_display_tick,
    .item_dropped = brewing_item,
    .pick_item = brewing_pick,
    .event_received = container_event,
    .has_comparator_output = yes,
    .comparator_output = comparator_from_tile,
};

/* ================================================================== BlockCauldron */
static const AABB CAULDRON_LEGS = A(0.0, 0.0, 0.0, 1.0, 0.3125, 1.0), CAULDRON_N = A(0.0, 0.0, 0.0, 1.0, 1.0, 0.125),
                  CAULDRON_S = A(0.0, 0.0, 0.875, 1.0, 1.0, 1.0), CAULDRON_E = A(0.875, 0.0, 0.0, 1.0, 1.0, 1.0),
                  CAULDRON_W = A(0.0, 0.0, 0.0, 0.125, 1.0, 1.0);

static void cauldron_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    UNUSED(b, s, w);
    block_add_box_if_intersects(x, y, z, mask, out, CAULDRON_LEGS);
    block_add_box_if_intersects(x, y, z, mask, out, CAULDRON_W);
    block_add_box_if_intersects(x, y, z, mask, out, CAULDRON_N);
    block_add_box_if_intersects(x, y, z, mask, out, CAULDRON_E);
    block_add_box_if_intersects(x, y, z, mask, out, CAULDRON_S);
}

static void cauldron_set_level(const Block *b, World *w, int x, int y, int z, BState s, int level) {
    world_set_state(w, x, y, z, bs_with(s, &PROP_LEVEL3, clampi(level, 0, 3)), SET_SEND_TO_CLIENT);
    world_update_comparator_output(w, x, y, z, b);
}

static void cauldron_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) {
    int n = bs_get(s, &PROP_LEVEL3);
    float f = (float)y + (6.0f + (float)(3 * n)) / 16.0f;
    int burning = !e->isImmuneToFire && e->fire > 0;
    if (!w->is_remote && burning && n > 0 && e->bb.minY <= (double)f) {
        e->fire = 0;
        cauldron_set_level(b, w, x, y, z, s, n - 1);
    }
}

static void give_or_drop(Entity *p, int hand, ItemStack *held, ItemStack st) {
    if (stack_empty(held)) player_set_held_item(p, hand, st);
    else if (!player_add_item_to_inventory(p, &st)) player_drop_item(p, st);
}

static int is_water_potion(const ItemStack *st) {
    const char *name = st->tag ? nbt_string(st->tag, "Potion", "") : "";
    return !strcmp(name, "water") || !strcmp(name, "minecraft:water");
}

static int banner_patterns(const ItemStack *st) {
    Nbt *bet = st->tag ? nbt_get(st->tag, "BlockEntityTag") : NULL;
    Nbt *pat = bet && bet->type == TAG_COMPOUND ? nbt_get(bet, "Patterns") : NULL;
    return pat && pat->type == TAG_LIST ? pat->count : 0;
}

static void banner_remove_last_pattern(ItemStack *st) {  /* TileEntityBanner.removeBannerData */
    Nbt *bet = st->tag ? nbt_get(st->tag, "BlockEntityTag") : NULL;
    Nbt *pat = bet && bet->type == TAG_COMPOUND ? nbt_get(bet, "Patterns") : NULL;
    if (!pat || pat->type != TAG_LIST || pat->count == 0) return;
    nbt_free(pat->children[--pat->count]);
    if (pat->count) return;
    nbt_remove(st->tag, "BlockEntityTag");
    if (st->tag->count == 0) {
        nbt_free(st->tag);
        st->tag = NULL;
    }
}

void stat_add(struct Player *p, const char *name, int amount);   /* stats.c: EntityPlayer.addStat */
static void block_stat(Entity *e, const char *name) { if (e && e->kind == ENT_PLAYER && e->player) stat_add(e->player, name, 1); }

static int cauldron_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(f, hx, hy, hz);
    ItemStack *st = player_held_item(p, hand);
    if (stack_empty(st)) return 1;
    int n = bs_get(s, &PROP_LEVEL3), item = st->id, creative = entity_is_creative(p);
    double sx = x + 0.5, sy = y + 0.5, sz = z + 0.5;
    if (item == IT_WATER_BUCKET) {
        if (n < 3 && !w->is_remote) {
            if (!creative) player_set_held_item(p, hand, stack_make(IT_BUCKET, 1, 0));
            block_stat(p, "stat.cauldronFilled");
            cauldron_set_level(b, w, x, y, z, s, 3);
            world_play_sound(w, NULL, sx, sy, sz, "item.bucket.empty", CAT_BLOCKS, 1.0f, 1.0f);
        }
        return 1;
    }
    if (item == IT_BUCKET) {
        if (n == 3 && !w->is_remote) {
            if (!creative) {
                st->count--;
                give_or_drop(p, hand, st, stack_make(IT_WATER_BUCKET, 1, 0));
            }
            block_stat(p, "stat.cauldronUsed");
            cauldron_set_level(b, w, x, y, z, s, 0);
            world_play_sound(w, NULL, sx, sy, sz, "item.bucket.fill", CAT_BLOCKS, 1.0f, 1.0f);
        }
        return 1;
    }
    if (item == IT_GLASS_BOTTLE) {
        if (n > 0 && !w->is_remote) {
            if (!creative) {
                ItemStack potion = stack_make(IT_POTION, 1, 0);
                potion.tag = nbt_new(TAG_COMPOUND, "");
                nbt_set_string(potion.tag, "Potion", "minecraft:water");
                block_stat(p, "stat.cauldronUsed");
                st->count--;
                give_or_drop(p, hand, st, potion);
            }
            world_play_sound(w, NULL, sx, sy, sz, "item.bottle.fill", CAT_BLOCKS, 1.0f, 1.0f);
            cauldron_set_level(b, w, x, y, z, s, n - 1);
        }
        return 1;
    }
    if (item == IT_POTION && is_water_potion(st)) {
        if (n < 3 && !w->is_remote) {
            if (!creative) {
                block_stat(p, "stat.cauldronUsed");
                player_set_held_item(p, hand, stack_make(IT_GLASS_BOTTLE, 1, 0));
            }
            world_play_sound(w, NULL, sx, sy, sz, "item.bottle.empty", CAT_BLOCKS, 1.0f, 1.0f);
            cauldron_set_level(b, w, x, y, z, s, n + 1);
        }
        return 1;
    }
    if (n > 0 && item >= IT_LEATHER_HELMET && item <= IT_LEATHER_BOOTS && !w->is_remote) {
        Nbt *display = st->tag ? nbt_get(st->tag, "display") : NULL;
        Nbt *color = display && display->type == TAG_COMPOUND ? nbt_get(display, "color") : NULL;
        if (color && color->type == TAG_INT) {   /* ItemArmor.hasColor */
            nbt_remove(display, "color");
            cauldron_set_level(b, w, x, y, z, s, n - 1);
            block_stat(p, "stat.armorCleaned");
            return 1;
        }
    }
    if (n > 0 && item == IT_BANNER) {
        if (banner_patterns(st) > 0 && !w->is_remote) {
            ItemStack copy = stack_copy(st);
            copy.count = 1;
            banner_remove_last_pattern(&copy);
            block_stat(p, "stat.bannerCleaned");
            if (!creative) {
                st->count--;
                cauldron_set_level(b, w, x, y, z, s, n - 1);
            }
            give_or_drop(p, hand, st, copy);
        }
        return 1;
    }
    return 0;
}

/* BlockCauldron.fillWithRain */
void cauldron_fill_with_rain(World *w, int x, int y, int z) {
    if (jr_next_int_n(&w->rand, 20) != 1) return;
    if (block_biome_temperature(w, x, y, z) < 0.15f) return;
    BState s = world_get_state(w, x, y, z);
    if (bs_get(s, &PROP_LEVEL3) < 3) world_set_state(w, x, y, z, bs_cycle(s, &PROP_LEVEL3), SET_SEND_TO_CLIENT);
}

static int cauldron_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return IT_CAULDRON; }
static int cauldron_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return IT_CAULDRON; }
static int cauldron_comparator(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, w, x, y, z); return bs_get(s, &PROP_LEVEL3); }
static BState cauldron_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_LEVEL3, meta); }
static int cauldron_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_LEVEL3); }
static FaceShape cauldron_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing f) {
    UNUSED(b, s, w, x, y, z);
    return f == FACE_UP ? SHAPE_BOWL : f == FACE_DOWN ? SHAPE_UNDEFINED : SHAPE_SOLID;
}

static const BlockClass CAULDRON = {
    .java_name = "BlockCauldron",
    .state_from_meta = cauldron_from_meta,
    .meta_from_state = cauldron_to_meta,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .add_collision_boxes = cauldron_boxes,
    .face_shape = cauldron_shape,
    .is_passable = passable,
    .on_activated = cauldron_activated,
    .on_entity_collision = cauldron_collision,
    .item_dropped = cauldron_item,
    .pick_item = cauldron_pick,
    .has_comparator_output = yes,
    .comparator_output = cauldron_comparator,
};

/* ================================================================== BlockBeacon */
static int beacon_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, hand, f, hx, hy, hz);
    if (w->is_remote) return 1;
    if (tile_try_open(w, x, y, z, p)) player_open_container(p, w, x, y, z, GUI_BEACON);
    return 1;
}
static void beacon_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(s, from, fx, fy, fz);
    if (tile_beacon_update(w, x, y, z)) world_add_block_event(w, x, y, z, b, 1, 0);
}

static const BlockClass BEACON = {
    .java_name = "BlockBeacon",
    .is_opaque_cube = no,
    .is_full_cube = no,
    .on_placed_by = named_placed_by,
    .on_activated = beacon_activated,
    .neighbor_changed = beacon_neighbor,
    .event_received = container_event,
};

/* ================================================================== BlockShulkerBox */
static AABB aabb_contract(AABB b, double x, double y, double z) {
    if (x < 0.0) b.minX -= x; else if (x > 0.0) b.maxX -= x;
    if (y < 0.0) b.minY -= y; else if (y > 0.0) b.maxY -= y;
    if (z < 0.0) b.minZ -= z; else if (z > 0.0) b.maxZ -= z;
    return b;
}

static int shulker_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, hand, f, hx, hy, hz);
    if (w->is_remote || is_spectator(w)) return 1;
    int status = tile_shulker_animation_status(w, x, y, z);
    if (status < 0) return 0;
    int open = 1;
    if (status == SHULKER_CLOSED) {
        Facing fc = (Facing)bs_get(s, &PROP_FACING);
        AABB box = aabb_expand(FULL, 0.5f * (float)FACE_DX[fc], 0.5f * (float)FACE_DY[fc], 0.5f * (float)FACE_DZ[fc]);
        box = aabb_contract(box, FACE_DX[fc], FACE_DY[fc], FACE_DZ[fc]);
        open = !world_collides_with_any(w, NULL, aabb_offset(box, x + FACE_DX[fc], y + FACE_DY[fc], z + FACE_DZ[fc]));
    }
    if (open && tile_try_open(w, x, y, z, p)) player_open_container(p, w, x, y, z, GUI_SHULKER_BOX);
    return 1;
}

static BState shulker_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, hx, hy, hz, meta, placer);
    return bs_with(b->default_state, &PROP_FACING, face);
}
static BState shulker_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_FACING, facing_by_index(meta)); }
static int shulker_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING); }
static void shulker_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *p) {
    UNUSED(b, s);
    tile_shulker_on_harvested(w, x, y, z, p);
}
static void shulker_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(s);
    ItemStack st;
    int r = tile_shulker_make_drop(w, x, y, z, b->id, &st);
    if (r < 0) return;
    if (r > 0) block_spawn_as_entity(w, x, y, z, st);
    world_update_comparator_output(w, x, y, z, b);
}
static AABB shulker_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b);
    if (tile_shulker_animation_status(w, x, y, z) < 0) return FULL;
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    float p = tile_shulker_progress(w, x, y, z, 1.0f);
    return aabb_expand(FULL, 0.5f * p * (float)FACE_DX[f], 0.5f * p * (float)FACE_DY[f], 0.5f * p * (float)FACE_DZ[f]);
}
static FaceShape shulker_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    UNUSED(b);
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    int status = tile_shulker_animation_status(w, x, y, z);
    if (status == SHULKER_CLOSED || (status == SHULKER_OPENED && (f == FACE_OPPOSITE[side] || f == side))) return SHAPE_SOLID;
    return SHAPE_UNDEFINED;
}

static const BlockClass SHULKER_BOX = {
    .java_name = "BlockShulkerBox",
    .state_from_meta = shulker_from_meta,
    .meta_from_state = shulker_to_meta,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .render_type = render_animated,
    .bounding_box = shulker_bb,
    .face_shape = shulker_shape,
    .model_location = no_model,
    .state_for_placement = shulker_placement,
    .on_placed_by = named_placed_by,
    .on_activated = shulker_activated,
    .on_harvested = shulker_harvested,
    .break_block = shulker_break,
    .item_dropped = no_item,
    .event_received = container_event,
    .has_comparator_output = yes,
    .comparator_output = comparator_from_tile,
};

/* ================================================================== BlockBed */
static AABB bed_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return aabb(0, 0, 0, 1, 0.5625, 1); }
static int bed_color_or_red(World *w, int x, int y, int z) { int c = tile_bed_color(w, x, y, z); return c < 0 ? 14 : c; }

static int bed_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing face, float hx, float hy, float hz) {
    UNUSED(hand, face, hx, hy, hz);
    if (w->is_remote) return 1;
    if (bs_get(s, &PROP_BED_PART) != PART_HEAD) {
        Facing f = hfacing(s);
        x += FACE_DX[f];
        z += FACE_DZ[f];
        s = world_get_state(w, x, y, z);
        if (BS_ID(s) != b->id) return 1;
    }
    if (w->dimension != 0 || world_get_biome(w, x, z) == 8) {   /* !canRespawnHere || Biomes.HELL */
        world_set_air(w, x, y, z);
        Facing o = FACE_OPPOSITE[hfacing(s)];
        if (id_at(w, x + FACE_DX[o], y, z + FACE_DZ[o]) == b->id) world_set_air(w, x + FACE_DX[o], y, z + FACE_DZ[o]);
        world_new_explosion(w, NULL, x + 0.5, y + 0.5, z + 0.5, 5.0f, 1, 1);
        return 1;
    }
    if (bs_get(s, &PROP_OCCUPIED) == 1) {
        if (!world_player_in_bed(w, x, y, z)) {
            s = bs_with(s, &PROP_OCCUPIED, 0);
            world_set_state(w, x, y, z, s, SET_NO_RERENDER);
        } else {
            player_send_status_key(p, "tile.bed.occupied", NULL, 1);
            return 1;
        }
    }
    int r = player_try_sleep(p, x, y, z);
    if (r == SLEEP_OK) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_OCCUPIED, 1), SET_NO_RERENDER);
        return 1;
    }
    if (r == SLEEP_NOT_POSSIBLE_NOW) player_send_status_key(p, "tile.bed.noSleep", NULL, 1);
    else if (r == SLEEP_NOT_SAFE) player_send_status_key(p, "tile.bed.notSafe", NULL, 1);
    else if (r == SLEEP_TOO_FAR_AWAY) player_send_status_key(p, "tile.bed.tooFarAway", NULL, 1);
    return 1;
}

static void bed_fallen_upon(const Block *b, World *w, int x, int y, int z, Entity *e, float dist) {
    UNUSED(b, w, x, y, z);
    entity_fall(e, dist * 0.5f, 1.0f);
}

static void bed_landed(const Block *b, World *w, Entity *e) {
    UNUSED(b, w);
    if (entity_is_sneaking(e)) {
        entity_set_motion_y(e, 0.0);
    } else if (e->motionY < 0.0) {
        e->motionY = -e->motionY * (double)0.66f;
        if (e->kind != ENT_PLAYER && e->kind != ENT_OTHER) e->motionY *= 0.8;   /* !(entity instanceof EntityLivingBase) */
    }
}

/* BlockBed.harvestBlock receives the TileEntityBed captured before the block was removed; world code removes the
 * tile first, so onBlockHarvested remembers the colour of the head being broken. */
static struct { World *w; int x, y, z, color; } g_bed_harvest = {NULL, 0, 0, 0, -1};

/* dropBlockAsItemWithChance / harvestBlock: only the head drops, coloured from the tile entity (red without one) */
static void bed_drop(World *w, int x, int y, int z, BState s) {
    if (bs_get(s, &PROP_BED_PART) != PART_HEAD) return;
    int color = tile_bed_color(w, x, y, z);
    if (color < 0 && g_bed_harvest.w == w && g_bed_harvest.x == x && g_bed_harvest.y == y && g_bed_harvest.z == z)
        color = g_bed_harvest.color;
    g_bed_harvest.w = NULL;
    block_spawn_as_entity(w, x, y, z, stack_make(IT_BED, 1, color < 0 ? 14 : color < 16 ? color : 0));   /* EnumDyeColor.byMetadata */
}
/* called from block_drop_as_item (blocks_terrain.c) for every BlockBed drop */
void block_bed_drop(World *w, int x, int y, int z, BState s) { if (!w->is_remote) bed_drop(w, x, y, z, s); }

static void bed_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    Facing f = hfacing(s);
    if (bs_get(s, &PROP_BED_PART) == PART_FOOT) {
        if (id_at(w, x + FACE_DX[f], y, z + FACE_DZ[f]) != b->id) world_set_air(w, x, y, z);
    } else if (id_at(w, x - FACE_DX[f], y, z - FACE_DZ[f]) != b->id) {
        if (!w->is_remote) bed_drop(w, x, y, z, s);
        world_set_air(w, x, y, z);
    }
}

static int bed_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, r, fortune); return bs_get(s, &PROP_BED_PART) == PART_FOOT ? -1 : IT_BED; }
static int bed_damage(const Block *b, BState s) { UNUSED(b, s); return 14; }   /* tile colour is not reachable here */
static int bed_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    UNUSED(b);
    if (bs_get(s, &PROP_BED_PART) == PART_FOOT) { Facing f = hfacing(s); x += FACE_DX[f]; z += FACE_DZ[f]; }
    *damage = bed_color_or_red(w, x, y, z);
    return IT_BED;
}
static void bed_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *p) {
    if (bs_get(s, &PROP_BED_PART) == PART_HEAD) {
        g_bed_harvest.w = w; g_bed_harvest.x = x; g_bed_harvest.y = y; g_bed_harvest.z = z;
        g_bed_harvest.color = tile_bed_color(w, x, y, z);
    }
    if (!entity_is_creative(p) || bs_get(s, &PROP_BED_PART) != PART_FOOT) return;
    Facing f = hfacing(s);
    if (id_at(w, x + FACE_DX[f], y, z + FACE_DZ[f]) == b->id) world_set_air(w, x + FACE_DX[f], y, z + FACE_DZ[f]);
}
static BState bed_actual_state(const Block *b, BState s, World *w, int x, int y, int z) {
    if (bs_get(s, &PROP_BED_PART) != PART_FOOT) return s;
    Facing f = hfacing(s);
    BState head = world_get_state(w, x + FACE_DX[f], y, z + FACE_DZ[f]);
    return BS_ID(head) == b->id ? bs_with(s, &PROP_OCCUPIED, bs_get(head, &PROP_OCCUPIED)) : s;
}
static BState bed_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_HFACING, hf_from_horizontal_index(meta));
    if (meta & 8) return bs_with(bs_with(s, &PROP_BED_PART, PART_HEAD), &PROP_OCCUPIED, (meta & 4) > 0);
    return bs_with(s, &PROP_BED_PART, PART_FOOT);
}
static int bed_to_meta(const Block *b, BState s) {
    UNUSED(b);
    int n = hf_to_horizontal_index(bs_get(s, &PROP_HFACING));
    if (bs_get(s, &PROP_BED_PART) == PART_HEAD) {
        n |= 8;
        if (bs_get(s, &PROP_OCCUPIED) == 1) n |= 4;
    }
    return n;
}

/* BlockBed.getSafeExitLocation; returns 0 when no location */
int bed_get_safe_exit_location(World *w, int x, int y, int z, int tries, int *ox, int *oy, int *oz) {
    Facing f = hfacing(world_get_state(w, x, y, z));
    for (int i = 0; i <= 1; i++) {
        int x0 = x - FACE_DX[f] * i - 1, z0 = z - FACE_DZ[f] * i - 1;
        for (int j = x0; j <= x0 + 2; j++) {
            for (int k = z0; k <= z0 + 2; k++) {
                if (!top_solid(world_get_state(w, j, y - 1, k)) || blk_material(world_get_state(w, j, y, k))->solid ||
                    blk_material(world_get_state(w, j, y + 1, k))->solid) continue;
                if (tries > 0) { tries--; continue; }
                *ox = j; *oy = y; *oz = k;
                return 1;
            }
        }
    }
    return 0;
}

static const BlockClass BED = {
    .java_name = "BlockBed",
    .state_from_meta = bed_from_meta,
    .meta_from_state = bed_to_meta,
    .actual_state = bed_actual_state,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .render_type = render_animated,
    .bounding_box = bed_bb,
    .face_shape = shape_undefined,
    .model_location = no_model,
    .on_activated = bed_activated,
    .on_harvested = bed_harvested,
    .neighbor_changed = bed_neighbor,
    .on_fallen_upon = bed_fallen_upon,
    .on_landed = bed_landed,
    .item_dropped = bed_item,
    .damage_dropped = bed_damage,
    .pick_item = bed_pick,
};

/* ================================================================== BlockSign / BlockStandingSign / BlockWallSign */
static AABB sign_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return aabb(0.25, 0.0, 0.25, 0.75, 1.0, 0.75); }
static int sign_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return IT_SIGN; }
static int sign_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { UNUSED(b, w, x, y, z, s); *damage = 0; return IT_SIGN; }
static int sign_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, hand, f, hx, hy, hz);
    if (w->is_remote) return 1;
    return tile_sign_execute_command(w, x, y, z, p);
}
static int sign_can_place(const Block *b, World *w, int x, int y, int z) { UNUSED(b); return !has_invalid_neighbor(w, x, y, z) && base_can_place(w, x, y, z); }

static void standing_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (!blk_material(world_get_state(w, x, y - 1, z))->solid) {
        block_drop_as_item(b, w, x, y, z, s, 0);
        world_set_air(w, x, y, z);
    }
}
static void wall_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    Facing f = hfacing(s);
    if (!blk_material(world_get_state(w, x - FACE_DX[f], y, z - FACE_DZ[f]))->solid) {
        block_drop_as_item(b, w, x, y, z, s, 0);
        world_set_air(w, x, y, z);
    }
}
static BState rotation_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_ROTATION16, meta & 15); }
static int rotation_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_ROTATION16); }
static AABB wall_sign_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    switch (hfacing(s)) {
    case FACE_SOUTH: return aabb(0.0, 0.28125, 0.0, 1.0, 0.78125, 0.125);
    case FACE_WEST: return aabb(0.875, 0.28125, 0.0, 1.0, 0.78125, 1.0);
    case FACE_EAST: return aabb(0.0, 0.28125, 0.0, 0.125, 0.78125, 1.0);
    default: return aabb(0.0, 0.28125, 0.875, 1.0, 0.78125, 1.0);
    }
}

#define SIGN_COMMON \
    .is_opaque_cube = no, .is_full_cube = no, .render_type = render_invisible, .collision_box = no_collision, \
    .face_shape = shape_undefined, .is_passable = passable, .model_location = no_model, .can_place_at = sign_can_place, \
    .on_activated = sign_activated, .item_dropped = sign_item, .pick_item = sign_pick, .event_received = container_event

static const BlockClass STANDING_SIGN = {
    .java_name = "BlockStandingSign", SIGN_COMMON,
    .state_from_meta = rotation_from_meta,
    .meta_from_state = rotation_to_meta,
    .bounding_box = sign_bb,
    .neighbor_changed = standing_neighbor,
};
static const BlockClass WALL_SIGN = {
    .java_name = "BlockWallSign", SIGN_COMMON,
    .state_from_meta = facing6_from_meta,
    .meta_from_state = facing6_to_meta,
    .bounding_box = wall_sign_bb,
    .neighbor_changed = wall_neighbor,
};

/* ================================================================== BlockSkull */
static AABB skull_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    switch (bs_get(s, &PROP_FACING)) {
    case FACE_NORTH: return aabb(0.25, 0.25, 0.5, 0.75, 0.75, 1.0);
    case FACE_SOUTH: return aabb(0.25, 0.25, 0.0, 0.75, 0.75, 0.5);
    case FACE_WEST: return aabb(0.5, 0.25, 0.25, 1.0, 0.75, 0.75);
    case FACE_EAST: return aabb(0.0, 0.25, 0.25, 0.5, 0.75, 0.75);
    default: return aabb(0.25, 0.0, 0.25, 0.75, 0.5, 0.75);
    }
}
static BState skull_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz, int meta, Entity *placer) {
    UNUSED(w, x, y, z, face, hx, hy, hz, meta);
    return bs_with(bs_with(b->default_state, &PROP_FACING, entity_horizontal_facing(placer)), &PROP_NODROP, 0);
}
static int skull_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    UNUSED(b, s);
    int t = tile_skull_type(w, x, y, z);
    *damage = t < 0 ? 0 : t;
    return IT_SKULL;
}
static void skull_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *p) {
    UNUSED(b);
    if (entity_is_creative(p)) world_set_state(w, x, y, z, bs_with(s, &PROP_NODROP, 1), SET_NO_RERENDER);
}
static void skull_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b);
    if (w->is_remote || bs_get(s, &PROP_NODROP) == 1) return;
    int type = tile_skull_type(w, x, y, z);
    if (type < 0) return;
    ItemStack st = stack_make(IT_SKULL, 1, type);
    if (type == 3) {
        Nbt *owner = tile_skull_owner(w, x, y, z);
        if (owner) {
            free(owner->name);
            owner->name = xstrdup("SkullOwner");
            st.tag = nbt_new(TAG_COMPOUND, "");
            nbt_add(st.tag, owner);
        }
    }
    block_spawn_as_entity(w, x, y, z, st);
}
static BState skull_from_meta(const Block *b, int meta) {
    return bs_with(bs_with(b->default_state, &PROP_FACING, facing_by_index(meta & 7)), &PROP_NODROP, (meta & 8) > 0);
}
static int skull_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_FACING) | (bs_get(s, &PROP_NODROP) == 1 ? 8 : 0); }

static const BlockClass SKULL = {
    .java_name = "BlockSkull",
    .state_from_meta = skull_from_meta,
    .meta_from_state = skull_to_meta,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .render_type = render_invisible,
    .bounding_box = skull_bb,
    .face_shape = shape_undefined,
    .model_location = no_model,
    .state_for_placement = skull_placement,
    .on_harvested = skull_harvested,
    .break_block = skull_break,
    .item_dropped = no_item,        /* dropBlockAsItemWithChance is empty; drops happen in breakBlock */
    .pick_item = skull_pick,
    .event_received = container_event,
};

/* ================================================================== BlockBanner (standing / hanging) */
static int banner_item_dropped(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return IT_BANNER; }
static int banner_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    UNUSED(b, s);
    ItemStack st = tile_banner_item(w, x, y, z);
    int id = stack_empty(&st) ? IT_BANNER : st.id;
    *damage = stack_empty(&st) ? 0 : st.damage;
    stack_free(&st);
    return id;
}
/* BlockBanner.getItem: TileEntityBanner.getItem's patterns and custom name */
static Nbt *banner_pick_tag(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b, s);
    ItemStack st = tile_banner_item(w, x, y, z);
    Nbt *tag = st.tag;
    st.tag = NULL;
    stack_free(&st);
    return tag;
}
static void banner_drop(const Block *b, World *w, int x, int y, int z, BState s) {
    ItemStack st = tile_banner_item(w, x, y, z);
    if (stack_empty(&st)) block_drop_as_item(b, w, x, y, z, s, 0);
    else block_spawn_as_entity(w, x, y, z, st);
}
static void standing_banner_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (!blk_material(world_get_state(w, x, y - 1, z))->solid) {
        banner_drop(b, w, x, y, z, s);
        world_set_air(w, x, y, z);
    }
}
static void wall_banner_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    Facing f = hfacing(s);
    if (!blk_material(world_get_state(w, x - FACE_DX[f], y, z - FACE_DZ[f]))->solid) {
        banner_drop(b, w, x, y, z, s);
        world_set_air(w, x, y, z);
    }
}
static AABB wall_banner_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b, w, x, y, z);
    switch (hfacing(s)) {
    case FACE_SOUTH: return aabb(0.0, 0.0, 0.0, 1.0, 0.78125, 0.125);
    case FACE_WEST: return aabb(0.875, 0.0, 0.0, 1.0, 0.78125, 1.0);
    case FACE_EAST: return aabb(0.0, 0.0, 0.0, 0.125, 0.78125, 1.0);
    default: return aabb(0.0, 0.0, 0.875, 1.0, 0.78125, 1.0);
    }
}

#define BANNER_COMMON \
    .is_opaque_cube = no, .is_full_cube = no, .render_type = render_invisible, .collision_box = no_collision, \
    .face_shape = shape_undefined, .is_passable = passable, .model_location = no_model, .can_place_at = sign_can_place, \
    .item_dropped = banner_item_dropped, .pick_item = banner_pick, .pick_tag = banner_pick_tag, .event_received = container_event

static const BlockClass STANDING_BANNER = {
    .java_name = "BlockBannerStanding", BANNER_COMMON,
    .state_from_meta = rotation_from_meta,
    .meta_from_state = rotation_to_meta,
    .bounding_box = sign_bb,
    .neighbor_changed = standing_banner_neighbor,
};
static const BlockClass WALL_BANNER = {
    .java_name = "BlockBannerHanging", BANNER_COMMON,
    .state_from_meta = facing6_from_meta,
    .meta_from_state = facing6_to_meta,
    .bounding_box = wall_banner_bb,
    .neighbor_changed = wall_banner_neighbor,
};

/* ================================================================== BlockFlowerPot */
static AABB flower_pot_bb(const Block *b, BState s, World *w, int x, int y, int z) { UNUSED(b, s, w, x, y, z); return aabb(0.3125, 0.0, 0.3125, 0.6875, 0.375, 0.6875); }

static int can_be_potted(const ItemStack *st) {
    if (stack_empty(st) || st->id >= 256) return 0;
    int id = st->id;
    if (id == ID_YELLOW_FLOWER || id == ID_RED_FLOWER || id == ID_CACTUS || id == ID_BROWN_MUSHROOM || id == ID_RED_MUSHROOM ||
        id == ID_SAPLING || id == ID_DEADBUSH) return 1;
    return id == ID_TALLGRASS && st->damage == 2;   /* BlockTallGrass.EnumType.FERN */
}

static int flower_pot_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f, float hx, float hy, float hz) {
    UNUSED(b, s, f, hx, hy, hz);
    ItemStack *st = player_held_item(p, hand);
    int dmg = 0, cur = tile_flower_pot_contents(w, x, y, z, &dmg);
    if (cur < 0) return 0;
    if (cur == 0) {
        if (!can_be_potted(st)) return 0;
        tile_flower_pot_set(w, x, y, z, st->id, st->damage);
        block_stat(p, "stat.flowerPotted");
        if (!entity_is_creative(p)) st->count--;
    } else {
        give_or_drop(p, hand, st, stack_make(cur, 1, dmg));
        tile_flower_pot_set(w, x, y, z, 0, 0);
    }
    world_mark_render_dirty(w, x, y, z, x, y, z);   /* notifyBlockUpdate */
    return 1;
}

static int flower_pot_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    UNUSED(b, s);
    int dmg = 0, cur = tile_flower_pot_contents(w, x, y, z, &dmg);
    if (cur > 0) { *damage = dmg; return cur; }
    *damage = 0;
    return IT_FLOWER_POT;
}
static int flower_pot_can_place(const Block *b, World *w, int x, int y, int z) {
    UNUSED(b);
    return base_can_place(w, x, y, z) && top_solid(world_get_state(w, x, y - 1, z));
}
static void flower_pot_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    UNUSED(from, fx, fy, fz);
    if (!top_solid(world_get_state(w, x, y - 1, z))) {
        block_drop_as_item(b, w, x, y, z, s, 0);
        world_set_air(w, x, y, z);
    }
}
static void flower_pot_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b, s);
    int dmg = 0, cur = tile_flower_pot_contents(w, x, y, z, &dmg);
    if (cur > 0) block_spawn_as_entity(w, x, y, z, stack_make(cur, 1, dmg));
}
static void flower_pot_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *p) {
    UNUSED(b, s);
    int dmg;
    if (entity_is_creative(p) && tile_flower_pot_contents(w, x, y, z, &dmg) >= 0) tile_flower_pot_set(w, x, y, z, 0, 0);
}
static int flower_pot_item(const Block *b, BState s, JRandom *r, int fortune) { UNUSED(b, s, r, fortune); return IT_FLOWER_POT; }
static int flower_pot_to_meta(const Block *b, BState s) { UNUSED(b); return bs_get(s, &PROP_LEGACY_DATA); }

static BState flower_pot_actual_state(const Block *b, BState s, World *w, int x, int y, int z) {
    UNUSED(b);
    int n = 0, item = tile_flower_pot_contents(w, x, y, z, &n), type = POT_EMPTY;
    if (item > 0 && item < 256) {
        switch (item) {
        case ID_SAPLING: type = POT_OAK_SAPLING + (n >= 0 && n < 6 ? n : 0); break;
        case ID_TALLGRASS: type = n == 0 ? POT_DEAD_BUSH : n == 2 ? POT_FERN : POT_EMPTY; break;
        case ID_YELLOW_FLOWER: type = POT_DANDELION; break;
        case ID_RED_FLOWER: type = POT_ROSE + (n >= 0 && n < 9 ? n : 0); break;
        case ID_RED_MUSHROOM: type = POT_MUSHROOM_RED; break;
        case ID_BROWN_MUSHROOM: type = POT_MUSHROOM_BROWN; break;
        case ID_DEADBUSH: type = POT_DEAD_BUSH; break;
        case ID_CACTUS: type = POT_CACTUS; break;
        default: break;
        }
    }
    return bs_with(s, &PROP_CONTENTS, type);
}

static int flower_pot_model(const Block *b, BState s, char *file, int fl, char *variant, int vl) {
    static const Property *const ignore[] = {&PROP_LEGACY_DATA, NULL};
    snprintf(file, (size_t)fl, "%s", b->name);
    block_property_string(s, ignore, variant, vl);
    return 1;
}

static const BlockClass FLOWER_POT = {
    .java_name = "BlockFlowerPot",
    .meta_from_state = flower_pot_to_meta,
    .actual_state = flower_pot_actual_state,
    .is_opaque_cube = no,
    .is_full_cube = no,
    .bounding_box = flower_pot_bb,
    .face_shape = shape_undefined,
    .model_location = flower_pot_model,
    .can_place_at = flower_pot_can_place,
    .on_activated = flower_pot_activated,
    .on_harvested = flower_pot_harvested,
    .break_block = flower_pot_break,
    .neighbor_changed = flower_pot_neighbor,
    .item_dropped = flower_pot_item,
    .pick_item = flower_pot_pick,
    .event_received = container_event,
};

/* ================================================================== registration */
static Block *reg_facing(int id, const char *name, const BlockClass *cls, const Material *m) {
    Block *b = block_register(id, name, cls, m, 1, &PROP_HFACING);
    b->default_state = with_hfacing(b->default_state, FACE_NORTH);
    b->flags |= BF_HAS_TILE_ENTITY;
    return b;
}

void blocks_register_containers(void) {
    static const char *const shulker_names[16] = {
        "white_shulker_box", "orange_shulker_box", "magenta_shulker_box", "light_blue_shulker_box", "yellow_shulker_box",
        "lime_shulker_box", "pink_shulker_box", "gray_shulker_box", "silver_shulker_box", "cyan_shulker_box",
        "purple_shulker_box", "blue_shulker_box", "brown_shulker_box", "green_shulker_box", "red_shulker_box", "black_shulker_box"};
    static const char *const shulker_keys[16] = {
        "shulkerBoxWhite", "shulkerBoxOrange", "shulkerBoxMagenta", "shulkerBoxLightBlue", "shulkerBoxYellow",
        "shulkerBoxLime", "shulkerBoxPink", "shulkerBoxGray", "shulkerBoxSilver", "shulkerBoxCyan", "shulkerBoxPurple",
        "shulkerBoxBlue", "shulkerBoxBrown", "shulkerBoxGreen", "shulkerBoxRed", "shulkerBoxBlack"};
    Block *b;

    b = block_register(26, "bed", &BED, &MAT_CLOTH, 3, &PROP_HFACING, &PROP_BED_PART, &PROP_OCCUPIED);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_BED_PART, PART_FOOT), &PROP_OCCUPIED, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    b->sound = SOUND_WOOD;
    block_set_hardness(b, 0.2f);
    b->translation_key = "bed";
    b->flags |= BF_NO_STATS;
    b->layer = LAYER_CUTOUT;
    b->item_id = -1;

    b = block_register(52, "mob_spawner", &MOB_SPAWNER, &MAT_ROCK, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 5.0f);
    b->sound = SOUND_METAL;
    b->translation_key = "mobSpawner";
    b->flags |= BF_NO_STATS;
    b->layer = LAYER_CUTOUT;

    b = reg_facing(54, "chest", &CHEST, &MAT_WOOD);
    block_set_hardness(b, 2.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "chest";

    b = block_register(58, "crafting_table", &WORKBENCH, &MAT_WOOD, 0);
    block_set_hardness(b, 2.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "workbench";

    b = reg_facing(61, "furnace", &FURNACE, &MAT_ROCK);
    block_set_hardness(b, 3.5f);
    b->sound = SOUND_STONE;
    b->translation_key = "furnace";

    b = reg_facing(62, "lit_furnace", &FURNACE, &MAT_ROCK);
    block_set_hardness(b, 3.5f);
    b->sound = SOUND_STONE;
    block_set_light_level(b, 0.875f);
    b->translation_key = "furnace";
    b->item_id = -1;

    b = block_register(63, "standing_sign", &STANDING_SIGN, &MAT_WOOD, 1, &PROP_ROTATION16);
    b->default_state = bs_with(b->default_state, &PROP_ROTATION16, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 1.0f);
    b->sound = SOUND_WOOD;
    b->translation_key = "sign";
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    b = reg_facing(68, "wall_sign", &WALL_SIGN, &MAT_WOOD);
    block_set_hardness(b, 1.0f);
    b->sound = SOUND_WOOD;
    b->translation_key = "sign";
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    b = block_register(84, "jukebox", &JUKEBOX, &MAT_WOOD, 1, &PROP_HAS_RECORD);
    b->default_state = bs_with(b->default_state, &PROP_HAS_RECORD, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 2.0f);
    block_set_resistance(b, 10.0f);
    b->sound = SOUND_STONE;
    b->translation_key = "jukebox";

    b = block_register(116, "enchanting_table", &ENCHANTING_TABLE, &MAT_ROCK, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    b->light_opacity = 0;
    block_set_hardness(b, 5.0f);
    block_set_resistance(b, 2000.0f);
    b->translation_key = "enchantmentTable";

    b = block_register(117, "brewing_stand", &BREWING_STAND, &MAT_IRON, 3, &PROP_BOTTLE[0], &PROP_BOTTLE[1], &PROP_BOTTLE[2]);
    for (int i = 0; i < 3; i++) b->default_state = bs_with(b->default_state, &PROP_BOTTLE[i], 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 0.5f);
    block_set_light_level(b, 0.125f);
    b->translation_key = "brewingStand";
    b->layer = LAYER_CUTOUT;
    b->item_id = -1;

    b = block_register(118, "cauldron", &CAULDRON, &MAT_IRON, 1, &PROP_LEVEL3);
    b->default_state = bs_with(b->default_state, &PROP_LEVEL3, 0);
    block_set_hardness(b, 2.0f);
    b->translation_key = "cauldron";
    b->item_id = -1;

    b = reg_facing(130, "ender_chest", &ENDER_CHEST, &MAT_ROCK);
    block_set_hardness(b, 22.5f);
    block_set_resistance(b, 1000.0f);
    b->sound = SOUND_STONE;
    b->translation_key = "enderChest";
    block_set_light_level(b, 0.5f);

    b = block_register(138, "beacon", &BEACON, &MAT_GLASS, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 3.0f);
    b->translation_key = "beacon";
    block_set_light_level(b, 1.0f);
    b->layer = LAYER_CUTOUT;

    b = block_register(140, "flower_pot", &FLOWER_POT, &MAT_CIRCUITS, 2, &PROP_CONTENTS, &PROP_LEGACY_DATA);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_CONTENTS, POT_EMPTY), &PROP_LEGACY_DATA, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 0.0f);
    b->sound = SOUND_STONE;
    b->translation_key = "flowerPot";
    b->layer = LAYER_CUTOUT;
    b->item_id = -1;

    b = block_register(144, "skull", &SKULL, &MAT_CIRCUITS, 2, &PROP_FACING, &PROP_NODROP);
    b->default_state = bs_with(bs_with(b->default_state, &PROP_FACING, FACE_NORTH), &PROP_NODROP, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 1.0f);
    b->sound = SOUND_STONE;
    b->translation_key = "skull";
    b->item_id = -1;

    b = reg_facing(146, "trapped_chest", &CHEST, &MAT_WOOD);
    block_set_hardness(b, 2.5f);
    b->sound = SOUND_WOOD;
    b->translation_key = "chestTrap";

    b = block_register(176, "standing_banner", &STANDING_BANNER, &MAT_WOOD, 1, &PROP_ROTATION16);
    b->default_state = bs_with(b->default_state, &PROP_ROTATION16, 0);
    b->flags |= BF_HAS_TILE_ENTITY;
    block_set_hardness(b, 1.0f);
    b->sound = SOUND_WOOD;
    b->translation_key = "banner";
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    b = reg_facing(177, "wall_banner", &WALL_BANNER, &MAT_WOOD);
    block_set_hardness(b, 1.0f);
    b->sound = SOUND_WOOD;
    b->translation_key = "banner";
    b->flags |= BF_NO_STATS;
    b->item_id = -1;

    for (int i = 0; i < 16; i++) {
        b = block_register(ID_WHITE_SHULKER_BOX + i, shulker_names[i], &SHULKER_BOX, &MAT_ROCK, 1, &PROP_FACING);
        b->flags |= BF_HAS_TILE_ENTITY;
        b->data_int = i;   /* EnumDyeColor */
        b->default_state = bs_with(b->default_state, &PROP_FACING, FACE_UP);
        block_set_hardness(b, 2.0f);
        b->sound = SOUND_STONE;
        b->translation_key = shulker_keys[i];
    }
}

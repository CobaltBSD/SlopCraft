/* blocks_shapes.c - non-cube building shapes: stairs, slabs, fences, fence gates, walls, panes, doors,
 * trapdoors, ladder, carpet, snow layer, end rod, anvil, cake, grass path.
 * Ported from net.minecraft.block.Block{Stairs,Slab,...} and BlockModelShapes state mappers (1.12.2). */
#include "blocks_internal.h"
#include "player.h"

void entity_spawn_falling_block(World *w, double x, double y, double z, BState s);

/* Items.* ids (Item.registerItems) */
enum { ITEM_NONE = -1, ITEM_OAK_DOOR = 324, ITEM_IRON_DOOR = 330, ITEM_SNOWBALL = 332, ITEM_CAKE = 354,
       ITEM_SPRUCE_DOOR = 427, ITEM_BIRCH_DOOR = 428, ITEM_JUNGLE_DOOR = 429, ITEM_ACACIA_DOOR = 430,
       ITEM_DARK_OAK_DOOR = 431 };
enum { ID_PACKED_ICE = 174, ID_PURPUR_STAIRS = 203 };
enum { PARTICLE_END_ROD = 43, PARTICLE_FALLING_DUST = 46 };

/* value index conventions of the shared properties used here */
enum { TOP = 0, BOTTOM = 1 };           /* PROP_HALF_STAIRS / PROP_HALF_SLAB */
enum { UPPER = 0, LOWER = 1 };          /* PROP_HALF_DOOR */
enum { HINGE_LEFT = 0, HINGE_RIGHT = 1 };
enum { SH_STRAIGHT, SH_INNER_LEFT, SH_INNER_RIGHT, SH_OUTER_LEFT, SH_OUTER_RIGHT };

/* ------------------------------------------------------------------ local properties */
static const char *const V_STONE_SLAB[] = {"stone", "sandstone", "wood_old", "cobblestone", "brick", "stone_brick", "nether_brick", "quartz"};
static const char *const V_STONE_SLAB2[] = {"red_sandstone"};
static const char *const V_PURPUR[] = {"default"};
static const char *const V_WALL[] = {"cobblestone", "mossy_cobblestone"};
static const char *const V_DAMAGE[] = {"0", "1", "2"};
static const Property PROP_STONE_SLAB_VARIANT = {"variant", 8, V_STONE_SLAB};
static const Property PROP_STONE_SLAB2_VARIANT = {"variant", 1, V_STONE_SLAB2};
static const Property PROP_PURPUR_VARIANT = {"variant", 1, V_PURPUR};
static const Property PROP_WALL_VARIANT = {"variant", 2, V_WALL};
static const Property PROP_ANVIL_DAMAGE = {"damage", 3, V_DAMAGE};
static const Property *const IGNORE_VARIANT[] = {&PROP_WOOD, NULL};
static const Property *const IGNORE_COLOR[] = {&PROP_COLOR, NULL};
static const Property *const IGNORE_POWERED[] = {&PROP_POWERED, NULL};

/* ------------------------------------------------------------------ helpers */
static int axis_of(Facing f) { return f <= FACE_UP ? 1 : f <= FACE_SOUTH ? 2 : 0; } /* 0=x 1=y 2=z */
static Facing get_hf(BState s) { return hf_to_face(bs_get(s, &PROP_HFACING)); }
static BState with_hf(BState s, Facing f) { return bs_with(s, &PROP_HFACING, face_to_hf(f)); }
static int legacy_meta(BState s) { int id; return block_state_to_legacy(s, &id); }
static int state_is_top_solid(BState s) { const Block *b = bs_block(s); return b->cls->is_top_solid(b, s); }
static int can_provide_power(BState s) { const Block *b = bs_block(s); return b->cls->can_provide_power(b, s); }
static int block_default_power(const Block *b) { return b->cls->can_provide_power(b, b->default_state); }
/* Block.canPlaceBlockAt: material of the block at pos is replaceable */
static int mat_replaceable_at(World *w, int x, int y, int z) { return blk_material(world_get_state(w, x, y, z))->replaceable; }
static FaceShape face_shape_at(World *w, BState s, int x, int y, int z, Facing side) {
    const Block *b = bs_block(s);
    return b->cls->face_shape(b, s, w, x, y, z, side);
}
static Facing placer_facing(Entity *placer) { return placer ? entity_horizontal_facing(placer) : FACE_NORTH; }
/* EnumFacing.fromAngle */
static Facing facing_from_angle(double yaw) { return HORIZONTAL[floor_i(yaw / 90.0 + 0.5) & 3]; }
static void set_air(World *w, int x, int y, int z) { world_set_state(w, x, y, z, BS_AIR, SET_DEFAULT); }
/* 1 << EnumFacing.getHorizontalIndex() connection mask used by fence/wall/pane bounding box tables */
static int conn_index(BState s) {
    int n = 0;
    if (bs_get(s, &PROP_NORTH) == 1) n |= 1 << 2;
    if (bs_get(s, &PROP_EAST) == 1) n |= 1 << 3;
    if (bs_get(s, &PROP_SOUTH) == 1) n |= 1 << 0;
    if (bs_get(s, &PROP_WEST) == 1) n |= 1 << 1;
    return n;
}
static int is_fence_gate_id(int id) { return id == ID_FENCE_GATE || (id >= 183 && id <= 187); }
static int is_shulker_id(int id) { return id >= ID_WHITE_SHULKER_BOX && id <= ID_BLACK_SHULKER_BOX; }
/* Block.isExceptBlockForAttachWithPiston */
static int except_attach_piston(const Block *b) {
    return block_is_exception_for_attaching(b) || b->id == ID_PISTON || b->id == ID_STICKY_PISTON || b->id == ID_PISTON_HEAD;
}
/* BlockFence / BlockWall .isExcepBlockForAttachWithPiston */
static int except_fence_wall(const Block *b) {
    return except_attach_piston(b) || b->id == ID_BARRIER || b->id == ID_MELON_BLOCK || b->id == ID_PUMPKIN || b->id == ID_LIT_PUMPKIN;
}
static void set_prop_model(const Block *b, BState s, const char *prefix, const char *suffix, const Property *const *ignore,
                           char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s%s", prefix ? prefix : b->name, suffix ? suffix : "");
    block_property_string(s, ignore, variant, vlen);
}

/* ================================================================== BlockStairs */
static int is_stairs(BState s) { const char *n = bs_block(s)->cls->java_name; return n && !strcmp(n, "BlockStairs"); }

static BState stairs_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_HALF_STAIRS, (meta & 4) ? TOP : BOTTOM);
    return with_hf(s, (Facing)(5 - (meta & 3)));
}
static int stairs_meta(const Block *b, BState s) {
    return (bs_get(s, &PROP_HALF_STAIRS) == TOP ? 4 : 0) | (5 - (int)get_hf(s));
}
static int stairs_different(BState s, World *w, int x, int y, int z, Facing f) {
    BState o = world_get_state(w, x + FACE_DX[f], y, z + FACE_DZ[f]);
    return !is_stairs(o) || get_hf(o) != get_hf(s) || bs_get(o, &PROP_HALF_STAIRS) != bs_get(s, &PROP_HALF_STAIRS);
}
static int stairs_shape(BState s, World *w, int x, int y, int z) {
    Facing f = get_hf(s);
    int half = bs_get(s, &PROP_HALF_STAIRS);
    BState o = world_get_state(w, x + FACE_DX[f], y, z + FACE_DZ[f]);
    if (is_stairs(o) && bs_get(o, &PROP_HALF_STAIRS) == half) {
        Facing of = get_hf(o);
        if (axis_of(of) != axis_of(f) && stairs_different(s, w, x, y, z, FACE_OPPOSITE[of]))
            return of == facing_rotate_y_ccw(f) ? SH_OUTER_LEFT : SH_OUTER_RIGHT;
    }
    Facing back = FACE_OPPOSITE[f];
    o = world_get_state(w, x + FACE_DX[back], y, z + FACE_DZ[back]);
    if (is_stairs(o) && bs_get(o, &PROP_HALF_STAIRS) == half) {
        Facing of = get_hf(o);
        if (axis_of(of) != axis_of(f) && stairs_different(s, w, x, y, z, of))
            return of == facing_rotate_y_ccw(f) ? SH_INNER_LEFT : SH_INNER_RIGHT;
    }
    return SH_STRAIGHT;
}
static BState stairs_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    return bs_with(s, &PROP_STAIRS_SHAPE, stairs_shape(s, w, x, y, z));
}
/* BlockStairs.getCollisionBoxList; s must be an actual state */
static int stairs_boxes(BState s, AABB *out) {
    int top = bs_get(s, &PROP_HALF_STAIRS) == TOP, shape = bs_get(s, &PROP_STAIRS_SHAPE), n = 0;
    Facing f = get_hf(s);
    double y0 = top ? 0.0 : 0.5, y1 = top ? 0.5 : 1.0; /* step part lives in the other half */
    out[n++] = top ? aabb(0, 0.5, 0, 1, 1, 1) : aabb(0, 0, 0, 1, 0.5, 1);
    if (shape == SH_STRAIGHT || shape == SH_INNER_LEFT || shape == SH_INNER_RIGHT) {
        switch (f) {
        case FACE_SOUTH: out[n++] = aabb(0, y0, 0.5, 1, y1, 1); break;
        case FACE_WEST: out[n++] = aabb(0, y0, 0, 0.5, y1, 1); break;
        case FACE_EAST: out[n++] = aabb(0.5, y0, 0, 1, y1, 1); break;
        default: out[n++] = aabb(0, y0, 0, 1, y1, 0.5); break;
        }
    }
    if (shape != SH_STRAIGHT) {
        Facing e = shape == SH_OUTER_RIGHT ? facing_rotate_y(f) : shape == SH_INNER_RIGHT ? FACE_OPPOSITE[f]
                 : shape == SH_INNER_LEFT ? facing_rotate_y_ccw(f) : f;
        switch (e) {
        case FACE_EAST: out[n++] = aabb(0.5, y0, 0, 1, y1, 0.5); break;
        case FACE_SOUTH: out[n++] = aabb(0.5, y0, 0.5, 1, y1, 1); break;
        case FACE_WEST: out[n++] = aabb(0, y0, 0.5, 0.5, y1, 1); break;
        default: out[n++] = aabb(0, y0, 0, 0.5, y1, 0.5); break;
        }
    }
    return n;
}
/* [blocks] Block.addCollisionBoxToList's isActualState: set by a moving piston block (TileEntityPiston passes true), whose
 * carried state already holds the connections and stair shape it had where it started. Per thread: the client's world
 * collides on its own thread. */
__thread int g_collision_state_is_actual;

static void stairs_add_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    AABB boxes[3];
    int n = stairs_boxes(g_collision_state_is_actual ? s : stairs_actual(b, s, w, x, y, z), boxes);
    for (int i = 0; i < n; i++) block_add_box_if_intersects(x, y, z, mask, out, boxes[i]);
}
static FaceShape stairs_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    s = stairs_actual(b, s, w, x, y, z);
    if (axis_of(side) == 1) return (side == FACE_UP) == (bs_get(s, &PROP_HALF_STAIRS) == TOP) ? SHAPE_SOLID : SHAPE_UNDEFINED;
    int shape = bs_get(s, &PROP_STAIRS_SHAPE);
    Facing f = get_hf(s);
    switch (shape) {
    case SH_STRAIGHT: return f == side ? SHAPE_SOLID : SHAPE_UNDEFINED;
    case SH_INNER_LEFT: return f == side || f == facing_rotate_y(side) ? SHAPE_SOLID : SHAPE_UNDEFINED;
    case SH_INNER_RIGHT: return f == side || f == facing_rotate_y_ccw(side) ? SHAPE_SOLID : SHAPE_UNDEFINED;
    default: return SHAPE_UNDEFINED;
    }
}
static int stairs_top_solid(const Block *b, BState s) { return bs_get(s, &PROP_HALF_STAIRS) == TOP; }
static int ret_false(const Block *b, BState s) { return 0; }
static int ret_true_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return 1; }
static FaceShape shape_undefined(const Block *b, BState s, World *w, int x, int y, int z, Facing side) { return SHAPE_UNDEFINED; }
static int passable_false(const Block *b, World *w, int x, int y, int z) { return 0; }
static BState stairs_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                               int meta, Entity *placer) {
    BState s = b->cls->state_from_meta(b, meta);
    s = bs_with(with_hf(s, placer_facing(placer)), &PROP_STAIRS_SHAPE, SH_STRAIGHT);
    if (face == FACE_DOWN || (face != FACE_UP && (double)hy > 0.5)) return bs_with(s, &PROP_HALF_STAIRS, TOP);
    return bs_with(s, &PROP_HALF_STAIRS, BOTTOM);
}

static const BlockClass STAIRS = {
    .java_name = "BlockStairs",
    .state_from_meta = stairs_from_meta,
    .meta_from_state = stairs_meta,
    .actual_state = stairs_actual,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .is_top_solid = stairs_top_solid,
    .add_collision_boxes = stairs_add_boxes,
    .face_shape = stairs_face_shape,
    .state_for_placement = stairs_placement,
};

/* ================================================================== BlockSlab family
 * b->data_int = isDouble(), b->data = variant property. The half slab id is id+1 for doubles. */
static int slab_double(const Block *b) { return b->data_int; }
static int is_half_slab(BState s) {
    int id = BS_ID(s);
    return id == ID_STONE_SLAB || id == ID_WOODEN_SLAB || id == ID_STONE_SLAB2 || id == ID_PURPUR_SLAB;
}
static int slab_half_id(const Block *b) { return slab_double(b) ? b->id + 1 : b->id; }

static BState slab_from_meta(const Block *b, int meta) {
    const Property *v = b->data;
    int m = meta & 7;
    BState s = bs_with(b->default_state, v, m < v->count ? m : 0);
    if (slab_double(b)) return bs_with(s, &PROP_SEAMLESS, (meta & 8) != 0); /* no-op for wood/purpur */
    return bs_with(s, &PROP_HALF_SLAB, (meta & 8) ? TOP : BOTTOM);
}
static int slab_meta(const Block *b, BState s) {
    int n = bs_get(s, (const Property *)b->data);
    if (slab_double(b)) { if (bs_get(s, &PROP_SEAMLESS) == 1) n |= 8; }
    else if (bs_get(s, &PROP_HALF_SLAB) == TOP) n |= 8;
    return n;
}
static AABB slab_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    if (slab_double(b)) return aabb(0, 0, 0, 1, 1, 1);
    return bs_get(s, &PROP_HALF_SLAB) == TOP ? aabb(0, 0.5, 0, 1, 1, 1) : aabb(0, 0, 0, 1, 0.5, 1);
}
static int slab_top_solid(const Block *b, BState s) { return slab_double(b) || bs_get(s, &PROP_HALF_SLAB) == TOP; }
static FaceShape slab_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (slab_double(b)) return SHAPE_SOLID;
    int half = bs_get(s, &PROP_HALF_SLAB);
    if (side == FACE_UP && half == TOP) return SHAPE_SOLID;
    if (side == FACE_DOWN && half == BOTTOM) return SHAPE_SOLID;
    return SHAPE_UNDEFINED;
}
static int slab_opaque(const Block *b, BState s) { return slab_double(b); }
static BState slab_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                             int meta, Entity *placer) {
    BState s = bs_with(b->cls->state_from_meta(b, meta), &PROP_HALF_SLAB, BOTTOM);
    if (slab_double(b)) return s;
    if (face == FACE_DOWN || (face != FACE_UP && (double)hy > 0.5)) return bs_with(s, &PROP_HALF_SLAB, TOP);
    return s;
}
static int slab_quantity(const Block *b, BState s, int fortune, JRandom *r) { return slab_double(b) ? 2 : 1; }
static int slab_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (slab_double(b)) return block_default_should_side_render(b, s, w, x, y, z, side);
    if (side != FACE_UP && side != FACE_DOWN && !block_default_should_side_render(b, s, w, x, y, z, side)) return 0;
    BState o = world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]);
    int o_half = is_half_slab(o), o_top = o_half && bs_get(o, &PROP_HALF_SLAB) == TOP;
    int top = is_half_slab(s) && bs_get(s, &PROP_HALF_SLAB) == TOP;
    if (top) {
        if (side == FACE_DOWN) return 1;
        if (side == FACE_UP && block_default_should_side_render(b, s, w, x, y, z, side)) return 1;
        return !o_half || !o_top;
    }
    if (side == FACE_UP) return 1;
    if (side == FACE_DOWN && block_default_should_side_render(b, s, w, x, y, z, side)) return 1;
    return !o_half || o_top;
}
static int slab_item_dropped(const Block *b, BState s, JRandom *r, int fortune) { return slab_half_id(b); }
static int slab_damage(const Block *b, BState s) { return bs_get(s, (const Property *)b->data); }
static int slab_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    *damage = b->cls->damage_dropped(b, s);
    return slab_half_id(b);
}
static int purpur_damage(const Block *b, BState s) { return 0; }
static int slab_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    const Property *v = b->data;
    const char *name = v->values[bs_get(s, v)];
    if (slab_double(b) && bs_has(s, &PROP_SEAMLESS)) { /* double_stone_slab / double_stone_slab2 mappers */
        snprintf(file, (size_t)flen, "%s_double_slab", name);
        snprintf(variant, (size_t)vlen, "%s", bs_get(s, &PROP_SEAMLESS) == 1 ? "all" : "normal");
        return 1;
    }
    set_prop_model(b, s, name, slab_double(b) ? "_double_slab" : "_slab", IGNORE_VARIANT, file, flen, variant, vlen);
    return 1;
}

#define SLAB_COMMON \
    .state_from_meta = slab_from_meta, .meta_from_state = slab_meta, .is_opaque_cube = slab_opaque, \
    .is_full_cube = slab_opaque, .is_top_solid = slab_top_solid, .bounding_box = slab_bb, \
    .should_side_render = slab_side, .face_shape = slab_face_shape, .state_for_placement = slab_placement, \
    .quantity_dropped = slab_quantity, .item_dropped = slab_item_dropped, .pick_item = slab_pick
static const BlockClass SLAB_STONE = { .java_name = "BlockSlabStone", SLAB_COMMON, .damage_dropped = slab_damage, .model_location = slab_model };
static const BlockClass SLAB_STONE_NEW = { .java_name = "BlockSlabStoneNew", SLAB_COMMON, .damage_dropped = slab_damage, .model_location = slab_model };
static const BlockClass SLAB_WOOD = { .java_name = "BlockSlabWood", SLAB_COMMON, .damage_dropped = slab_damage, .model_location = slab_model };
static const BlockClass SLAB_PURPUR = { .java_name = "BlockSlabPurpur", SLAB_COMMON, .damage_dropped = purpur_damage };

/* ================================================================== BlockFence */
static int fence_connect(const Block *b, World *w, int x, int y, int z, Facing side) {
    BState o = world_get_state(w, x, y, z);
    const Block *ob = bs_block(o);
    FaceShape fs = ob->cls->face_shape(ob, o, w, x, y, z, side);
    int pole = fs == SHAPE_MIDDLE_POLE && (ob->material == b->material || is_fence_gate_id(ob->id));
    return (!except_fence_wall(ob) && fs == SHAPE_SOLID) || pole;
}
static BState fence_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    s = bs_with(s, &PROP_NORTH, fence_connect(b, w, x, y, z - 1, FACE_SOUTH));
    s = bs_with(s, &PROP_EAST, fence_connect(b, w, x + 1, y, z, FACE_WEST));
    s = bs_with(s, &PROP_SOUTH, fence_connect(b, w, x, y, z + 1, FACE_NORTH));
    return bs_with(s, &PROP_WEST, fence_connect(b, w, x - 1, y, z, FACE_EAST));
}
static AABB fence_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    int i = conn_index(fence_actual(b, s, w, x, y, z));
    return aabb((i & 2) ? 0.0 : 0.375, 0, (i & 4) ? 0.0 : 0.375, (i & 8) ? 1.0 : 0.625, 1, (i & 1) ? 1.0 : 0.625);
}
static void fence_add_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    if (!g_collision_state_is_actual) s = fence_actual(b, s, w, x, y, z);
    block_add_box_if_intersects(x, y, z, mask, out, aabb(0.375, 0, 0.375, 0.625, 1.5, 0.625));
    if (bs_get(s, &PROP_NORTH)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.375, 0, 0, 0.625, 1.5, 0.375));
    if (bs_get(s, &PROP_EAST)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.625, 0, 0.375, 1, 1.5, 0.625));
    if (bs_get(s, &PROP_SOUTH)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0.375, 0, 0.625, 0.625, 1.5, 1));
    if (bs_get(s, &PROP_WEST)) block_add_box_if_intersects(x, y, z, mask, out, aabb(0, 0, 0.375, 0.375, 1.5, 0.625));
}
static FaceShape fence_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_UP || side == FACE_DOWN ? SHAPE_CENTER : SHAPE_MIDDLE_POLE;
}
int leash_attach_to_fence(Entity *player, World *w, int x, int y, int z);   /* leash.c: ItemLead.attachToFence */
/* BlockFence.onBlockActivated: on the server, ties every mob the player is leading to this fence (whatever is held);
 * handled only if something was tied, so a held block is still placed otherwise */
static int fence_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face,
                           float hx, float hy, float hz) {
    if (!player) return 0;
    if (w->is_remote) {
        ItemStack *held = player->player ? (hand == 1 ? &player->player->offhand : player_held(player->player)) : NULL;
        return !held || stack_empty(held) || held->id == 420;   /* Items.LEAD */
    }
    return leash_attach_to_fence(player, w, x, y, z);
}

static const BlockClass FENCE = {
    .java_name = "BlockFence",
    .actual_state = fence_actual,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .is_passable = passable_false,
    .bounding_box = fence_bb,
    .add_collision_boxes = fence_add_boxes,
    .should_side_render = ret_true_side,
    .face_shape = fence_face_shape,
    .on_activated = fence_activated,
};

/* ================================================================== BlockFenceGate */
static BState gate_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    int ax = axis_of(get_hf(s));
    if ((ax == 2 && (BS_ID(world_get_state(w, x - 1, y, z)) == ID_COBBLESTONE_WALL || BS_ID(world_get_state(w, x + 1, y, z)) == ID_COBBLESTONE_WALL)) ||
        (ax == 0 && (BS_ID(world_get_state(w, x, y, z - 1)) == ID_COBBLESTONE_WALL || BS_ID(world_get_state(w, x, y, z + 1)) == ID_COBBLESTONE_WALL)))
        s = bs_with(s, &PROP_IN_WALL, 1);
    return s;
}
static AABB gate_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    s = gate_actual(b, s, w, x, y, z);
    double top = bs_get(s, &PROP_IN_WALL) == 1 ? 0.8125 : 1.0;
    return axis_of(get_hf(s)) == 0 ? aabb(0.375, 0, 0, 0.625, top, 1) : aabb(0, 0, 0.375, 1, top, 0.625);
}
static int gate_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    if (bs_get(s, &PROP_OPEN) == 1) return 0;
    *out = axis_of(get_hf(s)) == 2 ? aabb(0, 0, 0.375, 1, 1.5, 0.625) : aabb(0.375, 0, 0, 0.625, 1.5, 1);
    return 1;
}
static int gate_can_place(const Block *b, World *w, int x, int y, int z) {
    return blk_material(world_get_state(w, x, y - 1, z))->solid && mat_replaceable_at(w, x, y, z);
}
static int gate_passable(const Block *b, World *w, int x, int y, int z) { return bs_get(world_get_state(w, x, y, z), &PROP_OPEN) == 1; }
static BState gate_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                             int meta, Entity *placer) {
    int p = world_is_block_powered(w, x, y, z);
    BState s = with_hf(b->default_state, placer_facing(placer));
    return bs_with(bs_with(bs_with(s, &PROP_OPEN, p), &PROP_POWERED, p), &PROP_IN_WALL, 0);
}
static int gate_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face,
                          float hx, float hy, float hz) {
    if (bs_get(s, &PROP_OPEN) == 1) {
        s = bs_with(s, &PROP_OPEN, 0);
    } else {
        Facing f = facing_from_angle(player ? player->rotationYaw : 0.0f);
        if (get_hf(s) == FACE_OPPOSITE[f]) s = with_hf(s, f);
        s = bs_with(s, &PROP_OPEN, 1);
    }
    world_set_state(w, x, y, z, s, SET_SEND_TO_CLIENT | SET_RERENDER_MAIN);
    world_play_event(w, player, bs_get(s, &PROP_OPEN) == 1 ? 1008 : 1014, x, y, z, 0);
    return 1;
}
static void gate_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (w->is_remote) return;
    int p = world_is_block_powered(w, x, y, z);
    if (bs_get(s, &PROP_POWERED) != p) {
        world_set_state(w, x, y, z, bs_with(bs_with(s, &PROP_POWERED, p), &PROP_OPEN, p), SET_SEND_TO_CLIENT);
        if (bs_get(s, &PROP_OPEN) != p) world_play_event(w, NULL, p ? 1008 : 1014, x, y, z, 0);
    }
}
static BState gate_from_meta(const Block *b, int meta) {
    BState s = with_hf(b->default_state, HORIZONTAL[meta & 3]);
    return bs_with(bs_with(s, &PROP_OPEN, (meta & 4) != 0), &PROP_POWERED, (meta & 8) != 0);
}
static int gate_meta(const Block *b, BState s) {
    return facing_horizontal_index(get_hf(s)) | (bs_get(s, &PROP_POWERED) == 1 ? 8 : 0) | (bs_get(s, &PROP_OPEN) == 1 ? 4 : 0);
}
static FaceShape gate_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (side == FACE_UP || side == FACE_DOWN) return SHAPE_UNDEFINED;
    return axis_of(get_hf(s)) == axis_of(facing_rotate_y(side)) ? SHAPE_MIDDLE_POLE : SHAPE_UNDEFINED;
}
static int gate_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    set_prop_model(b, s, NULL, NULL, IGNORE_POWERED, file, flen, variant, vlen);
    return 1;
}

static const BlockClass FENCE_GATE = {
    .java_name = "BlockFenceGate",
    .state_from_meta = gate_from_meta,
    .meta_from_state = gate_meta,
    .actual_state = gate_actual,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = gate_bb,
    .collision_box = gate_collision,
    .should_side_render = ret_true_side,
    .face_shape = gate_face_shape,
    .is_passable = gate_passable,
    .model_location = gate_model,
    .can_place_at = gate_can_place,
    .state_for_placement = gate_placement,
    .on_activated = gate_activated,
    .neighbor_changed = gate_neighbor,
};

/* ================================================================== BlockWall */
static const AABB WALL_AABB[16] = {
    {0.25, 0, 0.25, 0.75, 1, 0.75}, {0.25, 0, 0.25, 0.75, 1, 1}, {0, 0, 0.25, 0.75, 1, 0.75}, {0, 0, 0.25, 0.75, 1, 1},
    {0.25, 0, 0, 0.75, 1, 0.75}, {0.3125, 0, 0, 0.6875, 0.875, 1}, {0, 0, 0, 0.75, 1, 0.75}, {0, 0, 0, 0.75, 1, 1},
    {0.25, 0, 0.25, 1, 1, 0.75}, {0.25, 0, 0.25, 1, 1, 1}, {0, 0, 0.3125, 1, 0.875, 0.6875}, {0, 0, 0.25, 1, 1, 1},
    {0.25, 0, 0, 1, 1, 0.75}, {0.25, 0, 0, 1, 1, 1}, {0, 0, 0, 1, 1, 0.75}, {0, 0, 0, 1, 1, 1},
};
static int wall_connect(World *w, int x, int y, int z, Facing side) {
    BState o = world_get_state(w, x, y, z);
    const Block *ob = bs_block(o);
    FaceShape fs = ob->cls->face_shape(ob, o, w, x, y, z, side);
    int pole = fs == SHAPE_MIDDLE_POLE_THICK || (fs == SHAPE_MIDDLE_POLE && is_fence_gate_id(ob->id));
    return (!except_fence_wall(ob) && fs == SHAPE_SOLID) || pole;
}
static BState wall_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    int n = wall_connect(w, x, y, z - 1, FACE_SOUTH), e = wall_connect(w, x + 1, y, z, FACE_WEST);
    int so = wall_connect(w, x, y, z + 1, FACE_NORTH), we = wall_connect(w, x - 1, y, z, FACE_EAST);
    int straight = (n && !e && so && !we) || (!n && e && !so && we);
    s = bs_with(s, &PROP_UP, !straight || !world_is_air(w, x, y + 1, z));
    s = bs_with(s, &PROP_NORTH, n);
    s = bs_with(s, &PROP_EAST, e);
    s = bs_with(s, &PROP_SOUTH, so);
    return bs_with(s, &PROP_WEST, we);
}
static AABB wall_bb(const Block *b, BState s, World *w, int x, int y, int z) { return WALL_AABB[conn_index(wall_actual(b, s, w, x, y, z))]; }
static int wall_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    *out = WALL_AABB[conn_index(wall_actual(b, s, w, x, y, z))];
    out->maxY = 1.5;
    return 1;
}
static int wall_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_DOWN ? block_default_should_side_render(b, s, w, x, y, z, side) : 1;
}
static BState wall_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_WALL_VARIANT, meta >= 0 && meta < 2 ? meta : 0); }
static int wall_meta(const Block *b, BState s) { return bs_get(s, &PROP_WALL_VARIANT); }
static FaceShape wall_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_UP || side == FACE_DOWN ? SHAPE_CENTER_BIG : SHAPE_MIDDLE_POLE_THICK;
}
static int wall_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    set_prop_model(b, s, bs_value_name(s, &PROP_WALL_VARIANT), "_wall", IGNORE_VARIANT, file, flen, variant, vlen);
    return 1;
}

static const BlockClass WALL = {
    .java_name = "BlockWall",
    .state_from_meta = wall_from_meta,
    .meta_from_state = wall_meta,
    .actual_state = wall_actual,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .is_passable = passable_false,
    .bounding_box = wall_bb,
    .collision_box = wall_collision,
    .should_side_render = wall_side,
    .face_shape = wall_face_shape,
    .damage_dropped = wall_meta,
    .model_location = wall_model,
};

/* ================================================================== BlockPane / BlockStainedGlassPane
 * b->data_int = canDrop */
static const AABB PANE_AABB[16] = {
    {0.4375, 0, 0.4375, 0.5625, 1, 0.5625}, {0.4375, 0, 0.4375, 0.5625, 1, 1}, {0, 0, 0.4375, 0.5625, 1, 0.5625}, {0, 0, 0.4375, 0.5625, 1, 1},
    {0.4375, 0, 0, 0.5625, 1, 0.5625}, {0.4375, 0, 0, 0.5625, 1, 1}, {0, 0, 0, 0.5625, 1, 0.5625}, {0, 0, 0, 0.5625, 1, 1},
    {0.4375, 0, 0.4375, 1, 1, 0.5625}, {0.4375, 0, 0.4375, 1, 1, 1}, {0, 0, 0.4375, 1, 1, 0.5625}, {0, 0, 0.4375, 1, 1, 1},
    {0.4375, 0, 0, 1, 1, 0.5625}, {0.4375, 0, 0, 1, 1, 1}, {0, 0, 0, 1, 1, 0.5625}, {0, 0, 0, 1, 1, 1},
};
static int pane_except(const Block *b) {
    int id = b->id;
    return is_shulker_id(id) || id == ID_LEAVES || id == ID_LEAVES2 || id == ID_BEACON || id == ID_CAULDRON ||
           id == ID_GLOWSTONE || id == ID_ICE || id == ID_SEA_LANTERN || id == ID_PISTON || id == ID_STICKY_PISTON ||
           id == ID_PISTON_HEAD || id == ID_MELON_BLOCK || id == ID_PUMPKIN || id == ID_LIT_PUMPKIN || id == ID_BARRIER;
}
static int pane_attaches(World *w, int x, int y, int z, Facing side) {
    BState o = world_get_state(w, x, y, z);
    const Block *ob = bs_block(o);
    FaceShape fs = ob->cls->face_shape(ob, o, w, x, y, z, side);
    return (!pane_except(ob) && fs == SHAPE_SOLID) || fs == SHAPE_MIDDLE_POLE_THIN;
}
static BState pane_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    s = bs_with(s, &PROP_NORTH, pane_attaches(w, x, y, z - 1, FACE_SOUTH));
    s = bs_with(s, &PROP_SOUTH, pane_attaches(w, x, y, z + 1, FACE_NORTH));
    s = bs_with(s, &PROP_WEST, pane_attaches(w, x - 1, y, z, FACE_EAST));
    return bs_with(s, &PROP_EAST, pane_attaches(w, x + 1, y, z, FACE_WEST));
}
static AABB pane_bb(const Block *b, BState s, World *w, int x, int y, int z) { return PANE_AABB[conn_index(pane_actual(b, s, w, x, y, z))]; }
static void pane_add_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    if (!g_collision_state_is_actual) s = pane_actual(b, s, w, x, y, z);
    block_add_box_if_intersects(x, y, z, mask, out, PANE_AABB[0]);
    if (bs_get(s, &PROP_NORTH)) block_add_box_if_intersects(x, y, z, mask, out, PANE_AABB[4]);
    if (bs_get(s, &PROP_SOUTH)) block_add_box_if_intersects(x, y, z, mask, out, PANE_AABB[1]);
    if (bs_get(s, &PROP_EAST)) block_add_box_if_intersects(x, y, z, mask, out, PANE_AABB[8]);
    if (bs_get(s, &PROP_WEST)) block_add_box_if_intersects(x, y, z, mask, out, PANE_AABB[2]);
}
static int pane_item_dropped(const Block *b, BState s, JRandom *r, int fortune) { return b->data_int ? b->item_id : ITEM_NONE; }
static int pane_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (BS_ID(world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side])) == b->id) return 0;
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
static FaceShape pane_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_UP || side == FACE_DOWN ? SHAPE_CENTER_SMALL : SHAPE_MIDDLE_POLE_THIN;
}
static BState color_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_COLOR, meta & 15); }
static int color_meta(const Block *b, BState s) { return bs_get(s, &PROP_COLOR); }
static int stained_pane_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    set_prop_model(b, s, bs_value_name(s, &PROP_COLOR), "_stained_glass_pane", IGNORE_COLOR, file, flen, variant, vlen);
    return 1;
}

#define PANE_COMMON \
    .actual_state = pane_actual, .is_opaque_cube = ret_false, .is_full_cube = ret_false, .bounding_box = pane_bb, \
    .add_collision_boxes = pane_add_boxes, .should_side_render = pane_side, .face_shape = pane_face_shape, \
    .item_dropped = pane_item_dropped
static const BlockClass PANE = { .java_name = "BlockPane", PANE_COMMON };
/* BlockStainedGlassPane.onBlockAdded / breakBlock -> BlockBeacon.updateColorAsync (blocks_terrain.c) */
void block_beacon_update_color(World *w, int x, int y, int z);
static void stained_pane_added(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b, s);
    block_beacon_update_color(w, x, y, z);
}
static void stained_pane_break(const Block *b, World *w, int x, int y, int z, BState s) {
    UNUSED(b, s);
    block_beacon_update_color(w, x, y, z);
}
static const BlockClass STAINED_PANE = {
    .java_name = "BlockStainedGlassPane", PANE_COMMON,
    .state_from_meta = color_from_meta, .meta_from_state = color_meta, .damage_dropped = color_meta,
    .model_location = stained_pane_model,
    .on_block_added = stained_pane_added, .break_block = stained_pane_break,
};

/* ================================================================== BlockDoor
 * b->data_int = door item id */
static BState door_actual(const Block *b, BState s, World *w, int x, int y, int z) {
    if (bs_get(s, &PROP_HALF_DOOR) == LOWER) {
        BState up = world_get_state(w, x, y + 1, z);
        if (BS_ID(up) == b->id)
            s = bs_with(bs_with(s, &PROP_HINGE, bs_get(up, &PROP_HINGE)), &PROP_POWERED, bs_get(up, &PROP_POWERED));
    } else {
        BState down = world_get_state(w, x, y - 1, z);
        if (BS_ID(down) == b->id)
            s = bs_with(bs_with(s, &PROP_HFACING, bs_get(down, &PROP_HFACING)), &PROP_OPEN, bs_get(down, &PROP_OPEN));
    }
    return s;
}
static AABB door_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    static const AABB S = {0, 0, 0, 1, 1, 0.1875}, N = {0, 0, 0.8125, 1, 1, 1}, W = {0.8125, 0, 0, 1, 1, 1}, E = {0, 0, 0, 0.1875, 1, 1};
    s = door_actual(b, s, w, x, y, z);
    int closed = bs_get(s, &PROP_OPEN) == 0, right = bs_get(s, &PROP_HINGE) == HINGE_RIGHT;
    switch (get_hf(s)) {
    case FACE_SOUTH: return closed ? S : (right ? E : W);
    case FACE_WEST: return closed ? W : (right ? S : N);
    case FACE_NORTH: return closed ? N : (right ? W : E);
    default: return closed ? E : (right ? N : S);
    }
}
/* BlockDoor.combineMetadata */
static int door_combine_meta(World *w, int x, int y, int z) {
    int n = legacy_meta(world_get_state(w, x, y, z)), top = (n & 8) != 0;
    int n2 = legacy_meta(world_get_state(w, x, y - 1, z));
    int n4 = legacy_meta(world_get_state(w, x, y + 1, z));
    int lower = top ? n2 : n, upper = top ? n : n4;
    return (lower & 7) | (top ? 8 : 0) | ((upper & 1) ? 16 : 0) | ((upper & 2) ? 32 : 0);
}
static int door_passable(const Block *b, World *w, int x, int y, int z) { return (door_combine_meta(w, x, y, z) & 4) != 0; }
static int door_close_sound(const Block *b) { return b->material == &MAT_IRON ? 1011 : 1012; }
static int door_open_sound(const Block *b) { return b->material == &MAT_IRON ? 1005 : 1006; }
static int door_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face,
                          float hx, float hy, float hz) {
    if (b->material == &MAT_IRON) return 0;
    int ly = bs_get(s, &PROP_HALF_DOOR) == LOWER ? y : y - 1;
    BState lower = ly == y ? s : world_get_state(w, x, ly, z);
    if (BS_ID(lower) != b->id) return 0;
    s = bs_cycle(lower, &PROP_OPEN);
    world_set_state(w, x, ly, z, s, SET_SEND_TO_CLIENT | SET_RERENDER_MAIN);
    world_mark_render_dirty(w, x, ly, z, x, y, z);
    world_play_event(w, player, bs_get(s, &PROP_OPEN) == 1 ? door_open_sound(b) : door_close_sound(b), x, y, z, 0);
    return 1;
}
static void door_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (bs_get(s, &PROP_HALF_DOOR) == UPPER) {
        BState down = world_get_state(w, x, y - 1, z);
        if (BS_ID(down) != b->id) set_air(w, x, y, z);
        else if (from->id != b->id) b->cls->neighbor_changed(b, down, w, x, y - 1, z, from, fx, fy, fz);
        return;
    }
    int broken = 0;
    BState up = world_get_state(w, x, y + 1, z);
    if (BS_ID(up) != b->id) { set_air(w, x, y, z); broken = 1; }
    if (!state_is_top_solid(world_get_state(w, x, y - 1, z))) {
        set_air(w, x, y, z);
        broken = 1;
        if (BS_ID(up) == b->id) set_air(w, x, y + 1, z);
    }
    if (broken) {
        if (!w->is_remote) block_drop_as_item(b, w, x, y, z, s, 0);
        return;
    }
    int p = world_is_block_powered(w, x, y, z) || world_is_block_powered(w, x, y + 1, z);
    if (from->id != b->id && (p || block_default_power(from)) && p != bs_get(up, &PROP_POWERED)) {
        world_set_state(w, x, y + 1, z, bs_with(up, &PROP_POWERED, p), SET_SEND_TO_CLIENT);
        if (p != bs_get(s, &PROP_OPEN)) {
            world_set_state(w, x, y, z, bs_with(s, &PROP_OPEN, p), SET_SEND_TO_CLIENT);
            world_mark_render_dirty(w, x, y, z, x, y, z);
            world_play_event(w, NULL, p ? door_open_sound(b) : door_close_sound(b), x, y, z, 0);
        }
    }
}
static int door_item_dropped(const Block *b, BState s, JRandom *r, int fortune) {
    return bs_get(s, &PROP_HALF_DOOR) == UPPER ? ITEM_NONE : b->data_int;
}
static int door_can_place(const Block *b, World *w, int x, int y, int z) {
    if (y >= 255) return 0;
    return state_is_top_solid(world_get_state(w, x, y - 1, z)) && mat_replaceable_at(w, x, y, z) && mat_replaceable_at(w, x, y + 1, z);
}
static int door_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return b->data_int; }
static void door_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *player) {
    int creative = player && entity_is_creative(player), half = bs_get(s, &PROP_HALF_DOOR);
    if (creative && half == UPPER && BS_ID(world_get_state(w, x, y - 1, z)) == b->id) set_air(w, x, y - 1, z);
    if (half == LOWER && BS_ID(world_get_state(w, x, y + 1, z)) == b->id) {
        if (creative) set_air(w, x, y, z);
        set_air(w, x, y + 1, z);
    }
}
static BState door_from_meta(const Block *b, int meta) {
    if (meta & 8) {
        BState s = bs_with(b->default_state, &PROP_HALF_DOOR, UPPER);
        return bs_with(bs_with(s, &PROP_HINGE, (meta & 1) ? HINGE_RIGHT : HINGE_LEFT), &PROP_POWERED, (meta & 2) != 0);
    }
    BState s = bs_with(b->default_state, &PROP_HALF_DOOR, LOWER);
    return bs_with(with_hf(s, facing_rotate_y_ccw(HORIZONTAL[meta & 3])), &PROP_OPEN, (meta & 4) != 0);
}
static int door_meta(const Block *b, BState s) {
    if (bs_get(s, &PROP_HALF_DOOR) == UPPER)
        return 8 | (bs_get(s, &PROP_HINGE) == HINGE_RIGHT ? 1 : 0) | (bs_get(s, &PROP_POWERED) == 1 ? 2 : 0);
    return facing_horizontal_index(facing_rotate_y(get_hf(s))) | (bs_get(s, &PROP_OPEN) == 1 ? 4 : 0);
}

static const BlockClass DOOR = {
    .java_name = "BlockDoor",
    .state_from_meta = door_from_meta,
    .meta_from_state = door_meta,
    .actual_state = door_actual,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = door_bb,
    .face_shape = shape_undefined,
    .is_passable = door_passable,
    .model_location = gate_model, /* ignore(POWERED) */
    .can_place_at = door_can_place,
    .on_activated = door_activated,
    .on_harvested = door_harvested,
    .neighbor_changed = door_neighbor,
    .item_dropped = door_item_dropped,
    .pick_item = door_pick,
};

/* ================================================================== BlockTrapDoor */
static AABB trapdoor_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    if (bs_get(s, &PROP_OPEN) == 1) {
        switch (get_hf(s)) {
        case FACE_SOUTH: return aabb(0, 0, 0, 1, 1, 0.1875);
        case FACE_WEST: return aabb(0.8125, 0, 0, 1, 1, 1);
        case FACE_EAST: return aabb(0, 0, 0, 0.1875, 1, 1);
        default: return aabb(0, 0, 0.8125, 1, 1, 1);
        }
    }
    return bs_get(s, &PROP_HALF_STAIRS) == TOP ? aabb(0, 0.8125, 0, 1, 1, 1) : aabb(0, 0, 0, 1, 0.1875, 1);
}
static int trapdoor_passable(const Block *b, World *w, int x, int y, int z) { return bs_get(world_get_state(w, x, y, z), &PROP_OPEN) == 0; }
static void trapdoor_sound(const Block *b, Entity *player, World *w, int x, int y, int z, int open) {
    int iron = b->material == &MAT_IRON;
    world_play_event(w, player, open ? (iron ? 1037 : 1007) : (iron ? 1036 : 1013), x, y, z, 0);
}
static int trapdoor_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face,
                              float hx, float hy, float hz) {
    if (b->material == &MAT_IRON) return 0;
    s = bs_cycle(s, &PROP_OPEN);
    world_set_state(w, x, y, z, s, SET_SEND_TO_CLIENT);
    trapdoor_sound(b, player, w, x, y, z, bs_get(s, &PROP_OPEN) == 1);
    return 1;
}
static void trapdoor_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (w->is_remote) return;
    int p = world_is_block_powered(w, x, y, z);
    if ((p || block_default_power(from)) && bs_get(s, &PROP_OPEN) != p) {
        world_set_state(w, x, y, z, bs_with(s, &PROP_OPEN, p), SET_SEND_TO_CLIENT);
        trapdoor_sound(b, NULL, w, x, y, z, p);
    }
}
static BState trapdoor_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                                 int meta, Entity *placer) {
    BState s = b->default_state;
    if (axis_of(face) != 1) {
        s = bs_with(with_hf(s, face), &PROP_OPEN, 0);
        s = bs_with(s, &PROP_HALF_STAIRS, hy > 0.5f ? TOP : BOTTOM);
    } else {
        s = bs_with(with_hf(s, FACE_OPPOSITE[placer_facing(placer)]), &PROP_OPEN, 0);
        s = bs_with(s, &PROP_HALF_STAIRS, face == FACE_UP ? BOTTOM : TOP);
    }
    if (world_is_block_powered(w, x, y, z)) s = bs_with(s, &PROP_OPEN, 1);
    return s;
}
static int place_on_side_true(const Block *b, World *w, int x, int y, int z, Facing side) { return 1; }
/* trapdoor meta facing order is N,S,W,E == PROP_HFACING index */
static BState trapdoor_from_meta(const Block *b, int meta) {
    BState s = bs_with(b->default_state, &PROP_HFACING, meta & 3);
    return bs_with(bs_with(s, &PROP_OPEN, (meta & 4) != 0), &PROP_HALF_STAIRS, (meta & 8) ? TOP : BOTTOM);
}
static int trapdoor_meta(const Block *b, BState s) {
    return bs_get(s, &PROP_HFACING) | (bs_get(s, &PROP_OPEN) == 1 ? 4 : 0) | (bs_get(s, &PROP_HALF_STAIRS) == TOP ? 8 : 0);
}
static FaceShape trapdoor_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    int half = bs_get(s, &PROP_HALF_STAIRS);
    if (((side == FACE_UP && half == TOP) || (side == FACE_DOWN && half == BOTTOM)) && bs_get(s, &PROP_OPEN) == 0) return SHAPE_SOLID;
    return SHAPE_UNDEFINED;
}

static const BlockClass TRAPDOOR = {
    .java_name = "BlockTrapDoor",
    .state_from_meta = trapdoor_from_meta,
    .meta_from_state = trapdoor_meta,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = trapdoor_bb,
    .face_shape = trapdoor_face_shape,
    .is_passable = trapdoor_passable,
    .can_place_on_side = place_on_side_true,
    .state_for_placement = trapdoor_placement,
    .on_activated = trapdoor_activated,
    .neighbor_changed = trapdoor_neighbor,
};

/* ================================================================== BlockLadder */
static AABB ladder_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    switch (get_hf(s)) {
    case FACE_NORTH: return aabb(0, 0, 0.8125, 1, 1, 1);
    case FACE_SOUTH: return aabb(0, 0, 0, 1, 1, 0.1875);
    case FACE_WEST: return aabb(0.8125, 0, 0, 1, 1, 1);
    default: return aabb(0, 0, 0, 0.1875, 1, 1);
    }
}
static int ladder_attach(World *w, int x, int y, int z, Facing f) {
    BState o = world_get_state(w, x, y, z);
    return !except_attach_piston(bs_block(o)) && face_shape_at(w, o, x, y, z, f) == SHAPE_SOLID && !can_provide_power(o);
}
static int ladder_place_on_side(const Block *b, World *w, int x, int y, int z, Facing side) {
    return ladder_attach(w, x - 1, y, z, side) || ladder_attach(w, x + 1, y, z, side) ||
           ladder_attach(w, x, y, z - 1, side) || ladder_attach(w, x, y, z + 1, side);
}
static BState ladder_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                               int meta, Entity *placer) {
    if (axis_of(face) != 1) {
        Facing o = FACE_OPPOSITE[face];
        if (ladder_attach(w, x + FACE_DX[o], y, z + FACE_DZ[o], face)) return with_hf(b->default_state, face);
    }
    for (int i = 0; i < 4; i++) { /* EnumFacing.Plane.HORIZONTAL order: N, E, S, W */
        static const Facing plane[4] = {FACE_NORTH, FACE_EAST, FACE_SOUTH, FACE_WEST};
        Facing f = plane[i], o = FACE_OPPOSITE[f];
        if (ladder_attach(w, x + FACE_DX[o], y, z + FACE_DZ[o], f)) return with_hf(b->default_state, f);
    }
    return b->default_state;
}
static void ladder_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    Facing f = get_hf(s), o = FACE_OPPOSITE[f];
    if (!ladder_attach(w, x + FACE_DX[o], y, z + FACE_DZ[o], f)) {
        block_drop_as_item(b, w, x, y, z, s, 0);
        set_air(w, x, y, z);
    }
}
static BState ladder_from_meta(const Block *b, int meta) {
    Facing f = (Facing)(meta % 6);
    if (axis_of(f) == 1) f = FACE_NORTH;
    return with_hf(b->default_state, f);
}
static int ladder_meta(const Block *b, BState s) { return (int)get_hf(s); }

static const BlockClass LADDER = {
    .java_name = "BlockLadder",
    .state_from_meta = ladder_from_meta,
    .meta_from_state = ladder_meta,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = ladder_bb,
    .face_shape = shape_undefined,
    .can_place_on_side = ladder_place_on_side,
    .state_for_placement = ladder_placement,
    .neighbor_changed = ladder_neighbor,
};

/* ================================================================== BlockCarpet */
static AABB carpet_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0, 0, 0, 1, 0.0625, 1); }
static int carpet_can_place(const Block *b, World *w, int x, int y, int z) {
    return mat_replaceable_at(w, x, y, z) && !world_is_air(w, x, y - 1, z);
}
static void carpet_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (world_is_air(w, x, y - 1, z)) {
        block_drop_as_item(b, w, x, y, z, s, 0);
        set_air(w, x, y, z);
    }
}
static int carpet_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (side == FACE_UP) return 1;
    if (BS_ID(world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side])) == b->id) return 1;
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
static FaceShape down_solid_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    return side == FACE_DOWN ? SHAPE_SOLID : SHAPE_UNDEFINED;
}
static int carpet_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    set_prop_model(b, s, bs_value_name(s, &PROP_COLOR), "_carpet", IGNORE_COLOR, file, flen, variant, vlen);
    return 1;
}

static const BlockClass CARPET = {
    .java_name = "BlockCarpet",
    .state_from_meta = color_from_meta,
    .meta_from_state = color_meta,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = carpet_bb,
    .should_side_render = carpet_side,
    .face_shape = down_solid_shape,
    .model_location = carpet_model,
    .can_place_at = carpet_can_place,
    .neighbor_changed = carpet_neighbor,
    .damage_dropped = color_meta,
};

/* ================================================================== BlockSnow (PROP_LAYERS index == layers - 1) */
static int snow_layers(BState s) { return bs_get(s, &PROP_LAYERS) + 1; }
static AABB snow_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0, 0, 0, 1, snow_layers(s) * 0.125, 1); }
static int snow_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    *out = snow_bb(b, s, w, x, y, z);
    out->maxY = (double)((float)(snow_layers(s) - 1) * 0.125f);
    return 1;
}
static int snow_passable(const Block *b, World *w, int x, int y, int z) { return snow_layers(world_get_state(w, x, y, z)) < 5; }
static int snow_top_solid(const Block *b, BState s) { return snow_layers(s) == 8; }
static int snow_can_place(const Block *b, World *w, int x, int y, int z) {
    BState d = world_get_state(w, x, y - 1, z);
    int id = BS_ID(d);
    if (id == ID_ICE || id == ID_PACKED_ICE || id == ID_BARRIER) return 0;
    return face_shape_at(w, d, x, y - 1, z, FACE_UP) == SHAPE_SOLID || blk_material(d) == &MAT_LEAVES ||
           (id == b->id && snow_layers(d) == 8);
}
static void snow_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!b->cls->can_place_at(b, w, x, y, z)) {
        block_drop_as_item(b, w, x, y, z, s, 0);
        set_air(w, x, y, z);
    }
}
static int snow_item_dropped(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_SNOWBALL; }
static int quantity_zero(const Block *b, BState s, int fortune, JRandom *r) { return 0; }
static void snow_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (world_get_light_for(w, LIGHT_BLOCK, x, y, z) > 11) {
        block_drop_as_item(b, w, x, y, z, world_get_state(w, x, y, z), 0);
        set_air(w, x, y, z);
    }
}
static int snow_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (side == FACE_UP) return 1;
    BState o = world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]);
    if (BS_ID(o) == b->id && snow_layers(o) >= snow_layers(s)) return 0;
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
static BState snow_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_LAYERS, meta & 7); }
static int snow_meta(const Block *b, BState s) { return bs_get(s, &PROP_LAYERS); }
static int snow_replaceable(const Block *b, World *w, int x, int y, int z) { return snow_layers(world_get_state(w, x, y, z)) == 1; }

static const BlockClass SNOW_LAYER = {
    .java_name = "BlockSnow",
    .state_from_meta = snow_from_meta,
    .meta_from_state = snow_meta,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .is_top_solid = snow_top_solid,
    .bounding_box = snow_bb,
    .collision_box = snow_collision,
    .should_side_render = snow_side,
    .face_shape = down_solid_shape,
    .is_replaceable = snow_replaceable,
    .is_passable = snow_passable,
    .can_place_at = snow_can_place,
    .neighbor_changed = snow_neighbor,
    .update_tick = snow_update_tick,
    .random_tick = snow_update_tick, /* Block.randomTick -> updateTick */
    .item_dropped = snow_item_dropped,
    .quantity_dropped = quantity_zero,
};

/* ================================================================== BlockEndRod */
static AABB end_rod_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    switch (axis_of((Facing)bs_get(s, &PROP_FACING))) {
    case 1: return aabb(0.375, 0, 0.375, 0.625, 1, 0.625);
    case 2: return aabb(0.375, 0.375, 0, 0.625, 0.625, 1);
    default: return aabb(0, 0.375, 0.375, 1, 0.625, 0.625);
    }
}
static int can_place_true(const Block *b, World *w, int x, int y, int z) { return 1; }
static BState end_rod_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                                int meta, Entity *placer) {
    Facing o = FACE_OPPOSITE[face];
    BState n = world_get_state(w, x + FACE_DX[o], y + FACE_DY[o], z + FACE_DZ[o]);
    if (BS_ID(n) == ID_END_ROD && (Facing)bs_get(n, &PROP_FACING) == face) return bs_with(b->default_state, &PROP_FACING, o);
    return bs_with(b->default_state, &PROP_FACING, face);
}
static void end_rod_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    Facing f = (Facing)bs_get(s, &PROP_FACING);
    double px = x + 0.55 - (double)(jr_next_float(r) * 0.1f);
    double py = y + 0.55 - (double)(jr_next_float(r) * 0.1f);
    double pz = z + 0.55 - (double)(jr_next_float(r) * 0.1f);
    float f1 = jr_next_float(r), f2 = jr_next_float(r);
    double d = (double)(0.4f - (f1 + f2) * 0.4f);
    if (jr_next_int_n(r, 5) == 0) {
        double vx = jr_next_gaussian(r) * 0.005, vy = jr_next_gaussian(r) * 0.005, vz = jr_next_gaussian(r) * 0.005;
        world_spawn_particle(w, PARTICLE_END_ROD, px + FACE_DX[f] * d, py + FACE_DY[f] * d, pz + FACE_DZ[f] * d, vx, vy, vz, 0);
    }
}
static BState end_rod_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_FACING, meta % 6); }
static int end_rod_meta(const Block *b, BState s) { return bs_get(s, &PROP_FACING); }

static const BlockClass END_ROD = {
    .java_name = "BlockEndRod",
    .state_from_meta = end_rod_from_meta,
    .meta_from_state = end_rod_meta,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = end_rod_bb,
    .face_shape = shape_undefined,
    .can_place_at = can_place_true,
    .state_for_placement = end_rod_placement,
    .random_display_tick = end_rod_display,
};

/* ================================================================== BlockAnvil (BlockFalling) */
static int can_fall_through(BState s) {
    const Material *m = blk_material(s);
    return BS_ID(s) == ID_FIRE || m == &MAT_AIR || m == &MAT_WATER || m == &MAT_LAVA;
}
static int falling_tick_rate(const Block *b, World *w) { return 2; }
static void falling_added(const Block *b, World *w, int x, int y, int z, BState s) {
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static void falling_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    world_schedule_update(w, x, y, z, b, b->cls->tick_rate(b, w), 0);
}
static void falling_update_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) {
    if (w->is_remote) return;
    if (!can_fall_through(world_get_state(w, x, y - 1, z)) || y < 0) return;
    if (!world_is_area_loaded(w, x - 32, y - 32, z - 32, x + 32, y + 32, z + 32)) {
        set_air(w, x, y, z);
        int ny = y - 1;
        while (can_fall_through(world_get_state(w, x, ny, z)) && ny > 0) ny--;
        if (ny > 0) world_set_state(w, x, ny + 1, z, b->default_state, SET_DEFAULT);
    } else {
        entity_spawn_falling_block(w, x + 0.5, y, z + 0.5, world_get_state(w, x, y, z));
    }
}
static void falling_display(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) {
    if (jr_next_int_n(r, 16) == 0 && can_fall_through(world_get_state(w, x, y - 1, z))) {
        double px = (double)((float)x + jr_next_float(r));
        double py = y - 0.05;
        double pz = (double)((float)z + jr_next_float(r));
        world_spawn_particle(w, PARTICLE_FALLING_DUST, px, py, pz, 0, 0, 0, b->id + (legacy_meta(s) << 12));
    }
}
static BState anvil_placement(const Block *b, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz,
                              int meta, Entity *placer) {
    Facing f = facing_rotate_y(placer_facing(placer));
    int dmg = meta >> 2;
    if (dmg < 0 || dmg > 2) { meta = 0; dmg = 0; } /* IllegalArgumentException fallback */
    return bs_with(with_hf(b->cls->state_from_meta(b, meta), f), &PROP_ANVIL_DAMAGE, dmg);
}
static int anvil_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face,
                           float hx, float hy, float hz) {
    void player_open_container(Entity *player, World *w, int x, int y, int z, int gui_kind);   /* glue.c */
    if (!w->is_remote && player) player_open_container(player, w, x, y, z, 10);   /* displayGui(Anvil): GuiKind GUI_ANVIL */
    return 1;
}
static int anvil_damage(const Block *b, BState s) { return bs_get(s, &PROP_ANVIL_DAMAGE); }
static AABB anvil_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    return axis_of(get_hf(s)) == 0 ? aabb(0, 0, 0.125, 1, 1, 0.875) : aabb(0.125, 0, 0, 0.875, 1, 1);
}
static BState anvil_from_meta(const Block *b, int meta) {
    return bs_with(with_hf(b->default_state, HORIZONTAL[meta & 3]), &PROP_ANVIL_DAMAGE, (meta & 15) >> 2);
}
static int anvil_meta(const Block *b, BState s) { return facing_horizontal_index(get_hf(s)) | (anvil_damage(b, s) << 2); }

static const BlockClass ANVIL = {
    .java_name = "BlockAnvil",
    .state_from_meta = anvil_from_meta,
    .meta_from_state = anvil_meta,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = anvil_bb,
    .should_side_render = ret_true_side,
    .face_shape = shape_undefined,
    .state_for_placement = anvil_placement,
    .on_activated = anvil_activated,
    .on_block_added = falling_added,
    .neighbor_changed = falling_neighbor,
    .update_tick = falling_update_tick,
    .random_display_tick = falling_display,
    .tick_rate = falling_tick_rate,
    .damage_dropped = anvil_damage,
};

/* ================================================================== BlockCake */
static AABB cake_bb(const Block *b, BState s, World *w, int x, int y, int z) {
    return aabb(0.0625 + 0.125 * bs_get(s, &PROP_BITES), 0, 0.0625, 0.9375, 0.5, 0.9375);
}
/* EntityPlayer.canEat(false): foodStats.needFood() && !capabilities.disableDamage */
static int player_can_eat(Entity *p) {
    Player *pl = p ? p->player : NULL;
    return pl && pl->food.food_level < 20 && !pl->disable_damage;
}
/* BlockCake.eatCake (FoodStats.addStats(2, 0.1f) + one bite) */
static int cake_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *player, int hand, Facing face,
                          float hx, float hy, float hz) {
    if (!player_can_eat(player)) return 0;
    void stat_add(Player *p, const char *name, int amount);   /* stats.c */
    stat_add(player->player, "stat.cakeSlicesEaten", 1);      /* EntityPlayer.addStat(StatList.CAKE_SLICES_EATEN) */
    FoodStats *fs = &player->player->food;
    fs->food_level = fs->food_level + 2 < 20 ? fs->food_level + 2 : 20;
    float sat = fs->saturation + 2.0f * 0.1f * 2.0f;
    fs->saturation = sat < (float)fs->food_level ? sat : (float)fs->food_level;
    int bites = bs_get(s, &PROP_BITES);
    if (bites < 6) world_set_state(w, x, y, z, bs_with(s, &PROP_BITES, bites + 1), SET_DEFAULT);
    else set_air(w, x, y, z);
    return 1;
}
static int cake_can_stay(World *w, int x, int y, int z) { return blk_material(world_get_state(w, x, y - 1, z))->solid; }
static int cake_can_place(const Block *b, World *w, int x, int y, int z) { return mat_replaceable_at(w, x, y, z) && cake_can_stay(w, x, y, z); }
static void cake_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    if (!cake_can_stay(w, x, y, z)) set_air(w, x, y, z);
}
static int item_none(const Block *b, BState s, JRandom *r, int fortune) { return ITEM_NONE; }
static int cake_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return ITEM_CAKE; }
static BState cake_from_meta(const Block *b, int meta) { return bs_with(b->default_state, &PROP_BITES, meta); }
static int cake_meta(const Block *b, BState s) { return bs_get(s, &PROP_BITES); }
static int ret_true(const Block *b, BState s) { return 1; }
static int cake_comparator(const Block *b, BState s, World *w, int x, int y, int z) { return (7 - bs_get(s, &PROP_BITES)) * 2; }

static const BlockClass CAKE = {
    .java_name = "BlockCake",
    .state_from_meta = cake_from_meta,
    .meta_from_state = cake_meta,
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = cake_bb,
    .face_shape = shape_undefined,
    .can_place_at = cake_can_place,
    .on_activated = cake_activated,
    .neighbor_changed = cake_neighbor,
    .item_dropped = item_none,
    .quantity_dropped = quantity_zero,
    .pick_item = cake_pick,
    .has_comparator_output = ret_true,
    .comparator_output = cake_comparator,
};

/* ================================================================== BlockGrassPath */
static int path_side(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    if (side == FACE_UP) return 1;
    if (side != FACE_DOWN) {
        BState o = world_get_state(w, x + FACE_DX[side], y, z + FACE_DZ[side]);
        return !blk_opaque(o) && BS_ID(o) != ID_FARMLAND && BS_ID(o) != ID_GRASS_PATH;
    }
    return block_default_should_side_render(b, s, w, x, y, z, side);
}
/* BlockGrassPath.updateBlockState -> BlockFarmland.turnToDirt (blocks_plants.c) */
void block_farmland_turn_to_dirt(World *w, int x, int y, int z);
static void path_update(World *w, int x, int y, int z) {
    if (blk_material(world_get_state(w, x, y + 1, z))->solid) block_farmland_turn_to_dirt(w, x, y, z);
}
static void path_added(const Block *b, World *w, int x, int y, int z, BState s) { path_update(w, x, y, z); }
static void path_neighbor(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) { path_update(w, x, y, z); }
static AABB path_bb(const Block *b, BState s, World *w, int x, int y, int z) { return aabb(0, 0, 0, 1, 0.9375, 1); }
static int path_item_dropped(const Block *b, BState s, JRandom *r, int fortune) { return ID_DIRT; }
static int path_pick(const Block *b, World *w, int x, int y, int z, BState s, int *damage) { *damage = 0; return b->item_id; }

static const BlockClass GRASS_PATH = {
    .java_name = "BlockGrassPath",
    .is_opaque_cube = ret_false,
    .is_full_cube = ret_false,
    .bounding_box = path_bb,
    .should_side_render = path_side,
    .face_shape = down_solid_shape,
    .on_block_added = path_added,
    .neighbor_changed = path_neighbor,
    .item_dropped = path_item_dropped,
    .pick_item = path_pick,
};

/* ================================================================== registration */
static void set_sound_key(Block *b, SoundTypeId sound, const char *key) { b->sound = sound; b->translation_key = key; }

static void reg_stairs(int id, const char *name, const Material *mat, float hardness, float resistance_field,
                       SoundTypeId sound, const char *key) {
    Block *b = block_register(id, name, &STAIRS, mat, 3, &PROP_HFACING, &PROP_HALF_STAIRS, &PROP_STAIRS_SHAPE);
    b->default_state = bs_with(with_hf(b->default_state, FACE_NORTH), &PROP_HALF_STAIRS, BOTTOM);
    b->default_state = bs_with(b->default_state, &PROP_STAIRS_SHAPE, SH_STRAIGHT);
    /* BlockStairs(modelState) constructor copies the model block's properties */
    block_set_hardness(b, hardness);
    block_set_resistance(b, resistance_field / 3.0f);
    b->sound = sound;
    b->light_opacity = 255;
    b->translation_key = key;
    b->layer = LAYER_SOLID;
}

static Block *reg_slab(int id, const char *name, const BlockClass *cls, const Material *mat, int dbl, const Property *variant,
                       float hardness, float resistance, SoundTypeId sound, const char *key) {
    Block *b;
    if (!dbl) b = block_register(id, name, cls, mat, 2, &PROP_HALF_SLAB, variant);
    else if (cls == &SLAB_STONE || cls == &SLAB_STONE_NEW) b = block_register(id, name, cls, mat, 2, &PROP_SEAMLESS, variant);
    else b = block_register(id, name, cls, mat, 1, variant);
    b->data_int = dbl;
    b->data = (void *)variant;
    /* BlockSlab constructor: fullBlock = isDouble(); setLightOpacity(255) */
    if (dbl) b->flags |= BF_FULL_BLOCK;
    else b->flags &= ~(uint32_t)BF_FULL_BLOCK;
    b->light_opacity = 255;
    BState s = b->default_state;
    s = dbl ? bs_with(s, &PROP_SEAMLESS, 0) : bs_with(s, &PROP_HALF_SLAB, BOTTOM);
    b->default_state = bs_with(s, variant, 0);
    block_set_hardness(b, hardness);
    block_set_resistance(b, resistance);
    set_sound_key(b, sound, key);
    return b;
}

static void reg_fence(int id, const char *name, const Material *mat, float resistance, SoundTypeId sound, const char *key) {
    Block *b = block_register(id, name, &FENCE, mat, 4, &PROP_NORTH, &PROP_EAST, &PROP_WEST, &PROP_SOUTH);
    b->default_state = BS_MAKE(id, 0); /* all false */
    block_set_hardness(b, 2.0f);
    block_set_resistance(b, resistance);
    set_sound_key(b, sound, key);
}

static void reg_gate(int id, const char *name, const char *key) {
    Block *b = block_register(id, name, &FENCE_GATE, &MAT_WOOD, 4, &PROP_HFACING, &PROP_OPEN, &PROP_POWERED, &PROP_IN_WALL);
    b->default_state = with_hf(BS_MAKE(id, 0), FACE_NORTH); /* open/powered/in_wall false */
    block_set_hardness(b, 2.0f);
    block_set_resistance(b, 5.0f);
    set_sound_key(b, SOUND_WOOD, key);
}

static void reg_door(int id, const char *name, const Material *mat, float hardness, SoundTypeId sound, const char *key, int item) {
    Block *b = block_register(id, name, &DOOR, mat, 5, &PROP_HALF_DOOR, &PROP_HFACING, &PROP_OPEN, &PROP_HINGE, &PROP_POWERED);
    BState s = with_hf(b->default_state, FACE_NORTH);
    s = bs_with(bs_with(s, &PROP_OPEN, 0), &PROP_HINGE, HINGE_LEFT);
    b->default_state = bs_with(bs_with(s, &PROP_POWERED, 0), &PROP_HALF_DOOR, LOWER);
    b->data_int = item;
    block_set_hardness(b, hardness);
    set_sound_key(b, sound, key);
    b->flags |= BF_NO_STATS;
    b->layer = LAYER_CUTOUT;
}

static void reg_trapdoor(int id, const char *name, const Material *mat, float hardness, SoundTypeId sound, const char *key) {
    Block *b = block_register(id, name, &TRAPDOOR, mat, 3, &PROP_HFACING, &PROP_OPEN, &PROP_HALF_STAIRS);
    b->default_state = bs_with(bs_with(with_hf(b->default_state, FACE_NORTH), &PROP_OPEN, 0), &PROP_HALF_STAIRS, BOTTOM);
    block_set_hardness(b, hardness);
    set_sound_key(b, sound, key);
    b->flags |= BF_NO_STATS;
    b->layer = LAYER_CUTOUT;
}

void blocks_register_shapes(void) {
    Block *b;

    /* ---- stairs: model block hardness / resistance field (already *3) / sound */
    reg_stairs(53, "oak_stairs", &MAT_WOOD, 2.0f, 15.0f, SOUND_WOOD, "stairsWood");
    reg_stairs(67, "stone_stairs", &MAT_ROCK, 2.0f, 30.0f, SOUND_STONE, "stairsStone");
    reg_stairs(108, "brick_stairs", &MAT_ROCK, 2.0f, 30.0f, SOUND_STONE, "stairsBrick");
    reg_stairs(109, "stone_brick_stairs", &MAT_ROCK, 1.5f, 30.0f, SOUND_STONE, "stairsStoneBrickSmooth");
    reg_stairs(114, "nether_brick_stairs", &MAT_ROCK, 2.0f, 30.0f, SOUND_STONE, "stairsNetherBrick");
    reg_stairs(128, "sandstone_stairs", &MAT_ROCK, 0.8f, 4.0f, SOUND_STONE, "stairsSandStone");
    reg_stairs(134, "spruce_stairs", &MAT_WOOD, 2.0f, 15.0f, SOUND_WOOD, "stairsWoodSpruce");
    reg_stairs(135, "birch_stairs", &MAT_WOOD, 2.0f, 15.0f, SOUND_WOOD, "stairsWoodBirch");
    reg_stairs(136, "jungle_stairs", &MAT_WOOD, 2.0f, 15.0f, SOUND_WOOD, "stairsWoodJungle");
    reg_stairs(156, "quartz_stairs", &MAT_ROCK, 0.8f, 4.0f, SOUND_STONE, "stairsQuartz");
    reg_stairs(163, "acacia_stairs", &MAT_WOOD, 2.0f, 15.0f, SOUND_WOOD, "stairsWoodAcacia");
    reg_stairs(164, "dark_oak_stairs", &MAT_WOOD, 2.0f, 15.0f, SOUND_WOOD, "stairsWoodDarkOak");
    reg_stairs(180, "red_sandstone_stairs", &MAT_ROCK, 0.8f, 4.0f, SOUND_STONE, "stairsRedSandStone");
    reg_stairs(ID_PURPUR_STAIRS, "purpur_stairs", &MAT_ROCK, 1.5f, 30.0f, SOUND_STONE, "stairsPurpur");

    /* ---- slabs */
    reg_slab(43, "double_stone_slab", &SLAB_STONE, &MAT_ROCK, 1, &PROP_STONE_SLAB_VARIANT, 2.0f, 10.0f, SOUND_STONE, "stoneSlab");
    reg_slab(44, "stone_slab", &SLAB_STONE, &MAT_ROCK, 0, &PROP_STONE_SLAB_VARIANT, 2.0f, 10.0f, SOUND_STONE, "stoneSlab");
    reg_slab(125, "double_wooden_slab", &SLAB_WOOD, &MAT_WOOD, 1, &PROP_WOOD, 2.0f, 5.0f, SOUND_WOOD, "woodSlab");
    reg_slab(126, "wooden_slab", &SLAB_WOOD, &MAT_WOOD, 0, &PROP_WOOD, 2.0f, 5.0f, SOUND_WOOD, "woodSlab");
    reg_slab(181, "double_stone_slab2", &SLAB_STONE_NEW, &MAT_ROCK, 1, &PROP_STONE_SLAB2_VARIANT, 2.0f, 10.0f, SOUND_STONE, "stoneSlab2");
    reg_slab(182, "stone_slab2", &SLAB_STONE_NEW, &MAT_ROCK, 0, &PROP_STONE_SLAB2_VARIANT, 2.0f, 10.0f, SOUND_STONE, "stoneSlab2");
    reg_slab(204, "purpur_double_slab", &SLAB_PURPUR, &MAT_ROCK, 1, &PROP_PURPUR_VARIANT, 2.0f, 10.0f, SOUND_STONE, "purpurSlab");
    reg_slab(205, "purpur_slab", &SLAB_PURPUR, &MAT_ROCK, 0, &PROP_PURPUR_VARIANT, 2.0f, 10.0f, SOUND_STONE, "purpurSlab");

    /* ---- fences, gates, wall */
    reg_fence(85, "fence", &MAT_WOOD, 5.0f, SOUND_WOOD, "fence");
    reg_fence(113, "nether_brick_fence", &MAT_ROCK, 10.0f, SOUND_STONE, "netherFence");
    reg_fence(188, "spruce_fence", &MAT_WOOD, 5.0f, SOUND_WOOD, "spruceFence");
    reg_fence(189, "birch_fence", &MAT_WOOD, 5.0f, SOUND_WOOD, "birchFence");
    reg_fence(190, "jungle_fence", &MAT_WOOD, 5.0f, SOUND_WOOD, "jungleFence");
    reg_fence(191, "dark_oak_fence", &MAT_WOOD, 5.0f, SOUND_WOOD, "darkOakFence");
    reg_fence(192, "acacia_fence", &MAT_WOOD, 5.0f, SOUND_WOOD, "acaciaFence");
    reg_gate(107, "fence_gate", "fenceGate");
    reg_gate(183, "spruce_fence_gate", "spruceFenceGate");
    reg_gate(184, "birch_fence_gate", "birchFenceGate");
    reg_gate(185, "jungle_fence_gate", "jungleFenceGate");
    reg_gate(186, "dark_oak_fence_gate", "darkOakFenceGate");
    reg_gate(187, "acacia_fence_gate", "acaciaFenceGate");

    b = block_register(ID_COBBLESTONE_WALL, "cobblestone_wall", &WALL, &MAT_ROCK, 6, &PROP_UP, &PROP_NORTH, &PROP_EAST,
                       &PROP_WEST, &PROP_SOUTH, &PROP_WALL_VARIANT);
    b->default_state = BS_MAKE(b->id, 0); /* all false, variant cobblestone */
    block_set_hardness(b, 2.0f);           /* BlockWall(cobblestone) */
    block_set_resistance(b, 30.0f / 3.0f);
    b->sound = SOUND_STONE;
    b->translation_key = "cobbleWall";

    /* ---- panes */
    b = block_register(ID_IRON_BARS, "iron_bars", &PANE, &MAT_IRON, 4, &PROP_NORTH, &PROP_EAST, &PROP_WEST, &PROP_SOUTH);
    b->data_int = 1;
    block_set_hardness(b, 5.0f);
    block_set_resistance(b, 10.0f);
    set_sound_key(b, SOUND_METAL, "fenceIron");
    b->layer = LAYER_CUTOUT_MIPPED;
    b = block_register(ID_GLASS_PANE, "glass_pane", &PANE, &MAT_GLASS, 4, &PROP_NORTH, &PROP_EAST, &PROP_WEST, &PROP_SOUTH);
    b->data_int = 0;
    block_set_hardness(b, 0.3f);
    set_sound_key(b, SOUND_GLASS, "thinGlass");
    b->layer = LAYER_CUTOUT_MIPPED;
    b = block_register(ID_STAINED_GLASS_PANE, "stained_glass_pane", &STAINED_PANE, &MAT_GLASS, 5, &PROP_NORTH, &PROP_EAST,
                       &PROP_WEST, &PROP_SOUTH, &PROP_COLOR);
    b->data_int = 0;
    b->default_state = BS_MAKE(b->id, 0); /* no connections, white */
    block_set_hardness(b, 0.3f);
    set_sound_key(b, SOUND_GLASS, "thinStainedGlass");
    b->layer = LAYER_TRANSLUCENT;

    /* ---- doors, trapdoors, ladder */
    reg_door(ID_WOODEN_DOOR, "wooden_door", &MAT_WOOD, 3.0f, SOUND_WOOD, "doorOak", ITEM_OAK_DOOR);
    reg_door(ID_IRON_DOOR, "iron_door", &MAT_IRON, 5.0f, SOUND_METAL, "doorIron", ITEM_IRON_DOOR);
    reg_door(193, "spruce_door", &MAT_WOOD, 3.0f, SOUND_WOOD, "doorSpruce", ITEM_SPRUCE_DOOR);
    reg_door(194, "birch_door", &MAT_WOOD, 3.0f, SOUND_WOOD, "doorBirch", ITEM_BIRCH_DOOR);
    reg_door(195, "jungle_door", &MAT_WOOD, 3.0f, SOUND_WOOD, "doorJungle", ITEM_JUNGLE_DOOR);
    reg_door(196, "acacia_door", &MAT_WOOD, 3.0f, SOUND_WOOD, "doorAcacia", ITEM_ACACIA_DOOR);
    reg_door(197, "dark_oak_door", &MAT_WOOD, 3.0f, SOUND_WOOD, "doorDarkOak", ITEM_DARK_OAK_DOOR);
    reg_trapdoor(ID_TRAPDOOR, "trapdoor", &MAT_WOOD, 3.0f, SOUND_WOOD, "trapdoor");
    reg_trapdoor(ID_IRON_TRAPDOOR, "iron_trapdoor", &MAT_IRON, 5.0f, SOUND_METAL, "ironTrapdoor");

    b = block_register(ID_LADDER, "ladder", &LADDER, &MAT_CIRCUITS, 1, &PROP_HFACING);
    b->default_state = with_hf(b->default_state, FACE_NORTH);
    block_set_hardness(b, 0.4f);
    set_sound_key(b, SOUND_LADDER, "ladder");
    b->layer = LAYER_CUTOUT;

    /* ---- carpet, snow layer */
    b = block_register(ID_CARPET, "carpet", &CARPET, &MAT_CARPET, 1, &PROP_COLOR);
    b->default_state = bs_with(b->default_state, &PROP_COLOR, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.1f);
    set_sound_key(b, SOUND_CLOTH, "woolCarpet");
    b->light_opacity = 0;

    b = block_register(ID_SNOW_LAYER, "snow_layer", &SNOW_LAYER, &MAT_SNOW, 1, &PROP_LAYERS);
    b->default_state = bs_with(b->default_state, &PROP_LAYERS, 0); /* layers=1 */
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.1f);
    set_sound_key(b, SOUND_SNOW, "snow");
    b->light_opacity = 0;

    /* ---- end rod, anvil, cake, grass path */
    b = block_register(ID_END_ROD, "end_rod", &END_ROD, &MAT_CIRCUITS, 1, &PROP_FACING);
    b->default_state = bs_with(b->default_state, &PROP_FACING, FACE_UP);
    block_set_hardness(b, 0.0f);
    block_set_light_level(b, 0.9375f);
    set_sound_key(b, SOUND_WOOD, "endRod");
    b->layer = LAYER_CUTOUT;

    b = block_register(ID_ANVIL, "anvil", &ANVIL, &MAT_ANVIL, 2, &PROP_HFACING, &PROP_ANVIL_DAMAGE);
    b->default_state = bs_with(with_hf(b->default_state, FACE_NORTH), &PROP_ANVIL_DAMAGE, 0);
    b->light_opacity = 0;
    block_set_hardness(b, 5.0f);
    b->sound = SOUND_ANVIL;
    block_set_resistance(b, 2000.0f);
    b->translation_key = "anvil";

    b = block_register(ID_CAKE, "cake", &CAKE, &MAT_CAKE, 1, &PROP_BITES);
    b->default_state = bs_with(b->default_state, &PROP_BITES, 0);
    b->flags |= BF_TICKS_RANDOMLY;
    block_set_hardness(b, 0.5f);
    set_sound_key(b, SOUND_CLOTH, "cake");
    b->flags |= BF_NO_STATS;
    b->layer = LAYER_CUTOUT;

    b = block_register(ID_GRASS_PATH, "grass_path", &GRASS_PATH, &MAT_GROUND, 0);
    b->light_opacity = 255;
    block_set_hardness(b, 0.65f);
    set_sound_key(b, SOUND_PLANT, "grassPath");
    b->flags |= BF_NO_STATS;
}

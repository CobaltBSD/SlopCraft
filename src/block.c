/* block.c - block registry, state index math, and the default Block behaviour. */
#include "block.h"
#include "mods.h"
#include "world.h"
#include "util.h"
#include "blocks_internal.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

void (*g_mods_blocks_hook)(void);   /* mods.h: set by mods_init, NULL in a program with no mod loader */

Block *BLOCKS[4096];
SC_THREAD_LOCAL Entity *g_block_collision_entity;   /* per thread: client and integrated server gather boxes at once */
int BLOCK_COUNT_MAX;
BState *g_block_legacy_to_state;   /* 65536 entries: (id << 4 | meta) -> state (block.h) */
#define legacy_to_state g_block_legacy_to_state
static StrMap block_names;

void boxlist_add(BoxList *l, AABB b) {
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->boxes = xrealloc(l->boxes, sizeof(AABB) * (size_t)l->cap);
    }
    l->boxes[l->count++] = b;
}

/* ------------------------------------------------------------------ materials */
/*                                 name     liq sol bl  bm  tr  tool rep opq push flam */
#define MAT(n, liq, sol, bl, bm, tr, tool, rep, push, flam) \
    {n, liq, sol, bl, bm, tr, tool, rep, (uint8_t)(!(tr) && (bm)), push, flam}
/* Material.isOpaque() = !isTranslucent && blocksMovement() */
const Material MAT_AIR            = MAT("air",            0, 0, 0, 0, 0, 0, 1, 0, 0);
const Material MAT_GRASS          = MAT("grass",          0, 1, 1, 1, 0, 0, 0, 0, 0);
const Material MAT_GROUND         = MAT("ground",         0, 1, 1, 1, 0, 0, 0, 0, 0);
const Material MAT_WOOD           = MAT("wood",           0, 1, 1, 1, 0, 0, 0, 0, 1);
const Material MAT_ROCK           = MAT("rock",           0, 1, 1, 1, 0, 1, 0, 0, 0);
const Material MAT_IRON           = MAT("iron",           0, 1, 1, 1, 0, 1, 0, 0, 0);
const Material MAT_ANVIL          = MAT("anvil",          0, 1, 1, 1, 0, 1, 0, 2, 0);
const Material MAT_WATER          = MAT("water",          1, 0, 1, 0, 0, 0, 1, 1, 0);
const Material MAT_LAVA           = MAT("lava",           1, 0, 1, 0, 0, 0, 1, 1, 0);
const Material MAT_LEAVES         = MAT("leaves",         0, 1, 1, 1, 1, 0, 0, 1, 1);
const Material MAT_PLANTS         = MAT("plants",         0, 0, 0, 0, 0, 0, 0, 1, 0);
const Material MAT_VINE           = MAT("vine",           0, 0, 0, 0, 0, 0, 1, 1, 1);
const Material MAT_SPONGE         = MAT("sponge",         0, 1, 1, 1, 0, 0, 0, 0, 0);
const Material MAT_CLOTH          = MAT("cloth",          0, 1, 1, 1, 0, 0, 0, 0, 1);
const Material MAT_FIRE           = MAT("fire",           0, 0, 0, 0, 0, 0, 1, 1, 0);
const Material MAT_SAND           = MAT("sand",           0, 1, 1, 1, 0, 0, 0, 0, 0);
const Material MAT_CIRCUITS       = MAT("circuits",       0, 0, 0, 0, 0, 0, 0, 1, 0);
const Material MAT_CARPET         = MAT("carpet",         0, 0, 0, 0, 0, 0, 0, 0, 1);
const Material MAT_GLASS          = MAT("glass",          0, 1, 1, 1, 1, 0, 0, 0, 0);
const Material MAT_REDSTONE_LIGHT = MAT("redstone_light", 0, 1, 1, 1, 0, 0, 0, 0, 0);
const Material MAT_TNT            = MAT("tnt",            0, 1, 1, 1, 1, 0, 0, 0, 1);
const Material MAT_CORAL          = MAT("coral",          0, 1, 1, 1, 0, 0, 0, 1, 0);
const Material MAT_ICE            = MAT("ice",            0, 1, 1, 1, 1, 0, 0, 0, 0);
const Material MAT_PACKED_ICE     = MAT("packed_ice",     0, 1, 1, 1, 0, 0, 0, 0, 0);
const Material MAT_SNOW           = MAT("snow",           0, 0, 0, 0, 1, 1, 1, 1, 0);
const Material MAT_CRAFTED_SNOW   = MAT("crafted_snow",   0, 1, 1, 1, 0, 1, 0, 0, 0);
const Material MAT_CACTUS         = MAT("cactus",         0, 1, 1, 1, 1, 0, 0, 1, 0);
const Material MAT_CLAY           = MAT("clay",           0, 1, 1, 1, 0, 0, 0, 0, 0);
const Material MAT_GOURD          = MAT("gourd",          0, 1, 1, 1, 0, 0, 0, 1, 0);
const Material MAT_DRAGON_EGG     = MAT("dragon_egg",     0, 1, 1, 1, 0, 0, 0, 1, 0);
const Material MAT_PORTAL         = MAT("portal",         0, 0, 0, 0, 0, 0, 0, 2, 0);
const Material MAT_CAKE           = MAT("cake",           0, 1, 1, 1, 0, 0, 0, 1, 0);
const Material MAT_WEB            = MAT("web",            0, 1, 1, 0, 0, 1, 0, 1, 0); /* blocksMovement=false */
const Material MAT_PISTON         = MAT("piston",         0, 1, 1, 1, 0, 0, 0, 2, 0);
const Material MAT_BARRIER        = MAT("barrier",        0, 1, 1, 1, 0, 1, 0, 2, 0);
const Material MAT_STRUCTURE_VOID = MAT("structure_void", 0, 0, 0, 0, 0, 0, 1, 0, 0);

/* ------------------------------------------------------------------ properties */
static const char *const V_BOOL[] = {"false", "true"};
static const char *const V_FACING[] = {"down", "up", "north", "south", "west", "east"};
static const char *const V_HFACING[] = {"north", "south", "west", "east"};
static const char *const V_AXIS[] = {"x", "y", "z"};
static const char *const V_HAXIS[] = {"x", "z"};
static const char *const V_LOG_AXIS[] = {"x", "y", "z", "none"};
static const char *const V_INT[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15"};
static const char *const V_INT1[] = {"1", "2", "3", "4", "5", "6", "7", "8"};
static const char *const V_COLOR[] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                      "silver", "cyan", "purple", "blue", "brown", "green", "red", "black"};
static const char *const V_WOOD[] = {"oak", "spruce", "birch", "jungle", "acacia", "dark_oak"};
static const char *const V_WOOD_NEW[] = {"acacia", "dark_oak"};
static const char *const V_TOP_BOTTOM[] = {"top", "bottom"};
static const char *const V_UPPER_LOWER[] = {"upper", "lower"};
static const char *const V_STAIRS_SHAPE[] = {"straight", "inner_left", "inner_right", "outer_left", "outer_right"};
static const char *const V_HINGE[] = {"left", "right"};
static const char *const V_RAIL[] = {"north_south", "east_west", "ascending_east", "ascending_west", "ascending_north",
                                     "ascending_south", "south_east", "south_west", "north_west", "north_east"};
static const char *const V_BED_PART[] = {"head", "foot"};
static const char *const V_WIRE[] = {"up", "side", "none"};

#define BOOLP(n) {n, 2, V_BOOL}
const Property PROP_FACING = {"facing", 6, V_FACING};
const Property PROP_HFACING = {"facing", 4, V_HFACING};
const Property PROP_AXIS = {"axis", 3, V_AXIS};
const Property PROP_HAXIS = {"axis", 2, V_HAXIS};
const Property PROP_LOG_AXIS = {"axis", 4, V_LOG_AXIS};
const Property PROP_POWERED = BOOLP("powered"), PROP_OPEN = BOOLP("open"), PROP_SNOWY = BOOLP("snowy"),
               PROP_TRIGGERED = BOOLP("triggered"), PROP_ENABLED = BOOLP("enabled"), PROP_DISARMED = BOOLP("disarmed"),
               PROP_ATTACHED = BOOLP("attached"), PROP_SUSPENDED = BOOLP("suspended"), PROP_OCCUPIED = BOOLP("occupied"),
               PROP_EXTENDED = BOOLP("extended"), PROP_SHORT = BOOLP("short"), PROP_LOCKED = BOOLP("locked"),
               PROP_CHECK_DECAY = BOOLP("check_decay"), PROP_DECAYABLE = BOOLP("decayable"), PROP_IN_WALL = BOOLP("in_wall"),
               PROP_HAS_RECORD = BOOLP("has_record"), PROP_EXPLODE = BOOLP("explode"), PROP_SEAMLESS = BOOLP("seamless"),
               PROP_NORTH = BOOLP("north"), PROP_SOUTH = BOOLP("south"), PROP_EAST = BOOLP("east"), PROP_WEST = BOOLP("west"),
               PROP_UP = BOOLP("up"), PROP_DOWN = BOOLP("down"), PROP_NODROP = BOOLP("nodrop");
const Property PROP_AGE1 = {"age", 2, V_INT}, PROP_AGE3 = {"age", 4, V_INT}, PROP_AGE5 = {"age", 6, V_INT},
               PROP_AGE7 = {"age", 8, V_INT}, PROP_AGE15 = {"age", 16, V_INT};
const Property PROP_LEVEL15 = {"level", 16, V_INT}, PROP_LEVEL3 = {"level", 4, V_INT}, PROP_POWER15 = {"power", 16, V_INT};
const Property PROP_LAYERS = {"layers", 8, V_INT1};   /* 1..8 -> index 0..7 */
const Property PROP_BITES = {"bites", 7, V_INT};
const Property PROP_ROTATION16 = {"rotation", 16, V_INT};
const Property PROP_MOISTURE = {"moisture", 8, V_INT};
const Property PROP_DELAY = {"delay", 4, V_INT1};     /* 1..4 -> index 0..3 */
const Property PROP_COLOR = {"color", 16, V_COLOR};
const Property PROP_WOOD_OLD = {"variant", 4, V_WOOD};
const Property PROP_WOOD_NEW = {"variant", 2, V_WOOD_NEW};
const Property PROP_WOOD = {"variant", 6, V_WOOD};
const Property PROP_HALF_SLAB = {"half", 2, V_TOP_BOTTOM};
const Property PROP_HALF_DOOR = {"half", 2, V_UPPER_LOWER};
const Property PROP_HALF_STAIRS = {"half", 2, V_TOP_BOTTOM};
const Property PROP_STAIRS_SHAPE = {"shape", 5, V_STAIRS_SHAPE};
const Property PROP_HINGE = {"hinge", 2, V_HINGE};
const Property PROP_RAIL_SHAPE = {"shape", 10, V_RAIL};
const Property PROP_RAIL_SHAPE_STRAIGHT = {"shape", 6, V_RAIL};
const Property PROP_BED_PART = {"part", 2, V_BED_PART};
const Property PROP_WIRE_N = {"north", 3, V_WIRE}, PROP_WIRE_S = {"south", 3, V_WIRE},
               PROP_WIRE_E = {"east", 3, V_WIRE}, PROP_WIRE_W = {"west", 3, V_WIRE};

/* ------------------------------------------------------------------ state math */
const Block *block_by_id(int id) {
    if (id < 0 || id >= 4096 || !BLOCKS[id]) return BLOCKS[0];
    return BLOCKS[id];
}

const Block *block_by_name(const char *name) {
    if (!strncmp(name, "minecraft:", 10)) name += 10;
    return strmap_get(&block_names, name);
}

static int prop_slot(const Block *b, const Property *p) {
    for (int i = 0; i < b->prop_count; i++) if (b->props[i] == p) return i;
    /* allow structurally equal properties (same name and value table) */
    for (int i = 0; i < b->prop_count; i++)
        if (!strcmp(b->props[i]->name, p->name) && b->props[i]->values == p->values && b->props[i]->count == p->count) return i;
    /* and equal ones, as Java's IProperty.equals has them (PropertyHelper: the name and the value class; PropertyInteger,
     * PropertyEnum: and the allowed values): a mod's block, whose properties are made at run time, has vanilla's
     * BlockLiquid.LEVEL when its own is "level" 0..15, as BlockFluidBase's LEVEL is under Forge */
    for (int i = 0; i < b->prop_count; i++) {
        const Property *q = b->props[i];
        if (q->count != p->count || strcmp(q->name, p->name)) continue;
        int j = 0;
        while (j < q->count && !strcmp(q->values[j], p->values[j])) j++;
        if (j == q->count) return i;
    }
    return -1;
}

int (*g_block_foreign_prop_hook)(const struct Block *b, BState s, const Property *p);

int bs_get(BState s, const Property *p) {
    const Block *b = bs_block(s);
    int k = prop_slot(b, p);
    if (k < 0) return (b->flags & BF_FOREIGN_PROPS) && g_block_foreign_prop_hook ? g_block_foreign_prop_hook(b, s, p) : -1;
    return (BS_INDEX(s) / b->prop_stride[k]) % b->props[k]->count;
}

int bs_has(BState s, const Property *p) {
    const Block *b = bs_block(s);
    if (prop_slot(b, p) >= 0) return 1;
    return (b->flags & BF_FOREIGN_PROPS) && g_block_foreign_prop_hook && g_block_foreign_prop_hook(b, s, p) >= 0;
}

BState bs_with(BState s, const Property *p, int v) {
    const Block *b = bs_block(s);
    int k = prop_slot(b, p);
    if (k < 0 || v < 0 || v >= b->props[k]->count) return s;
    int idx = BS_INDEX(s);
    int cur = (idx / b->prop_stride[k]) % b->props[k]->count;
    idx += (v - cur) * b->prop_stride[k];
    return BS_MAKE(b->id, idx);
}

BState bs_cycle(BState s, const Property *p) {
    int v = bs_get(s, p);
    if (v < 0) return s;
    const Block *b = bs_block(s);
    return bs_with(s, p, (v + 1) % b->props[prop_slot(b, p)]->count);
}

const char *bs_value_name(BState s, const Property *p) {
    int v = bs_get(s, p);
    return v < 0 ? "" : p->values[v];
}

int block_property_string(BState s, const Property *const *ignore, char *out, int len) {
    const Block *b = bs_block(s);
    int n = 0;
    out[0] = 0;
    for (int i = 0; i < b->prop_count; i++) {
        int skip = 0;
        for (const Property *const *ig = ignore; ig && *ig; ig++) if (!strcmp((*ig)->name, b->props[i]->name)) skip = 1;
        if (skip) continue;
        int v = (BS_INDEX(s) / b->prop_stride[i]) % b->props[i]->count;
        n += snprintf(out + n, (size_t)(len > n ? len - n : 0), "%s%s=%s", n ? "," : "", b->props[i]->name, b->props[i]->values[v]);
    }
    if (!n) n = snprintf(out, (size_t)len, "normal");
    return n;
}

int bs_to_string(BState s, char *out, int len) {
    const Block *b = bs_block(s);
    int n = snprintf(out, (size_t)len, strchr(b->name, ':') ? "%s" : "minecraft:%s", b->name);  /* mod namespace */
    if (b->prop_count) {
        char props[512];
        block_property_string(s, NULL, props, sizeof props);
        n += snprintf(out + n, (size_t)(len > n ? len - n : 0), "[%s]", props);
    }
    return n;
}

BState bs_parse(const char *str) {
    char name[128];
    const char *br = strchr(str, '[');
    size_t nl = br ? (size_t)(br - str) : strlen(str);
    if (nl >= sizeof name) return BS_AIR;
    memcpy(name, str, nl);
    name[nl] = 0;
    const Block *b = block_by_name(name);
    if (!b) return BS_AIR;
    BState s = b->default_state;
    if (br) {
        const char *p = br + 1;
        while (*p && *p != ']') {
            char key[64], val[64];
            int ki = 0, vi = 0;
            while (*p && *p != '=' && ki < 63) key[ki++] = *p++;
            key[ki] = 0;
            if (*p == '=') p++;
            while (*p && *p != ',' && *p != ']' && vi < 63) val[vi++] = *p++;
            val[vi] = 0;
            if (*p == ',') p++;
            for (int i = 0; i < b->prop_count; i++) {
                if (strcmp(b->props[i]->name, key)) continue;
                for (int v = 0; v < b->props[i]->count; v++)
                    if (!strcmp(b->props[i]->values[v], val)) s = bs_with(s, b->props[i], v);
            }
        }
    }
    return s;
}

BState block_state_from_meta(int id, int meta) {
    const Block *b = block_by_id(id & 0xFFF);
    return b->cls->state_from_meta(b, meta & 15);
}

BState block_state_from_legacy(int id, int meta) {
    return legacy_to_state[((id & 0xFFF) << 4) | (meta & 15)];
}

/* block.h. A class's java_name never changes, so the answer is kept per class: a small table per thread (the client
 * and the integrated server ask at once), direct-mapped on the class's address, which a mod's own classes have too. */
unsigned block_java_kind(const Block *b) {
    static SC_THREAD_LOCAL struct { const BlockClass *cls; unsigned kind; } memo[64];
    const BlockClass *c = b->cls;
    unsigned slot = (unsigned)((uintptr_t)c >> 4) & 63u;
    if (memo[slot].cls == c) return memo[slot].kind;
    const char *n = c->java_name;
    unsigned k = 0;
    if (n) {
        if (!strcmp(n, "BlockDoor")) k |= BJK_DOOR;
        if (!strncmp(n, "BlockRail", 9)) k |= BJK_RAIL;
        if (!strcmp(n, "BlockFence")) k |= BJK_FENCE;
        if (!strcmp(n, "BlockWall")) k |= BJK_WALL;
        if (!strcmp(n, "BlockFenceGate")) k |= BJK_FENCE_GATE;
    }
    memo[slot].cls = c;
    memo[slot].kind = k;
    return k;
}

int block_state_to_legacy(BState s, int *id) {
    const Block *b = bs_block(s);
    *id = b->id;
    return b->cls->meta_from_state(b, s) & 15;
}

/* ------------------------------------------------------------------ defaults */
static BState d_state_from_meta(const Block *b, int meta) { (void)meta; return b->default_state; }
static int d_meta_from_state(const Block *b, BState s) { (void)b; (void)s; return 0; }
BState block_default_actual_state(const Block *b, BState s, World *w, int x, int y, int z) { (void)b; (void)w; (void)x; (void)y; (void)z; return s; }
static int d_true(const Block *b, BState s) { (void)b; (void)s; return 1; }
static int d_false(const Block *b, BState s) { (void)b; (void)s; return 0; }
static int d_is_full_block(const Block *b, BState s) { (void)s; return (b->flags & BF_FULL_BLOCK) != 0; }
static int d_is_top_solid(const Block *b, BState s) { return b->material->opaque && b->cls->is_full_cube(b, s); }
static RenderType d_render_type(const Block *b, BState s) { (void)b; (void)s; return RENDER_MODEL; }
static AABB d_bounding_box(const Block *b, BState s, World *w, int x, int y, int z) {
    (void)b; (void)s; (void)w; (void)x; (void)y; (void)z;
    return aabb(0, 0, 0, 1, 1, 1);
}
int block_default_collision_box(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    *out = b->cls->bounding_box(b, s, w, x, y, z);
    return 1;
}
void block_add_box_if_intersects(int x, int y, int z, AABB mask, BoxList *out, AABB local) {
    AABB world_box = aabb_offset(local, x, y, z);
    if (aabb_intersects(mask, world_box)) boxlist_add(out, world_box);
}
void block_default_add_collision_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out) {
    AABB box;
    if (b->cls->collision_box(b, s, w, x, y, z, &box)) block_add_box_if_intersects(x, y, z, mask, out, box);
}
int (*g_block_air_collision_box)(const Block *b, BState s, World *w, int x, int y, int z, AABB *out);
int block_collides_never(const Block *b) {
    return g_block_air_collision_box && b->cls->add_collision_boxes == block_default_add_collision_boxes &&
           b->cls->collision_box == g_block_air_collision_box;
}
int block_collision_unit_cube(const Block *b) {
    return b->cls->add_collision_boxes == block_default_add_collision_boxes &&
           b->cls->collision_box == block_default_collision_box && b->cls->bounding_box == d_bounding_box;
}
/* Block.shouldSideBeRendered once the block's bounding box is known: the chunk mesher (render_block.c) asks it for
 * up to six faces of one block and fetches the box once, where the per-face entry point below fetches it each time. */
int block_default_side_with_box(const AABB *bb, World *w, int x, int y, int z, Facing side) {
    switch (side) {
    case FACE_DOWN: if (bb->minY > 0.0) return 1; break;
    case FACE_UP: if (bb->maxY < 1.0) return 1; break;
    case FACE_NORTH: if (bb->minZ > 0.0) return 1; break;
    case FACE_SOUTH: if (bb->maxZ < 1.0) return 1; break;
    case FACE_WEST: if (bb->minX > 0.0) return 1; break;
    case FACE_EAST: if (bb->maxX < 1.0) return 1; break;
    }
    return !blk_opaque(world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]));
}

int block_default_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    AABB bb = b->cls->bounding_box(b, s, w, x, y, z);
    return block_default_side_with_box(&bb, w, x, y, z, side);
}
static FaceShape d_face_shape(const Block *b, BState s, World *w, int x, int y, int z, Facing f) {
    (void)b; (void)s; (void)w; (void)x; (void)y; (void)z; (void)f;
    return SHAPE_SOLID;
}
int block_default_light_value(const Block *b, BState s) { (void)s; return b->light_value; }
int block_default_light_opacity(const Block *b, BState s) { (void)s; return b->light_opacity; }
#define d_light_value block_default_light_value
#define d_light_opacity block_default_light_opacity
int g_block_fastpath = 1;   /* block.h; SC_FASTPATH, read by blocks_init */
static int d_use_neighbor_brightness(const Block *b, BState s) { (void)s; return (b->flags & BF_USE_NEIGHBOR_BRIGHTNESS) != 0; }
static float d_ao_light_value(const Block *b, BState s) { (void)b; return blk_is_block_normal_cube(s) ? 0.2f : 1.0f; }
static int d_is_normal_cube(const Block *b, BState s) {
    return b->material->opaque && b->cls->is_full_cube(b, s) && !b->cls->can_provide_power(b, s);
}
static int d_is_replaceable(const Block *b, World *w, int x, int y, int z) { (void)b; (void)w; (void)x; (void)y; (void)z; return 0; }
static int d_is_passable(const Block *b, World *w, int x, int y, int z) { (void)w; (void)x; (void)y; (void)z; return !b->material->blocks_movement; }
static int d_can_collide_check(const Block *b, BState s, int liquid) { (void)b; (void)s; (void)liquid; return 1; }
static Vec3d d_get_offset(const Block *b, BState s, World *w, int x, int y, int z) {
    (void)s; (void)w; (void)y;
    if (b->offset == OFFSET_NONE) return v3d(0, 0, 0);
    /* MathHelper.getCoordinateRandom(x, 0, z) */
    int64_t l = (int64_t)(int32_t)((uint32_t)x * 3129871u) ^ (int64_t)((uint64_t)(int64_t)z * 116129781ULL) ^ 0;
    l = (int64_t)((uint64_t)l * (uint64_t)l * 42317861ULL + (uint64_t)l * 11ULL);
    return v3d(((double)((float)(l >> 16 & 15) / 15.0f) - 0.5) * 0.5,
               b->offset == OFFSET_XYZ ? ((double)((float)(l >> 20 & 15) / 15.0f) - 1.0) * 0.2 : 0.0,
               ((double)((float)(l >> 24 & 15) / 15.0f) - 0.5) * 0.5);
}
int block_default_model_location(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    snprintf(file, (size_t)flen, "%s", b->name);
    block_property_string(s, NULL, variant, vlen);
    return 1;
}
static int d_can_place_at(const Block *b, World *w, int x, int y, int z) {
    (void)b;
    return bs_block(world_get_state(w, x, y, z))->material->replaceable;
}
static int d_can_place_on_side(const Block *b, World *w, int x, int y, int z, Facing side) {
    (void)side;
    return b->cls->can_place_at(b, w, x, y, z);
}
static BState d_state_for_placement(const Block *b, World *w, int x, int y, int z, Facing face,
                                    float hx, float hy, float hz, int meta, Entity *placer) {
    (void)w; (void)x; (void)y; (void)z; (void)face; (void)hx; (void)hy; (void)hz; (void)placer;
    return b->cls->state_from_meta(b, meta);
}
static void d_on_placed_by(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, ItemStack *st) {
    (void)b; (void)w; (void)x; (void)y; (void)z; (void)s; (void)p; (void)st;
}
static int d_on_activated(const Block *b, World *w, int x, int y, int z, BState s, Entity *p, int hand, Facing f,
                          float hx, float hy, float hz) {
    (void)b; (void)w; (void)x; (void)y; (void)z; (void)s; (void)p; (void)hand; (void)f; (void)hx; (void)hy; (void)hz;
    return 0;
}
static void d_on_clicked(const Block *b, World *w, int x, int y, int z, Entity *p) { (void)b; (void)w; (void)x; (void)y; (void)z; (void)p; }
static void d_world_state_void(const Block *b, World *w, int x, int y, int z, BState s) { (void)b; (void)w; (void)x; (void)y; (void)z; (void)s; }
static void d_on_harvested(const Block *b, World *w, int x, int y, int z, BState s, Entity *p) { (void)b; (void)w; (void)x; (void)y; (void)z; (void)s; (void)p; }
static void d_neighbor_changed(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz) {
    (void)b; (void)s; (void)w; (void)x; (void)y; (void)z; (void)from; (void)fx; (void)fy; (void)fz;
}
static void d_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) { (void)b; (void)w; (void)x; (void)y; (void)z; (void)s; (void)r; }
static void d_random_tick(const Block *b, World *w, int x, int y, int z, BState s, JRandom *r) { b->cls->update_tick(b, w, x, y, z, s, r); }
static void d_display_tick(const Block *b, BState s, World *w, int x, int y, int z, JRandom *r) { (void)b; (void)w; (void)x; (void)y; (void)z; (void)s; (void)r; }
static int d_tick_rate(const Block *b, World *w) { (void)b; (void)w; return 10; }
static void d_entity_collision(const Block *b, World *w, int x, int y, int z, BState s, Entity *e) { (void)b; (void)w; (void)x; (void)y; (void)z; (void)s; (void)e; }
static void d_entity_walk(const Block *b, World *w, int x, int y, int z, Entity *e) { (void)b; (void)w; (void)x; (void)y; (void)z; (void)e; }
static void d_fallen_upon(const Block *b, World *w, int x, int y, int z, Entity *e, float d) {
    (void)b; (void)w; (void)x; (void)y; (void)z;
    entity_fall(e, d, 1.0f);
}
static void d_on_landed(const Block *b, World *w, Entity *e) { (void)b; (void)w; entity_set_motion_y(e, 0.0); }
static int d_power(const Block *b, BState s, World *w, int x, int y, int z, Facing f) { (void)b; (void)s; (void)w; (void)x; (void)y; (void)z; (void)f; return 0; }
static float d_hardness(const Block *b, BState s, World *w, int x, int y, int z) { (void)s; (void)w; (void)x; (void)y; (void)z; return b->hardness; }
static int d_item_dropped(const Block *b, BState s, JRandom *r, int fortune) { (void)s; (void)r; (void)fortune; return b->item_id; }
static int d_quantity_dropped(const Block *b, BState s, int fortune, JRandom *r) { (void)b; (void)s; (void)fortune; (void)r; return 1; }
static int d_damage_dropped(const Block *b, BState s) { (void)b; (void)s; return 0; }
static int d_pick_item(const Block *b, World *w, int x, int y, int z, BState s, int *damage) {
    (void)w; (void)x; (void)y; (void)z;
    *damage = b->cls->damage_dropped(b, s);
    return b->item_id;
}
static AABB d_selected_box(const Block *b, BState s, World *w, int x, int y, int z) {
    return b->cls->bounding_box(b, s, w, x, y, z);
}
static Nbt *d_pick_tag(const Block *b, World *w, int x, int y, int z, BState s) {
    (void)b; (void)w; (void)x; (void)y; (void)z; (void)s;
    return NULL;
}
static int d_event_received(const Block *b, BState s, World *w, int x, int y, int z, int id, int param) {
    (void)b; (void)s; (void)w; (void)x; (void)y; (void)z; (void)id; (void)param;
    return 0;
}
static int d_comparator_output(const Block *b, BState s, World *w, int x, int y, int z) { (void)b; (void)s; (void)w; (void)x; (void)y; (void)z; return 0; }

const BlockClass BLOCK_BASE = {
    .java_name = "Block",
    .state_from_meta = d_state_from_meta,
    .meta_from_state = d_meta_from_state,
    .actual_state = block_default_actual_state,
    .is_opaque_cube = d_true,
    .is_full_cube = d_true,
    .is_full_block = d_is_full_block,
    .is_top_solid = d_is_top_solid,
    .render_type = d_render_type,
    .bounding_box = d_bounding_box,
    .collision_box = block_default_collision_box,
    .add_collision_boxes = block_default_add_collision_boxes,
    .should_side_render = block_default_should_side_render,
    .face_shape = d_face_shape,
    .light_value = d_light_value,
    .light_opacity = d_light_opacity,
    .use_neighbor_brightness = d_use_neighbor_brightness,
    .ao_light_value = d_ao_light_value,
    .is_normal_cube = d_is_normal_cube,
    .is_replaceable = d_is_replaceable,
    .is_passable = d_is_passable,
    .can_collide_check = d_can_collide_check,
    .get_offset = d_get_offset,
    .model_location = block_default_model_location,
    .can_place_at = d_can_place_at,
    .can_place_on_side = d_can_place_on_side,
    .state_for_placement = d_state_for_placement,
    .on_placed_by = d_on_placed_by,
    .on_activated = d_on_activated,
    .on_clicked = d_on_clicked,
    .on_block_added = d_world_state_void,
    .break_block = d_world_state_void,
    .on_player_destroy = d_world_state_void,
    .on_harvested = d_on_harvested,
    .neighbor_changed = d_neighbor_changed,
    .update_tick = d_tick,
    .random_tick = d_random_tick,
    .random_display_tick = d_display_tick,
    .tick_rate = d_tick_rate,
    .on_entity_collision = d_entity_collision,
    .on_entity_walk = d_entity_walk,
    .on_fallen_upon = d_fallen_upon,
    .on_landed = d_on_landed,
    .weak_power = d_power,
    .strong_power = d_power,
    .can_provide_power = d_false,
    .block_hardness = d_hardness,
    .item_dropped = d_item_dropped,
    .quantity_dropped = d_quantity_dropped,
    .damage_dropped = d_damage_dropped,
    .pick_item = d_pick_item,
    .event_received = d_event_received,
    .has_comparator_output = d_false,
    .comparator_output = d_comparator_output,
    .pick_tag = d_pick_tag,
    .selected_box = d_selected_box,
};

int blk_is_normal_cube(BState s) { const Block *b = bs_block(s); return b->cls->is_normal_cube(b, s); }
int blk_is_block_normal_cube(BState s) { const Block *b = bs_block(s); return b->material->blocks_movement && b->cls->is_full_cube(b, s); }
int blk_causes_suffocation(BState s) { const Block *b = bs_block(s); return b->material->blocks_movement && b->cls->is_full_cube(b, b->default_state); }

/* the class stubs the block families share (blocks_internal.h) */
int blk_ret_false(const Block *b, BState s) { (void)b; (void)s; return 0; }
int blk_ret_true(const Block *b, BState s) { (void)b; (void)s; return 1; }
RenderType blk_render_invisible(const Block *b, BState s) { (void)b; (void)s; return RENDER_INVISIBLE; }
int blk_no_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out) {
    (void)b; (void)s; (void)w; (void)x; (void)y; (void)z; (void)out;
    return 0;
}
FaceShape blk_shape_undefined(const Block *b, BState s, World *w, int x, int y, int z, Facing side) {
    (void)b; (void)s; (void)w; (void)x; (void)y; (void)z; (void)side;
    return SHAPE_UNDEFINED;
}
int blk_no_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen) {
    (void)b; (void)s; (void)file; (void)flen; (void)variant; (void)vlen;
    return 0;
}
int blk_no_item(const Block *b, BState s, JRandom *r, int fortune) { (void)b; (void)s; (void)r; (void)fortune; return -1; }
int blk_zero_quantity(const Block *b, BState s, int fortune, JRandom *r) { (void)b; (void)s; (void)fortune; (void)r; return 0; }

/* ------------------------------------------------------------------ registration */
static int prop_cmp(const void *a, const void *b) {
    return strcmp((*(const Property *const *)a)->name, (*(const Property *const *)b)->name);
}

/* Fills unset function pointers of a class from BLOCK_BASE. Classes are const tables in the
 * families; we keep a patched private copy per distinct class pointer. */
#define MAX_CLASSES 256
static const BlockClass *class_src[MAX_CLASSES];
static BlockClass *class_fixed[MAX_CLASSES];
static int class_count;

static const BlockClass *complete_class(const BlockClass *c) {
    for (int i = 0; i < class_count; i++) if (class_src[i] == c) return class_fixed[i];
    if (class_count == MAX_CLASSES) fatal("too many block classes");
    BlockClass *f = xmalloc(sizeof *f);
    *f = *c;
    size_t n = sizeof(BlockClass) / sizeof(void *);
    void **dst = (void **)f;
    void *const *def = (void *const *)&BLOCK_BASE;
    for (size_t i = 0; i < n; i++) if (!dst[i]) dst[i] = def[i];
    class_src[class_count] = c;
    class_fixed[class_count++] = f;
    return f;
}

Block *block_register(int id, const char *name, const BlockClass *cls, const Material *mat, int prop_count, ...) {
    if (id < 0 || id >= 4096 || BLOCKS[id]) fatal("bad block registration %d %s", id, name);
    Block *b = xcalloc(1, sizeof *b);
    b->id = id;
    b->name = name;
    b->translation_key = name;
    b->cls = complete_class(cls ? cls : &BLOCK_BASE);
    b->material = mat;
    b->slipperiness = 0.6f;
    b->layer = LAYER_SOLID;
    b->sound = SOUND_STONE;
    b->item_id = id;
    va_list ap;
    va_start(ap, prop_count);
    if (prop_count > MAX_BLOCK_PROPS) fatal("too many props on %s", name);
    for (int i = 0; i < prop_count; i++) b->props[i] = va_arg(ap, const Property *);
    va_end(ap);
    b->prop_count = prop_count;
    qsort(b->props, (size_t)prop_count, sizeof b->props[0], prop_cmp);
    int stride = 1;
    for (int i = prop_count - 1; i >= 0; i--) { b->prop_stride[i] = stride; stride *= b->props[i]->count; }
    if (stride > 0xFFFF) fatal("too many states on %s", name);
    b->state_count = stride;
    b->default_state = BS_MAKE(id, 0);
    BLOCKS[id] = b;
    if (id + 1 > BLOCK_COUNT_MAX) BLOCK_COUNT_MAX = id + 1;
    strmap_put(&block_names, name, b);
    /* Block constructor: fullBlock / lightOpacity / translucent */
    if (b->cls->is_opaque_cube(b, b->default_state)) { b->flags |= BF_FULL_BLOCK; b->light_opacity = 255; }
    if (!mat->blocks_light) b->flags |= BF_TRANSLUCENT;
    return b;
}

void block_set_properties(Block *b, int n, const Property *const *props) {
    if (n > MAX_BLOCK_PROPS) fatal("too many props on %s", b->name);
    for (int i = 0; i < n; i++) b->props[i] = props[i];
    b->prop_count = n;
    qsort(b->props, (size_t)n, sizeof b->props[0], prop_cmp);
    int stride = 1;
    for (int i = n - 1; i >= 0; i--) { b->prop_stride[i] = stride; stride *= b->props[i]->count; }
    if (stride > 0xFFFF) fatal("too many states on %s", b->name);
    b->state_count = stride;
    b->default_state = BS_MAKE(b->id, 0);
}

void block_set_hardness(Block *b, float h) {
    b->hardness = h;
    if (b->resistance < h * 5.0f) b->resistance = h * 5.0f;
}
void block_set_resistance(Block *b, float r) { b->resistance = r * 3.0f; }
void block_set_light_level(Block *b, float f) { b->light_value = (int)(15.0f * f); }

void blocks_init(void) {
    if (legacy_to_state) return;
    const char *fp = getenv("SC_FASTPATH");
    g_block_fastpath = !(fp && *fp && atoi(fp) == 0);
    blocks_register_all();
    /* the mods' blocks, before the post-pass below and before the legacy id table is built: a mod block is a
     * Block like any other from here on. A no-op with no mods loaded. */
    if (g_mods_blocks_hook) g_mods_blocks_hook();
    if (!BLOCKS[0]) fatal("air not registered");
    /* post-registration pass from Block.registerBlocks */
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        Block *b = BLOCKS[id];
        if (!b) continue;
        if (b->material == &MAT_AIR) { b->flags &= ~(uint32_t)BF_USE_NEIGHBOR_BRIGHTNESS; continue; }
        int is_stairs = b->cls->java_name && !strcmp(b->cls->java_name, "BlockStairs");
        int is_slab = b->cls->java_name && !strncmp(b->cls->java_name, "BlockSlab", 9);
        int special = !strcmp(b->name, "farmland") || !strcmp(b->name, "grass_path");
        if (is_stairs || is_slab || special || (b->flags & BF_TRANSLUCENT) || b->light_opacity == 0)
            b->flags |= BF_USE_NEIGHBOR_BRIGHTNESS;
    }
    legacy_to_state = xcalloc(65536, sizeof(BState));
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) {
        Block *b = BLOCKS[id];
        if (!b) continue;
        if (!strcmp(b->name, "tripwire")) {
            for (int m = 0; m < 15; m++) legacy_to_state[(id << 4) | m] = b->cls->state_from_meta(b, m);
            continue;
        }
        /* getValidStates() order: the Cartesian product of the properties sorted by name, last property fastest, each
         * over its allowed values in vanilla order. That is our state index order except for booleans: PropertyBool
         * is ImmutableSet.of(true, false), the reverse of our {false, true}, so the last value put for a meta (the
         * one BLOCK_STATE_IDS keeps) has every unstored boolean FALSE (upper door half: open=false). */
        for (int j = 0; j < b->state_count; j++) {
            int idx = 0;
            for (int k = 0; k < b->prop_count; k++) {
                const Property *p = b->props[k];
                int v = (j / b->prop_stride[k]) % p->count;
                if (p->count == 2 && !strcmp(p->values[0], "false") && !strcmp(p->values[1], "true")) v = 1 - v;
                idx += v * b->prop_stride[k];
            }
            BState s = BS_MAKE(id, idx);
            int meta = b->cls->meta_from_state(b, s) & 15;
            legacy_to_state[(id << 4) | meta] = s;
        }
    }
    int n = 0;
    for (int id = 0; id < BLOCK_COUNT_MAX; id++) if (BLOCKS[id]) n++;
    log_info("registered %d blocks", n);
}

/* blocks_init's post-pass for one block registered after it ran - a Forge mod's, which arrive with the Forge
 * layer after the engine's registries exist (mods.c mods_flush_late). The same two things: the neighbour
 * brightness flag, and the block's rows of the legacy id table. */
void block_post_register_late(int id) {
    Block *b = id >= 0 && id < BLOCK_COUNT_MAX ? BLOCKS[id] : NULL;
    if (!b || !legacy_to_state) return;
    if (b->material == &MAT_AIR) b->flags &= ~(uint32_t)BF_USE_NEIGHBOR_BRIGHTNESS;
    else if ((b->flags & BF_TRANSLUCENT) || b->light_opacity == 0) b->flags |= BF_USE_NEIGHBOR_BRIGHTNESS;
    for (int j = 0; j < b->state_count; j++) {
        int idx = 0;
        for (int k = 0; k < b->prop_count; k++) {
            const Property *p = b->props[k];
            int v = (j / b->prop_stride[k]) % p->count;
            if (p->count == 2 && !strcmp(p->values[0], "false") && !strcmp(p->values[1], "true")) v = 1 - v;
            idx += v * b->prop_stride[k];
        }
        BState s = BS_MAKE(id, idx);
        int meta = b->cls->meta_from_state(b, s) & 15;
        legacy_to_state[(id << 4) | meta] = s;
    }
}

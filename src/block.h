/* block.h - block registry and block states, modelled on net.minecraft.block.Block / BlockStateContainer.
 *
 * A BState is (block_id << 16) | state_index. state_index enumerates the cartesian product of the
 * block's properties, with properties sorted by name (like vanilla's ImmutableSortedMap), the LAST
 * property varying fastest. This includes properties that are not stored in metadata and only
 * appear through getActualState (fence connections, stairs shape, ...).
 * Chunk storage keeps the vanilla (id << 4 | meta) form and converts via state_from_meta.
 */
#ifndef SC_BLOCK_H
#define SC_BLOCK_H

#include <stddef.h>   /* NULL (bs_block): OpenBSD's <stdint.h> does not bring it in */
#include <stdint.h>
#include "mathx.h"
#include "compat.h"

typedef uint32_t BState;
#define BS_ID(s)    ((int)((s) >> 16))
#define BS_INDEX(s) ((int)((s) & 0xFFFF))
#define BS_MAKE(id, idx) ((BState)(((uint32_t)(id) << 16) | (uint32_t)(idx)))
#define BS_AIR ((BState)0)

typedef struct World World;
typedef struct Entity Entity;
typedef struct ItemStack ItemStack;

/* ------------------------------------------------------------------ properties */
typedef struct Property {
    const char *name;
    int count;
    const char *const *values;  /* value names as they appear in blockstate json */
} Property;

/* Common properties (block_props.c). Value index conventions:
 *  bool:            0=false 1=true
 *  PROP_FACING:     index == Facing (down,up,north,south,west,east)
 *  PROP_HFACING:    north,south,west,east  -> Facing = index + 2
 *  PROP_AXIS:       x,y,z ; PROP_LOG_AXIS: x,y,z,none
 *  int props:       index == integer value (for range 0..N)
 */
extern const Property PROP_FACING, PROP_HFACING, PROP_AXIS, PROP_HAXIS, PROP_LOG_AXIS;
extern const Property PROP_POWERED, PROP_OPEN, PROP_SNOWY, PROP_TRIGGERED, PROP_ENABLED, PROP_DISARMED;
extern const Property PROP_ATTACHED, PROP_SUSPENDED, PROP_OCCUPIED, PROP_EXTENDED, PROP_SHORT, PROP_LOCKED;
extern const Property PROP_CHECK_DECAY, PROP_DECAYABLE, PROP_IN_WALL, PROP_HAS_RECORD, PROP_EXPLODE, PROP_SEAMLESS;
extern const Property PROP_NORTH, PROP_SOUTH, PROP_EAST, PROP_WEST, PROP_UP, PROP_DOWN;  /* bool */
extern const Property PROP_AGE3, PROP_AGE7, PROP_AGE15, PROP_AGE5, PROP_AGE1, PROP_LEVEL15, PROP_LEVEL3, PROP_POWER15;
extern const Property PROP_LAYERS, PROP_BITES, PROP_ROTATION16, PROP_MOISTURE, PROP_DELAY, PROP_NODROP;
extern const Property PROP_COLOR;       /* white..black (EnumDyeColor) */
extern const Property PROP_WOOD_OLD;    /* oak,spruce,birch,jungle */
extern const Property PROP_WOOD_NEW;    /* acacia,dark_oak */
extern const Property PROP_WOOD;        /* oak,spruce,birch,jungle,acacia,dark_oak */
extern const Property PROP_HALF_SLAB;   /* top,bottom */
extern const Property PROP_HALF_DOOR;   /* upper,lower */
extern const Property PROP_HALF_STAIRS; /* top,bottom */
extern const Property PROP_STAIRS_SHAPE;/* straight,inner_left,inner_right,outer_left,outer_right */
extern const Property PROP_HINGE;       /* left,right */
extern const Property PROP_RAIL_SHAPE, PROP_RAIL_SHAPE_STRAIGHT;
extern const Property PROP_BED_PART;    /* head,foot */
extern const Property PROP_WIRE_N, PROP_WIRE_S, PROP_WIRE_E, PROP_WIRE_W; /* up,side,none */

/* ------------------------------------------------------------------ materials */
typedef struct Material {
    const char *name;
    uint8_t liquid, solid, blocks_light, blocks_movement, translucent, requires_tool, replaceable, opaque;
    uint8_t push_reaction; /* 0 normal,1 destroy,2 block,3 ignore,4 push only */
    uint8_t flammable;
} Material;

extern const Material MAT_AIR, MAT_GRASS, MAT_GROUND, MAT_WOOD, MAT_ROCK, MAT_IRON, MAT_ANVIL, MAT_WATER,
    MAT_LAVA, MAT_LEAVES, MAT_PLANTS, MAT_VINE, MAT_SPONGE, MAT_CLOTH, MAT_FIRE, MAT_SAND, MAT_CIRCUITS,
    MAT_CARPET, MAT_GLASS, MAT_REDSTONE_LIGHT, MAT_TNT, MAT_CORAL, MAT_ICE, MAT_PACKED_ICE, MAT_SNOW,
    MAT_CRAFTED_SNOW, MAT_CACTUS, MAT_CLAY, MAT_GOURD, MAT_DRAGON_EGG, MAT_PORTAL, MAT_CAKE, MAT_WEB,
    MAT_PISTON, MAT_BARRIER, MAT_STRUCTURE_VOID;

/* ------------------------------------------------------------------ enums */
typedef enum { RENDER_INVISIBLE, RENDER_LIQUID, RENDER_ENTITYBLOCK_ANIMATED, RENDER_MODEL } RenderType;
typedef enum { LAYER_SOLID, LAYER_CUTOUT_MIPPED, LAYER_CUTOUT, LAYER_TRANSLUCENT, LAYER_COUNT } RenderLayer;
typedef enum { SHAPE_SOLID, SHAPE_BOWL, SHAPE_CENTER_SMALL, SHAPE_MIDDLE_POLE_THIN, SHAPE_CENTER,
               SHAPE_MIDDLE_POLE, SHAPE_CENTER_BIG, SHAPE_MIDDLE_POLE_THICK, SHAPE_UNDEFINED } FaceShape;
typedef enum { OFFSET_NONE, OFFSET_XZ, OFFSET_XYZ } OffsetType;
typedef enum { SOUND_WOOD, SOUND_GROUND, SOUND_PLANT, SOUND_STONE, SOUND_METAL, SOUND_GLASS, SOUND_CLOTH,
               SOUND_SAND, SOUND_SNOW, SOUND_LADDER, SOUND_ANVIL, SOUND_SLIME, SOUND_COUNT } SoundTypeId;

typedef struct { AABB *boxes; int count, cap; } BoxList;
void boxlist_add(BoxList *l, AABB b);

/* ------------------------------------------------------------------ block class (vtable) */
typedef struct Block Block;

typedef struct BlockClass {
    const char *java_name; /* e.g. "BlockStairs", for debugging */
    BState    (*state_from_meta)(const Block *b, int meta);
    int       (*meta_from_state)(const Block *b, BState s);
    BState    (*actual_state)(const Block *b, BState s, World *w, int x, int y, int z);
    int       (*is_opaque_cube)(const Block *b, BState s);
    int       (*is_full_cube)(const Block *b, BState s);
    int       (*is_full_block)(const Block *b, BState s);
    int       (*is_top_solid)(const Block *b, BState s);
    RenderType(*render_type)(const Block *b, BState s);
    AABB      (*bounding_box)(const Block *b, BState s, World *w, int x, int y, int z);
    /* returns 0 if no collision box (Block.NULL_AABB) */
    int       (*collision_box)(const Block *b, BState s, World *w, int x, int y, int z, AABB *out);
    void      (*add_collision_boxes)(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out);
    int       (*should_side_render)(const Block *b, BState s, World *w, int x, int y, int z, Facing side);
    FaceShape (*face_shape)(const Block *b, BState s, World *w, int x, int y, int z, Facing side);
    int       (*light_value)(const Block *b, BState s);
    int       (*light_opacity)(const Block *b, BState s);
    int       (*use_neighbor_brightness)(const Block *b, BState s);
    float     (*ao_light_value)(const Block *b, BState s);
    int       (*is_normal_cube)(const Block *b, BState s);
    int       (*is_replaceable)(const Block *b, World *w, int x, int y, int z);
    int       (*is_passable)(const Block *b, World *w, int x, int y, int z);
    int       (*can_collide_check)(const Block *b, BState s, int hit_if_liquid);
    Vec3d     (*get_offset)(const Block *b, BState s, World *w, int x, int y, int z);
    /* model / variant naming (BlockModelShapes state mappers). Writes blockstate file name
     * (without path/extension) and variant string. Returns 0 for builtin/no model. */
    int       (*model_location)(const Block *b, BState actual, char *file, int file_len, char *variant, int var_len);

    /* gameplay */
    int       (*can_place_at)(const Block *b, World *w, int x, int y, int z);
    int       (*can_place_on_side)(const Block *b, World *w, int x, int y, int z, Facing side);
    BState    (*state_for_placement)(const Block *b, World *w, int x, int y, int z, Facing face,
                                     float hx, float hy, float hz, int meta, Entity *placer);
    void      (*on_placed_by)(const Block *b, World *w, int x, int y, int z, BState s, Entity *placer, ItemStack *stack);
    int       (*on_activated)(const Block *b, World *w, int x, int y, int z, BState s, Entity *player,
                              int hand, Facing face, float hx, float hy, float hz);
    void      (*on_clicked)(const Block *b, World *w, int x, int y, int z, Entity *player);
    void      (*on_block_added)(const Block *b, World *w, int x, int y, int z, BState s);
    void      (*break_block)(const Block *b, World *w, int x, int y, int z, BState s);
    void      (*on_player_destroy)(const Block *b, World *w, int x, int y, int z, BState s);
    void      (*on_harvested)(const Block *b, World *w, int x, int y, int z, BState s, Entity *player);
    void      (*neighbor_changed)(const Block *b, BState s, World *w, int x, int y, int z, const Block *from, int fx, int fy, int fz);
    void      (*update_tick)(const Block *b, World *w, int x, int y, int z, BState s, JRandom *rand);
    void      (*random_tick)(const Block *b, World *w, int x, int y, int z, BState s, JRandom *rand);
    void      (*random_display_tick)(const Block *b, BState s, World *w, int x, int y, int z, JRandom *rand);
    int       (*tick_rate)(const Block *b, World *w);
    void      (*on_entity_collision)(const Block *b, World *w, int x, int y, int z, BState s, Entity *e);
    void      (*on_entity_walk)(const Block *b, World *w, int x, int y, int z, Entity *e);
    void      (*on_fallen_upon)(const Block *b, World *w, int x, int y, int z, Entity *e, float dist);
    void      (*on_landed)(const Block *b, World *w, Entity *e);
    int       (*weak_power)(const Block *b, BState s, World *w, int x, int y, int z, Facing side);
    int       (*strong_power)(const Block *b, BState s, World *w, int x, int y, int z, Facing side);
    int       (*can_provide_power)(const Block *b, BState s);
    float     (*block_hardness)(const Block *b, BState s, World *w, int x, int y, int z);
    /* drops: item id / count / damage (Block.getItemDropped etc). item id <0 = nothing */
    int       (*item_dropped)(const Block *b, BState s, JRandom *rand, int fortune);
    int       (*quantity_dropped)(const Block *b, BState s, int fortune, JRandom *rand);
    int       (*damage_dropped)(const Block *b, BState s);
    /* pick-block item (getItem) : returns item id, writes damage */
    int       (*pick_item)(const Block *b, World *w, int x, int y, int z, BState s, int *damage);
    int       (*event_received)(const Block *b, BState s, World *w, int x, int y, int z, int id, int param);
    int       (*has_comparator_output)(const Block *b, BState s);
    int       (*comparator_output)(const Block *b, BState s, World *w, int x, int y, int z);
    /* the tag of the pick-block stack when Block.getItem adds NBT (BlockBanner, BlockShulkerBox); NULL for none */
    struct Nbt *(*pick_tag)(const Block *b, World *w, int x, int y, int z, BState s);
    /* Block.getSelectedBoundingBox (the outline, block-relative; default: bounding_box; BlockCactus overrides) */
    AABB      (*selected_box)(const Block *b, BState s, World *w, int x, int y, int z);
} BlockClass;

enum {
    BF_TICKS_RANDOMLY   = 1 << 0,
    BF_FULL_BLOCK       = 1 << 1,   /* Block.fullBlock (derived from isOpaqueCube of default state) */
    BF_TRANSLUCENT      = 1 << 2,   /* Block.translucent */
    BF_USE_NEIGHBOR_BRIGHTNESS = 1 << 3,
    BF_HAS_TILE_ENTITY  = 1 << 4,
    BF_NO_STATS         = 1 << 5,
    BF_UNBREAKABLE      = 1 << 6,
    BF_LEAVES           = 1 << 7,   /* a mod's BlockLeaves (or a block drawn as leaves are): cut out with fancy graphics, as vanilla's */
    BF_WOOD             = 1 << 8,   /* a mod's block whose Forge isWood is true (vanilla's logs are known by id) */
    BF_FOREIGN_PROPS    = 1 << 9,   /* a mod's block with properties of its own, which vanilla's may equal (hook below) */
    BF_MOD_LIQUID       = 1 << 10,  /* a mod's BlockLiquid subclass: drawn and flowing as vanilla's water or lava */
    BF_MOD_FLUID        = 1 << 11,  /* a Forge IFluidBlock: its own code flows it, and it answers for its fill level */
    BF_FLUID_LIGHT      = 1 << 12,  /* a BlockFluidBase: getPackedLightmapCoords is the brighter of it and the block past its surface */
    BF_FLUID_LIGHT_DOWN = 1 << 13,  /* ... which is below it (densityDir 1, a gas), not above */
};

#define MAX_BLOCK_PROPS 10

struct Block {
    int id;
    const char *name;            /* registry name without namespace, e.g. "stone" */
    const char *translation_key; /* e.g. "tile.stone" without "tile." prefix handled in lang */
    const BlockClass *cls;
    const Material *material;
    float hardness, resistance, slipperiness, blast;
    int light_opacity;           /* Block.lightOpacity */
    int light_value;             /* Block.lightValue 0..15 */
    uint32_t flags;
    RenderLayer layer;
    SoundTypeId sound;
    OffsetType offset;
    int prop_count;
    const Property *props[MAX_BLOCK_PROPS]; /* sorted by name at registration */
    int prop_stride[MAX_BLOCK_PROPS];
    int state_count;
    BState default_state;
    int item_id;                 /* ItemBlock id (== block id for most) or -1 */
    void *data;                  /* per-block extra data (e.g. which variant family) */
    int data_int;
};

extern Block *BLOCKS[4096];   /* by id, NULL if unregistered */
/* The entity whose collision boxes are being gathered (World.getCollisionBoxes(entity, box)), for the one block whose
 * addCollisionBoxToList looks at it (BlockLilyPad ignores boats). Set by world_get_collision_boxes; NULL otherwise. */
extern SC_THREAD_LOCAL Entity *g_block_collision_entity;
extern int BLOCK_COUNT_MAX;   /* highest registered id + 1 */

void blocks_init(void);                /* registers all vanilla 1.12.2 blocks */
void block_post_register_late(int id); /* blocks_init's post-pass for a block registered after it (mods.c) */
const Block *block_by_id(int id);      /* never NULL: falls back to air */
const Block *block_by_name(const char *name); /* accepts "minecraft:stone" or "stone" */
/* block_by_id, inline: every block access in the game goes through here, and a call per lookup was a few per cent
 * of a chunk mesh build. BS_ID is never negative, so one unsigned compare covers block_by_id's range test. */
static inline const Block *bs_block(BState s) {
    unsigned id = (unsigned)BS_ID(s);
    const Block *b = id < 4096u ? BLOCKS[id] : NULL;
    return b ? b : BLOCKS[0];
}

/* state helpers */
int    bs_get(BState s, const Property *p);           /* value index, or -1 if block lacks property */
/* a BF_FOREIGN_PROPS block's value of a property it has not got by pointer or table: Java's IProperty.equals (a mod
 * fluid's "level" is BlockLiquid.LEVEL); -1 when it has none. Set by mods.c. */
extern int (*g_block_foreign_prop_hook)(const struct Block *b, BState s, const Property *p);
BState bs_with(BState s, const Property *p, int v);   /* no-op if block lacks property */
int    bs_has(BState s, const Property *p);
BState bs_cycle(BState s, const Property *p);
const char *bs_value_name(BState s, const Property *p);
int    bs_to_string(BState s, char *out, int len);    /* "minecraft:stairs[facing=north,...]" */
BState bs_parse(const char *str);                     /* inverse of bs_to_string; BS_AIR on failure */
/* Chunk storage -> state: Block.BLOCK_STATE_IDS.getByValue(id << 4 | meta), which is what vanilla uses to read chunk
 * sections (BlockStateContainer.setDataFromNBT), ChunkPrimer terrain and the global palette. That map is filled by
 * iterating getValidStates() (last property fastest) with last-put-wins, so properties that are not stored in the
 * metadata come back at their LAST allowed value, not the default. PropertyBool's values are (true, false), so every
 * unstored boolean is false (loaded dirt snowy=false, fence connections false, upper door half open=false); other
 * unstored properties take their last value (upper door half facing=east) until getActualState recomputes them.
 * This is vanilla behaviour; do not "fix" it here. */
BState block_state_from_legacy(int id, int meta);
/* the same, inline over block.c's table (blocks_init makes it), for world.c's per-block reads; a program that links the
 * generator without block.c (tests/test_gen.c) never reaches it */
extern BState *g_block_legacy_to_state;
static inline BState block_state_from_legacy_inl(int id, int meta) { return g_block_legacy_to_state[((id & 0xFFF) << 4) | (meta & 15)]; }
/* The Java classes a few hot paths ask a block about (pathfinding's node types, a liquid's flow test): the bits of
 * BJK_* its class's java_name answers to, worked out once per class (block.c) instead of a strcmp a question */
enum { BJK_DOOR = 1, BJK_RAIL = 2, BJK_FENCE = 4, BJK_WALL = 8, BJK_FENCE_GATE = 16 };
unsigned block_java_kind(const Block *b);
/* Block.getStateById / getBlockById(id).getStateFromMeta(meta): unstored properties keep their DEFAULT value. Use this
 * wherever vanilla goes through getStateFromMeta rather than the chunk table: item / command data values, falling
 * block and piston tile NBT (blockId + blockData / Data), block-state particles and sounds. */
BState block_state_from_meta(int id, int meta);
int    block_state_to_legacy(BState s, int *id);      /* state -> meta, id out */

/* registration helpers used by blocks_*.c */
Block *block_register(int id, const char *name, const BlockClass *cls, const Material *mat, int prop_count, ...);
/* a registered block's properties replaced by these n (a mod block's, known only at run time): sorted, strides
 * and state count recomputed, the default state reset to index 0 */
void   block_set_properties(Block *b, int n, const Property *const *props);
extern const BlockClass BLOCK_BASE;   /* vanilla Block defaults */
/* default implementations, for class tables that override only part of the behaviour */
BState block_default_actual_state(const Block *b, BState s, World *w, int x, int y, int z);
int    block_default_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side);
int    block_default_side_with_box(const AABB *bb, World *w, int x, int y, int z, Facing side);   /* the same, box given */
int    block_default_collision_box(const Block *b, BState s, World *w, int x, int y, int z, AABB *out);
void   block_default_add_collision_boxes(const Block *b, BState s, World *w, int x, int y, int z, AABB mask, BoxList *out);
void   block_add_box_if_intersects(int x, int y, int z, AABB mask, BoxList *out, AABB local);
/* b's addCollisionBoxToList is the default one over the default box: the whole block, at any position and state */
int    block_collision_unit_cube(const Block *b);
/* b's addCollisionBoxToList is air's, which adds nothing at any position (world.c's collision gathering passes stored
 * air over on the strength of it): the default one over air's collision box, which blocks_terrain.c names in
 * g_block_air_collision_box when it registers air (0 in a program that has not) */
extern int (*g_block_air_collision_box)(const Block *b, BState s, World *w, int x, int y, int z, AABB *out);
int    block_collides_never(const Block *b);
int    block_default_model_location(const Block *b, BState s, char *file, int flen, char *variant, int vlen);
/* builds "k=v,k=v" from the state's properties, skipping those in `ignore` (NULL-terminated) */
int    block_property_string(BState s, const Property *const *ignore, char *out, int len);

/* convenience wrappers that dispatch through the class table */
static inline int blk_opaque(BState s) { const Block *b = bs_block(s); return b->cls->is_opaque_cube(b, s); }
static inline int blk_full_cube(BState s) { const Block *b = bs_block(s); return b->cls->is_full_cube(b, s); }
/* Block.getLightOpacity / getLightValue. A class that keeps the base class's method answers the block's field, so
 * that is read without the indirect call (the light flood and Chunk.setBlockState ask it for every block they
 * touch); a class of its own (leaves, liquids, a mod's) is asked as before. g_block_fastpath is 0 under
 * SC_FASTPATH=0, which asks every class (and world.c's inline chunk look-up goes the long way). */
int block_default_light_value(const Block *b, BState s);
int block_default_light_opacity(const Block *b, BState s);
extern int g_block_fastpath;
static inline int blk_light_opacity(BState s) {
    const Block *b = bs_block(s);
    return b->cls->light_opacity == block_default_light_opacity && g_block_fastpath ? b->light_opacity : b->cls->light_opacity(b, s);
}
static inline int blk_light_value(BState s) {
    const Block *b = bs_block(s);
    return b->cls->light_value == block_default_light_value && g_block_fastpath ? b->light_value : b->cls->light_value(b, s);
}
static inline const Material *blk_material(BState s) { return bs_block(s)->material; }
int blk_is_normal_cube(BState s);
int blk_causes_suffocation(BState s);
int blk_is_block_normal_cube(BState s);

/* Vanilla builder-style setters (Block.setHardness, setResistance, setLightLevel) */
void block_set_light_level(Block *b, float f);
void block_set_resistance(Block *b, float r);
void block_set_hardness(Block *b, float h);

/* the block families' entry points the rest of the engine calls */
void  furnace_set_lit(World *w, int x, int y, int z, int lit);   /* BlockFurnace.setState (blocks_containers.c) */
int   chest_is_blocked(World *w, int x, int y, int z);           /* BlockChest.isBlocked: a solid block or a sitting cat above */
void  jukebox_insert_record(World *w, int x, int y, int z, BState s, const ItemStack *record);   /* BlockJukebox.insertRecord */
void  cauldron_fill_with_rain(World *w, int x, int y, int z);   /* BlockCauldron.fillWithRain */
/* BlockBed.getSafeExitLocation: 1 and the position, or 0 */
int   bed_get_safe_exit_location(World *w, int x, int y, int z, int tries, int *ox, int *oy, int *oz);
/* BlockObserver.observedNeighborChanged for every observer facing x y z (blocks_redstone.c) */
void  block_observer_notify(World *w, int x, int y, int z, const Block *changed, int fx, int fy, int fz);
float liquid_height_percent(int level);   /* BlockLiquid.getLiquidHeightPercent (blocks_liquids.c) */

/* soundtype.c */
float sound_type_volume(SoundTypeId t);
float sound_type_pitch(SoundTypeId t);
const char *sound_type_break(SoundTypeId t);
const char *sound_type_step(SoundTypeId t);
const char *sound_type_hit(SoundTypeId t);

#endif

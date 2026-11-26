/* blocks_internal.h - what the block families (block.c, blocks_*.c, block_patterns.c, treegen.c) share: the vanilla
 * block ids, the families' entry points and helpers, the class stubs. It is not private to them: entity_internal.h
 * includes it (so the whole entity system and the server files see it), and so do the renderer's block, tile and
 * colour code, world.c, the item and container code (crafting.c, dispense.c, enchant.c, item_use.c, player.c,
 * tileentity.c, gui.c, gui_sign.c), dimension.c, explosion.c, glue.c, game.c and the mod front ends (mods.c,
 * mod_lua.c) - for the ids and the families' entry points. */
#ifndef SC_BLOCKS_INTERNAL_H
#define SC_BLOCKS_INTERNAL_H

#include "block.h"
#include "world.h"
#include "entity.h"
#include "item.h"
#include "util.h"
#include <string.h>
#include <stdio.h>

/* Graphics level (Minecraft.gameSettings.fancyGraphics), toggles leaves opacity. */
extern int g_leaves_fancy;
/* The far ring's reduced detail (render_chunks.c, a mod's sc.view.set_far_detail): a section past 32 chunks meshed on a
 * batcher thread that has t_leaves_lite set sees leaves as fast graphics does - opaque, no faces between two of them.
 * g_leaves_lite_any is set once such a build may run, so that every other leaves question costs one load more. */
extern int g_leaves_lite_any;
extern SC_THREAD_LOCAL int t_leaves_lite;
static inline int leaves_fancy_now(void) { return g_leaves_fancy && !(g_leaves_lite_any && t_leaves_lite); }

/* Block.setBlockUnbreakable (block_set_hardness and the other builder-style setters: block.h) */
#define B_UNBREAKABLE(b) (block_set_hardness((b), -1.0f), (b)->flags |= BF_UNBREAKABLE)

/* Unused-parameter silencer for class function stubs: the arguments are named in an operand of sizeof, which is
 * never evaluated (so sc_unused_args is declared and never defined), and not in a comma expression, which gcc's
 * -Wunused-value reports once per argument. */
int sc_unused_args(int n, ...);
#define UNUSED(...) ((void)sizeof(sc_unused_args(0, __VA_ARGS__)))

/* The class stubs several families' tables point at (block.c): an int method that answers 0 / 1, render type
 * INVISIBLE, no collision box (Block.NULL_AABB), FaceShape UNDEFINED, no model, no item dropped (-1), no quantity. */
int        blk_ret_false(const Block *b, BState s);
int        blk_ret_true(const Block *b, BState s);
RenderType blk_render_invisible(const Block *b, BState s);
int        blk_no_collision(const Block *b, BState s, World *w, int x, int y, int z, AABB *out);
FaceShape  blk_shape_undefined(const Block *b, BState s, World *w, int x, int y, int z, Facing side);
int        blk_no_model(const Block *b, BState s, char *file, int flen, char *variant, int vlen);
int        blk_no_item(const Block *b, BState s, JRandom *r, int fortune);
int        blk_zero_quantity(const Block *b, BState s, int fortune, JRandom *r);

/* Horizontal facing <-> PROP_HFACING index */
static inline Facing hf_to_face(int idx) { return (Facing)(idx + 2); }
static inline int face_to_hf(Facing f) { return f >= FACE_NORTH ? (int)f - 2 : 0; }
/* EnumFacing.byHorizontalIndex(meta & 3) as PROP_HFACING index */
static inline int hf_from_horizontal_index(int i) { return face_to_hf(HORIZONTAL[i & 3]); }
static inline int hf_to_horizontal_index(int hf) { return facing_horizontal_index(hf_to_face(hf)); }

/* Block ids used in cross-block checks (vanilla Blocks.*). */
enum {
    ID_AIR = 0, ID_STONE = 1, ID_GRASS = 2, ID_DIRT = 3, ID_COBBLESTONE = 4, ID_PLANKS = 5, ID_SAPLING = 6,
    ID_BEDROCK = 7, ID_FLOWING_WATER = 8, ID_WATER = 9, ID_FLOWING_LAVA = 10, ID_LAVA = 11, ID_SAND = 12,
    ID_GRAVEL = 13, ID_LOG = 17, ID_LEAVES = 18, ID_SPONGE = 19, ID_GLASS = 20, ID_SANDSTONE = 24,
    ID_BED = 26, ID_STICKY_PISTON = 29, ID_WEB = 30, ID_TALLGRASS = 31, ID_DEADBUSH = 32, ID_PISTON = 33,
    ID_PISTON_HEAD = 34, ID_WOOL = 35, ID_PISTON_EXTENSION = 36, ID_YELLOW_FLOWER = 37, ID_RED_FLOWER = 38,
    ID_BROWN_MUSHROOM = 39, ID_RED_MUSHROOM = 40, ID_DOUBLE_STONE_SLAB = 43, ID_STONE_SLAB = 44, ID_TNT = 46,
    ID_OBSIDIAN = 49, ID_TORCH = 50, ID_FIRE = 51, ID_OAK_STAIRS = 53, ID_CHEST = 54, ID_REDSTONE_WIRE = 55,
    ID_CRAFTING_TABLE = 58, ID_WHEAT = 59, ID_FARMLAND = 60, ID_FURNACE = 61, ID_LIT_FURNACE = 62,
    ID_STANDING_SIGN = 63, ID_WOODEN_DOOR = 64, ID_LADDER = 65, ID_RAIL = 66, ID_WALL_SIGN = 68, ID_LEVER = 69,
    ID_IRON_DOOR = 71, ID_UNLIT_REDSTONE_TORCH = 75, ID_REDSTONE_TORCH = 76, ID_STONE_BUTTON = 77,
    ID_SNOW_LAYER = 78, ID_ICE = 79, ID_SNOW = 80, ID_CACTUS = 81, ID_CLAY = 82, ID_REEDS = 83, ID_JUKEBOX = 84,
    ID_FENCE = 85, ID_PUMPKIN = 86, ID_NETHERRACK = 87, ID_SOUL_SAND = 88, ID_GLOWSTONE = 89, ID_PORTAL = 90,
    ID_LIT_PUMPKIN = 91, ID_CAKE = 92, ID_UNPOWERED_REPEATER = 93, ID_POWERED_REPEATER = 94, ID_STAINED_GLASS = 95,
    ID_TRAPDOOR = 96, ID_STONEBRICK = 98, ID_IRON_BARS = 101, ID_GLASS_PANE = 102, ID_MELON_BLOCK = 103,
    ID_PUMPKIN_STEM = 104, ID_MELON_STEM = 105, ID_VINE = 106, ID_FENCE_GATE = 107, ID_MYCELIUM = 110,
    ID_WATERLILY = 111, ID_NETHER_BRICK_FENCE = 113, ID_NETHER_WART = 115, ID_CAULDRON = 118, ID_END_PORTAL = 119,
    ID_END_PORTAL_FRAME = 120, ID_END_STONE = 121, ID_REDSTONE_LAMP = 123, ID_LIT_REDSTONE_LAMP = 124,
    ID_DOUBLE_WOODEN_SLAB = 125, ID_WOODEN_SLAB = 126, ID_COCOA = 127, ID_TRIPWIRE_HOOK = 131, ID_TRIPWIRE = 132,
    ID_BEACON = 138, ID_COBBLESTONE_WALL = 139, ID_FLOWER_POT = 140, ID_CARROTS = 141, ID_POTATOES = 142,
    ID_WOODEN_BUTTON = 143, ID_SKULL = 144, ID_ANVIL = 145, ID_TRAPPED_CHEST = 146, ID_UNPOWERED_COMPARATOR = 149,
    ID_POWERED_COMPARATOR = 150, ID_DAYLIGHT_DETECTOR = 151, ID_REDSTONE_BLOCK = 152, ID_HOPPER = 154,
    ID_QUARTZ_BLOCK = 155, ID_STAINED_GLASS_PANE = 160, ID_LEAVES2 = 161, ID_LOG2 = 162, ID_SLIME = 165,
    ID_BARRIER = 166, ID_IRON_TRAPDOOR = 167, ID_SEA_LANTERN = 169, ID_CARPET = 171, ID_DOUBLE_PLANT = 175,
    ID_STANDING_BANNER = 176, ID_WALL_BANNER = 177, ID_DAYLIGHT_DETECTOR_INVERTED = 178, ID_DOUBLE_STONE_SLAB2 = 181,
    ID_STONE_SLAB2 = 182, ID_END_ROD = 198, ID_CHORUS_PLANT = 199, ID_CHORUS_FLOWER = 200, ID_PURPUR_DOUBLE_SLAB = 204,
    ID_PURPUR_SLAB = 205, ID_BEETROOTS = 207, ID_GRASS_PATH = 208, ID_END_GATEWAY = 209, ID_FROSTED_ICE = 212,
    ID_MAGMA = 213, ID_OBSERVER = 218, ID_WHITE_SHULKER_BOX = 219, ID_BLACK_SHULKER_BOX = 234,
    ID_CONCRETE = 251, ID_CONCRETE_POWDER = 252, ID_STRUCTURE_BLOCK = 255
};

/* Family registration entry points (one per blocks_*.c file). */
void blocks_register_terrain(void);    /* blocks_terrain.c    */
void blocks_register_building(void);   /* blocks_building.c   */
void blocks_register_plants(void);     /* blocks_plants.c     */
void blocks_register_redstone(void);   /* blocks_redstone.c   */
void blocks_register_shapes(void);     /* blocks_shapes.c     */
void blocks_register_containers(void); /* blocks_containers.c */
void blocks_register_liquids(void);    /* blocks_liquids.c    */

/* Shared helpers implemented in blocks_terrain.c */
int  block_is_exception_for_attaching(const Block *b);   /* Block.isExceptionBlockForAttaching */
int  block_can_sustain_plant_default(BState soil);        /* grass/dirt/farmland (BlockBush.canSustainBush) */
void block_drop_as_item(const Block *b, World *w, int x, int y, int z, BState s, int fortune);  /* dropBlockAsItem */
void block_drop_as_item_with_chance(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune);
/* Block.harvesters: the player harvesting the block whose drops are being made (Forge's HarvestDropsEvent names it),
 * set by the harvest around its drops; NULL otherwise. Per thread. */
void block_set_harvester(Entity *player);
void block_spawn_as_entity(World *w, int x, int y, int z, ItemStack st);
/* EntityFallingBlock -> BlockFalling callbacks (anvil land / break events, concrete powder hardening in liquid) */
void block_falling_on_end(World *w, int x, int y, int z, BState falling, BState hit);
void block_falling_on_broken(World *w, int x, int y, int z, BState falling);

/* Exported by blocks_liquids.c */
int    block_portal_try_create(World *w, int x, int y, int z);
/* BlockPortal.createPatternHelper: the BlockPattern.PatternHelper of the portal the block at (x, y, z) belongs to -
 * getForwards (horizontal), getFrontTopLeft, getWidth, getHeight (depth and up are always 1 and UP) */
typedef struct { Facing forwards; int top_left_x, top_left_y, top_left_z; int width, height; } PortalPattern;
void   block_portal_pattern(World *w, int x, int y, int z, PortalPattern *out);
Vec3d  liquid_flow_vector(World *w, int x, int y, int z, BState s);
float  liquid_block_height(World *w, int x, int y, int z, const Material *m);
double liquid_flow_direction(World *w, int x, int y, int z, const Material *m);
Vec3d  liquid_modify_acceleration(World *w, int x, int y, int z, Entity *e, Vec3d motion);
float  block_biome_temperature(World *w, int x, int y, int z);
/* Exported by blocks_plants.c */
int    block_try_bonemeal(World *w, int x, int y, int z, JRandom *rand);
int    block_plants_drop_with_chance(const Block *b, World *w, int x, int y, int z, BState s, float chance, int fortune);
int    block_plants_harvest(const Block *b, World *w, Entity *player, int x, int y, int z, BState s, const ItemStack *tool);
int    treegen_generate(World *w, JRandom *rand, int x, int y, int z, int kind, int wood_variant, int notify, int param1, int param2);

/* block_patterns.c */
int block_pumpkin_can_dispenser_place(World *w, int x, int y, int z);
int block_skull_can_dispenser_place(World *w, int x, int y, int z, int skull_meta);
int block_end_portal_try_create(World *w, int x, int y, int z);   /* BlockPattern portalShape */
void block_pumpkin_try_spawn_golem(World *w, int x, int y, int z);
void block_skull_check_wither_spawn(World *w, int x, int y, int z);

/* blocks_all.c: the families register their blocks here (blocks_*.c). Each sets fields after block_register
 * the same way vanilla chains setHardness()/setLightLevel()/... */
void blocks_register_all(void);

/* blocks_containers.c */
int block_spectator_open_container(World *w, int x, int y, int z, Entity *player);
void block_bed_drop(World *w, int x, int y, int z, BState s);

/* blocks_liquids.c */
int liquid_should_side_render(const Block *b, BState s, World *w, int x, int y, int z, Facing side);

/* blocks_plants.c */
void block_farmland_turn_to_dirt(World *w, int x, int y, int z);

/* blocks_redstone.c */
void daylight_detector_update_power(World *w, int x, int y, int z);
void block_piston_moving_drop(World *w, int x, int y, int z);

/* blocks_terrain.c */
void block_beacon_update_color(World *w, int x, int y, int z);

/* explosion.c */
void world_new_explosion(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int smoke);
int explosion_affected_blocks(World *w, Entity *exploder, double x, double y, double z, float size, int **xyz);
int explosion_victims(World *w, Entity *exploder, double x, double y, double z, float size, Entity ***out);
int explosion_hit_entities(World *w, Entity *exploder, double x, double y, double z, float size, Entity **hit, int nhit,
                           Entity ***players, double **knockback);
void explosion_destroy(World *w, Entity *exploder, double x, double y, double z, float size, int fire, int damages_terrain,
                       int particles, const int *xyz, int n);
void world_explode(World *w, Entity *source, double x, double y, double z, float strength, int fire, int smoke);

/* structure_block.c */
void structure_block_install(void);
int structure_block_used_by(World *w, int x, int y, int z, Entity *player);
void structure_block_created_by(World *w, int x, int y, int z, Entity *placer);
void structure_block_neighbor_changed(World *w, int x, int y, int z);

#endif

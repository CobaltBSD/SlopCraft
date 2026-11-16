/* item.c - item registry (Item.registerItems), item stacks, mining speeds and item-on-block use
 * (net.minecraft.item.*). Requires blocks_init() before item_init(). */
#include "item.h"
#include "mods.h"
#include "mods_reg.h"     /* the Lua mods' potions and potion types */
const char *attribute_name(int attr);   /* entity_living.c */
#include "stats.h"
#include "world.h"
#include "entity.h"
#include "player.h"
#include "util.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ external hooks (implemented elsewhere) */
void   player_open_sign_editor(Entity *player, int x, int y, int z);
int    block_portal_try_create(World *w, int x, int y, int z);
RayHit player_ray_trace_liquid(Entity *player, int stop_on_liquid);
/* must return 1 if the block is IGrowable and canGrow (and grow it when canUseBonemeal), else 0 */
int    block_try_bonemeal(World *w, int x, int y, int z, JRandom *rand);
/* World.checkNoEntityCollision(box, except): 1 if no live entity that preventEntitySpawning intersects */
int    world_check_no_entity_collision(World *w, AABB box, Entity *except);
/* InventoryPlayer.addItemStackToInventory: returns 1 if the whole stack was stored */
int    player_inventory_add(Entity *player, ItemStack *stack);
void   player_set_active_hand(Entity *player, int hand);
int    player_can_eat(Entity *player, int ignore_hunger);
/* ItemBlock.setTileEntityNBT + per tile type item values (bed color, banner base/patterns, skull type/owner with
 * rotation = extra). Returns 1 if BlockEntityTag data was applied (vanilla setTileEntityNBT result). */
int    tile_entity_apply_item(World *w, int x, int y, int z, Entity *player, const ItemStack *stack, int extra);
/* maps.c: ItemEmptyMap / ItemWritableBook / ItemWrittenBook.onItemRightClick (1 SUCCESS, 0 PASS) */
int    item_extra_right_click(const Item *it, World *w, Entity *player, int hand);

/* public extras (lead: please declare in item.h) */
const char *item_translation_key(const ItemStack *s);
int   stack_use_right_click(ItemStack *s, World *w, Entity *player, int hand);
int   stack_can_place_block_on_side(const ItemStack *s, World *w, int x, int y, int z, Facing side, Entity *player);
void  stack_damage_item(ItemStack *s, int amount, Entity *entity);
void  stack_on_block_destroyed(ItemStack *s, World *w, BState state, int x, int y, int z, Entity *entity);
void  stack_hit_entity(ItemStack *s, Entity *attacker);
int   stack_is_damageable(const ItemStack *s);
int   stack_is_stackable(const ItemStack *s);
int   stack_tags_equal(const ItemStack *a, const ItemStack *b);
int   stack_food_heal(const ItemStack *s);
float stack_food_saturation(const ItemStack *s);
int   item_use_action(const ItemStack *s);
int   item_use_duration(const ItemStack *s);
int   item_enchantability(const Item *it);
float item_attack_speed(const Item *it);
float item_armor_toughness(const Item *it);
int   item_is_block_item(const Item *it);
Nbt  *nbt_clone(const Nbt *t);
int   nbt_equal(const Nbt *a, const Nbt *b);

/* ------------------------------------------------------------------ internal item types */
enum {
    T_AIR, T_BLOCK, T_MULTI, T_CLOTH, T_COLORED, T_LEAVES, T_SLAB, T_SNOW, T_PISTON, T_ANVIL, T_LILYPAD, T_SHULKER,
    T_BANNER, /* last ItemBlock subclass */
    T_ITEM, T_PICKAXE, T_AXE, T_SPADE, T_SWORD, T_HOE, T_SHEARS,
    T_FOOD, T_SEEDFOOD, T_SOUP, T_FISH, T_GOLDAPPLE, T_CHORUS,
    T_SEEDS, T_SPECIAL, T_DOOR, T_BED, T_SIGN, T_SKULL, T_REDSTONE, T_FLINT, T_FIREBALL, T_BUCKET, T_MILK, T_DYE,
    T_COAL, T_ENDEREYE, T_ARMOR, T_BOW, T_SHIELD, T_POTION, T_THROWN_POTION, T_BOTTLE, T_THROWABLE, T_ARROW, T_MAP,
    T_RECORD, T_STUB,
    T_MOD          /* a Lua mod's own item: its behaviour is a callback, see mods.h */
};
#define IS_ITEMBLOCK(t) ((t) >= T_BLOCK && (t) <= T_BANNER)
#define IS_FOOD(t) ((t) >= T_FOOD && (t) <= T_CHORUS)

typedef struct {
    Item base;
    int type;
    int arg, arg2;          /* mapper / double slab / material / block ids / armor slot */
    int enchantability;
    float attack_speed, toughness;
    int always_edible;
    /* a Lua mod's item of a kind (item_set_mod_kind) */
    char *armor_tex;        /* "mod:name" of its armour texture */
    int repair_item;        /* getIsRepairable's material, -1 none (0: not set) */
    int lua_use;            /* its Lua on_use is asked before its kind's use */
    int eat_ticks;          /* ItemFood.itemUseDuration, 0 for vanilla's 32 */
} ItemX;
#define XI(it) ((const ItemX *)(it))

enum { CAT_BLOCKS = 4, CAT_NEUTRAL = 6, CAT_PLAYERS = 7 };
enum { PARTICLE_SMOKE_NORMAL = 11, PARTICLE_SMOKE_LARGE = 12 };

/* Vanilla's last item id is 2267. The array runs to ITEM_ID_LIMIT (Forge's 31999 + 1) so that mod items, which
 * start at MOD_ITEM_ID_FIRST (2268), have somewhere to live; with no mods loaded the tail is all NULL and nothing
 * reads it. g_block_item is indexed by BLOCK id, which runs to 4096 - vanilla stops at 255. */
#define MAX_ITEM_ID ITEM_ID_LIMIT
static ItemX *g_items[MAX_ITEM_ID];
static int g_block_item[4096];
static StrMap g_item_names;
static int g_inited;

void (*g_mods_items_hook)(void);    /* mods.h */

/* ------------------------------------------------------------------ name tables */
static const char *const N_STONE[] = {"stone", "granite", "graniteSmooth", "diorite", "dioriteSmooth", "andesite", "andesiteSmooth"};
static const char *const N_DIRT[] = {"default", "coarse", "podzol"};
static const char *const N_WOOD[] = {"oak", "spruce", "birch", "jungle", "acacia", "big_oak"};
static const char *const N_SAND[] = {"default", "red"};
static const char *const N_SANDSTONE[] = {"default", "chiseled", "smooth"};
static const char *const N_FLOWER_Y[] = {"dandelion"};
static const char *const N_FLOWER_R[] = {"poppy", "blueOrchid", "allium", "houstonia", "tulipRed", "tulipOrange", "tulipWhite", "tulipPink", "oxeyeDaisy"};
static const char *const N_SILVERFISH[] = {"stone", "cobble", "brick", "mossybrick", "crackedbrick", "chiseledbrick"};
static const char *const N_STONEBRICK[] = {"default", "mossy", "cracked", "chiseled"};
static const char *const N_WALL[] = {"normal", "mossy"};
static const char *const N_QUARTZ[] = {"default", "chiseled", "lines"};
static const char *const N_DPLANT[] = {"sunflower", "syringa", "grass", "fern", "rose", "paeonia"};
static const char *const N_PRISMARINE[] = {"rough", "bricks", "dark"};
static const char *const N_ANVIL[] = {"intact", "slightlyDamaged", "veryDamaged"};
static const char *const N_TALLGRASS[] = {"shrub", "grass", "fern"};
static const char *const N_STONESLAB[] = {"stone", "sand", "wood", "cobble", "brick", "smoothStoneBrick", "netherBrick", "quartz"};
static const char *const N_SKULL[] = {"skeleton", "wither", "zombie", "char", "creeper", "dragon"};
static const char *const N_FISH[] = {"cod", "salmon", "clownfish", "pufferfish"};
static const char *const COLOR_KEY[16] = {"white", "orange", "magenta", "lightBlue", "yellow", "lime", "pink", "gray",
                                          "silver", "cyan", "purple", "blue", "brown", "green", "red", "black"};
static const char *const COLOR_NAME[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                           "silver", "cyan", "purple", "blue", "brown", "green", "red", "black"};

enum { M_STONE, M_DIRT, M_WOOD, M_LOG2, M_SAND, M_SPONGE, M_SANDSTONE, M_FLOWER_Y, M_FLOWER_R, M_SILVERFISH,
       M_STONEBRICK, M_WALL, M_QUARTZ, M_DPLANT, M_PRISMARINE, M_ANVIL };

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
static const char *pick(const char *const *arr, int n, int i) { return arr[(i < 0 || i >= n) ? 0 : i]; }

static const char *mapper_name(int m, int d) {
    switch (m) {
    case M_STONE: return pick(N_STONE, COUNT(N_STONE), d);
    case M_DIRT: return pick(N_DIRT, COUNT(N_DIRT), d);
    case M_WOOD: return pick(N_WOOD, COUNT(N_WOOD), d);
    case M_LOG2: return pick(N_WOOD, COUNT(N_WOOD), d + 4);
    case M_SAND: return pick(N_SAND, COUNT(N_SAND), d);
    case M_SPONGE: return (d & 1) == 1 ? "wet" : "dry";
    case M_SANDSTONE: return pick(N_SANDSTONE, COUNT(N_SANDSTONE), d);
    case M_FLOWER_Y: return pick(N_FLOWER_Y, COUNT(N_FLOWER_Y), d);
    case M_FLOWER_R: return pick(N_FLOWER_R, COUNT(N_FLOWER_R), d);
    case M_SILVERFISH: return pick(N_SILVERFISH, COUNT(N_SILVERFISH), d);
    case M_STONEBRICK: return pick(N_STONEBRICK, COUNT(N_STONEBRICK), d);
    case M_WALL: return pick(N_WALL, COUNT(N_WALL), d);
    case M_QUARTZ: return pick(N_QUARTZ, COUNT(N_QUARTZ), d);
    case M_DPLANT: return pick(N_DPLANT, COUNT(N_DPLANT), d);
    case M_PRISMARINE: return pick(N_PRISMARINE, COUNT(N_PRISMARINE), d);
    case M_ANVIL: return pick(N_ANVIL, COUNT(N_ANVIL), d);
    }
    return "";
}

/* ------------------------------------------------------------------ block item table (Item.registerItemBlock) */
typedef struct { short id; const char *name; const char *key; uint8_t type; short arg; } BlockItemDef;

static const BlockItemDef BLOCK_ITEMS[] = {
    {0, "air", "air", T_AIR, 0},
    {1, "stone", "stone", T_MULTI, M_STONE},
    {2, "grass", "grass", T_COLORED, 0},
    {3, "dirt", "dirt", T_MULTI, M_DIRT},
    {4, "cobblestone", "stonebrick", T_BLOCK, 0},
    {5, "planks", "wood", T_MULTI, M_WOOD},
    {6, "sapling", "sapling", T_MULTI, M_WOOD},
    {7, "bedrock", "bedrock", T_BLOCK, 0},
    {12, "sand", "sand", T_MULTI, M_SAND},
    {13, "gravel", "gravel", T_BLOCK, 0},
    {14, "gold_ore", "oreGold", T_BLOCK, 0},
    {15, "iron_ore", "oreIron", T_BLOCK, 0},
    {16, "coal_ore", "oreCoal", T_BLOCK, 0},
    {17, "log", "log", T_MULTI, M_WOOD},
    {162, "log2", "log", T_MULTI, M_LOG2},
    {18, "leaves", "leaves", T_LEAVES, 0},
    {161, "leaves2", "leaves", T_LEAVES, 1},
    {19, "sponge", "sponge", T_MULTI, M_SPONGE},
    {20, "glass", "glass", T_BLOCK, 0},
    {21, "lapis_ore", "oreLapis", T_BLOCK, 0},
    {22, "lapis_block", "blockLapis", T_BLOCK, 0},
    {23, "dispenser", "dispenser", T_BLOCK, 0},
    {24, "sandstone", "sandStone", T_MULTI, M_SANDSTONE},
    {25, "noteblock", "musicBlock", T_BLOCK, 0},
    {27, "golden_rail", "goldenRail", T_BLOCK, 0},
    {28, "detector_rail", "detectorRail", T_BLOCK, 0},
    {29, "sticky_piston", "pistonStickyBase", T_PISTON, 0},
    {30, "web", "web", T_BLOCK, 0},
    {31, "tallgrass", "tallgrass", T_COLORED, 1},
    {32, "deadbush", "deadbush", T_BLOCK, 0},
    {33, "piston", "pistonBase", T_PISTON, 0},
    {35, "wool", "cloth", T_CLOTH, 0},
    {37, "yellow_flower", "flower1", T_MULTI, M_FLOWER_Y},
    {38, "red_flower", "flower2", T_MULTI, M_FLOWER_R},
    {39, "brown_mushroom", "mushroom", T_BLOCK, 0},
    {40, "red_mushroom", "mushroom", T_BLOCK, 0},
    {41, "gold_block", "blockGold", T_BLOCK, 0},
    {42, "iron_block", "blockIron", T_BLOCK, 0},
    {44, "stone_slab", "stoneSlab", T_SLAB, 43},
    {45, "brick_block", "brick", T_BLOCK, 0},
    {46, "tnt", "tnt", T_BLOCK, 0},
    {47, "bookshelf", "bookshelf", T_BLOCK, 0},
    {48, "mossy_cobblestone", "stoneMoss", T_BLOCK, 0},
    {49, "obsidian", "obsidian", T_BLOCK, 0},
    {50, "torch", "torch", T_BLOCK, 0},
    {198, "end_rod", "endRod", T_BLOCK, 0},
    {199, "chorus_plant", "chorusPlant", T_BLOCK, 0},
    {200, "chorus_flower", "chorusFlower", T_BLOCK, 0},
    {201, "purpur_block", "purpurBlock", T_BLOCK, 0},
    {202, "purpur_pillar", "purpurPillar", T_BLOCK, 0},
    {203, "purpur_stairs", "stairsPurpur", T_BLOCK, 0},
    {205, "purpur_slab", "purpurSlab", T_SLAB, 204},
    {52, "mob_spawner", "mobSpawner", T_BLOCK, 0},
    {53, "oak_stairs", "stairsWood", T_BLOCK, 0},
    {54, "chest", "chest", T_BLOCK, 0},
    {56, "diamond_ore", "oreDiamond", T_BLOCK, 0},
    {57, "diamond_block", "blockDiamond", T_BLOCK, 0},
    {58, "crafting_table", "workbench", T_BLOCK, 0},
    {60, "farmland", "farmland", T_BLOCK, 0},
    {61, "furnace", "furnace", T_BLOCK, 0},
    {65, "ladder", "ladder", T_BLOCK, 0},
    {66, "rail", "rail", T_BLOCK, 0},
    {67, "stone_stairs", "stairsStone", T_BLOCK, 0},
    {69, "lever", "lever", T_BLOCK, 0},
    {70, "stone_pressure_plate", "pressurePlateStone", T_BLOCK, 0},
    {72, "wooden_pressure_plate", "pressurePlateWood", T_BLOCK, 0},
    {73, "redstone_ore", "oreRedstone", T_BLOCK, 0},
    {76, "redstone_torch", "notGate", T_BLOCK, 0},
    {77, "stone_button", "button", T_BLOCK, 0},
    {78, "snow_layer", "snow", T_SNOW, 0},
    {79, "ice", "ice", T_BLOCK, 0},
    {80, "snow", "snow", T_BLOCK, 0},
    {81, "cactus", "cactus", T_BLOCK, 0},
    {82, "clay", "clay", T_BLOCK, 0},
    {84, "jukebox", "jukebox", T_BLOCK, 0},
    {85, "fence", "fence", T_BLOCK, 0},
    {188, "spruce_fence", "spruceFence", T_BLOCK, 0},
    {189, "birch_fence", "birchFence", T_BLOCK, 0},
    {190, "jungle_fence", "jungleFence", T_BLOCK, 0},
    {191, "dark_oak_fence", "darkOakFence", T_BLOCK, 0},
    {192, "acacia_fence", "acaciaFence", T_BLOCK, 0},
    {86, "pumpkin", "pumpkin", T_BLOCK, 0},
    {87, "netherrack", "hellrock", T_BLOCK, 0},
    {88, "soul_sand", "hellsand", T_BLOCK, 0},
    {89, "glowstone", "lightgem", T_BLOCK, 0},
    {91, "lit_pumpkin", "litpumpkin", T_BLOCK, 0},
    {96, "trapdoor", "trapdoor", T_BLOCK, 0},
    {97, "monster_egg", "monsterStoneEgg", T_MULTI, M_SILVERFISH},
    {98, "stonebrick", "stonebricksmooth", T_MULTI, M_STONEBRICK},
    {99, "brown_mushroom_block", "mushroom", T_BLOCK, 0},
    {100, "red_mushroom_block", "mushroom", T_BLOCK, 0},
    {101, "iron_bars", "fenceIron", T_BLOCK, 0},
    {102, "glass_pane", "thinGlass", T_BLOCK, 0},
    {103, "melon_block", "melon", T_BLOCK, 0},
    {106, "vine", "vine", T_COLORED, 0},
    {107, "fence_gate", "fenceGate", T_BLOCK, 0},
    {183, "spruce_fence_gate", "spruceFenceGate", T_BLOCK, 0},
    {184, "birch_fence_gate", "birchFenceGate", T_BLOCK, 0},
    {185, "jungle_fence_gate", "jungleFenceGate", T_BLOCK, 0},
    {186, "dark_oak_fence_gate", "darkOakFenceGate", T_BLOCK, 0},
    {187, "acacia_fence_gate", "acaciaFenceGate", T_BLOCK, 0},
    {108, "brick_stairs", "stairsBrick", T_BLOCK, 0},
    {109, "stone_brick_stairs", "stairsStoneBrickSmooth", T_BLOCK, 0},
    {110, "mycelium", "mycel", T_BLOCK, 0},
    {111, "waterlily", "waterlily", T_LILYPAD, 0},
    {112, "nether_brick", "netherBrick", T_BLOCK, 0},
    {113, "nether_brick_fence", "netherFence", T_BLOCK, 0},
    {114, "nether_brick_stairs", "stairsNetherBrick", T_BLOCK, 0},
    {116, "enchanting_table", "enchantmentTable", T_BLOCK, 0},
    {120, "end_portal_frame", "endPortalFrame", T_BLOCK, 0},
    {121, "end_stone", "whiteStone", T_BLOCK, 0},
    {206, "end_bricks", "endBricks", T_BLOCK, 0},
    {122, "dragon_egg", "dragonEgg", T_BLOCK, 0},
    {123, "redstone_lamp", "redstoneLight", T_BLOCK, 0},
    {126, "wooden_slab", "woodSlab", T_SLAB, 125},
    {128, "sandstone_stairs", "stairsSandStone", T_BLOCK, 0},
    {129, "emerald_ore", "oreEmerald", T_BLOCK, 0},
    {130, "ender_chest", "enderChest", T_BLOCK, 0},
    {131, "tripwire_hook", "tripWireSource", T_BLOCK, 0},
    {133, "emerald_block", "blockEmerald", T_BLOCK, 0},
    {134, "spruce_stairs", "stairsWoodSpruce", T_BLOCK, 0},
    {135, "birch_stairs", "stairsWoodBirch", T_BLOCK, 0},
    {136, "jungle_stairs", "stairsWoodJungle", T_BLOCK, 0},
    {137, "command_block", "commandBlock", T_BLOCK, 0},
    {138, "beacon", "beacon", T_BLOCK, 0},
    {139, "cobblestone_wall", "cobbleWall", T_MULTI, M_WALL},
    {143, "wooden_button", "button", T_BLOCK, 0},
    {145, "anvil", "anvil", T_ANVIL, M_ANVIL},
    {146, "trapped_chest", "chestTrap", T_BLOCK, 0},
    {147, "light_weighted_pressure_plate", "weightedPlate_light", T_BLOCK, 0},
    {148, "heavy_weighted_pressure_plate", "weightedPlate_heavy", T_BLOCK, 0},
    {151, "daylight_detector", "daylightDetector", T_BLOCK, 0},
    {152, "redstone_block", "blockRedstone", T_BLOCK, 0},
    {153, "quartz_ore", "netherquartz", T_BLOCK, 0},
    {154, "hopper", "hopper", T_BLOCK, 0},
    {155, "quartz_block", "quartzBlock", T_MULTI, M_QUARTZ},
    {156, "quartz_stairs", "stairsQuartz", T_BLOCK, 0},
    {157, "activator_rail", "activatorRail", T_BLOCK, 0},
    {158, "dropper", "dropper", T_BLOCK, 0},
    {159, "stained_hardened_clay", "clayHardenedStained", T_CLOTH, 0},
    {166, "barrier", "barrier", T_BLOCK, 0},
    {167, "iron_trapdoor", "ironTrapdoor", T_BLOCK, 0},
    {170, "hay_block", "hayBlock", T_BLOCK, 0},
    {171, "carpet", "woolCarpet", T_CLOTH, 0},
    {172, "hardened_clay", "clayHardened", T_BLOCK, 0},
    {173, "coal_block", "blockCoal", T_BLOCK, 0},
    {174, "packed_ice", "icePacked", T_BLOCK, 0},
    {163, "acacia_stairs", "stairsWoodAcacia", T_BLOCK, 0},
    {164, "dark_oak_stairs", "stairsWoodDarkOak", T_BLOCK, 0},
    {165, "slime", "slime", T_BLOCK, 0},
    {208, "grass_path", "grassPath", T_BLOCK, 0},
    {175, "double_plant", "doublePlant", T_MULTI, M_DPLANT},
    {95, "stained_glass", "stainedGlass", T_CLOTH, 0},
    {160, "stained_glass_pane", "thinStainedGlass", T_CLOTH, 0},
    {168, "prismarine", "prismarine", T_MULTI, M_PRISMARINE},
    {169, "sea_lantern", "seaLantern", T_BLOCK, 0},
    {179, "red_sandstone", "redSandStone", T_MULTI, M_SANDSTONE},
    {180, "red_sandstone_stairs", "stairsRedSandStone", T_BLOCK, 0},
    {182, "stone_slab2", "stoneSlab2", T_SLAB, 181},
    {210, "repeating_command_block", "repeatingCommandBlock", T_BLOCK, 0},
    {211, "chain_command_block", "chainCommandBlock", T_BLOCK, 0},
    {213, "magma", "magma", T_BLOCK, 0},
    {214, "nether_wart_block", "netherWartBlock", T_BLOCK, 0},
    {215, "red_nether_brick", "redNetherBrick", T_BLOCK, 0},
    {216, "bone_block", "boneBlock", T_BLOCK, 0},
    {217, "structure_void", "structureVoid", T_BLOCK, 0},
    {218, "observer", "observer", T_BLOCK, 0},
    /* 219..250 shulker boxes / glazed terracotta are generated in item_init */
    {251, "concrete", "concrete", T_CLOTH, 0},
    {252, "concrete_powder", "concretePowder", T_CLOTH, 0},
    {255, "structure_block", "structureBlock", T_BLOCK, 0},
};

/* ------------------------------------------------------------------ materials */
typedef struct { int level, uses; float efficiency, damage; int enchantability; } ToolMat;
enum { TM_WOOD, TM_STONE, TM_IRON, TM_DIAMOND, TM_GOLD };
static const ToolMat TOOL_MATS[5] = {
    {0, 59, 2.0f, 0.0f, 15}, {1, 131, 4.0f, 1.0f, 5}, {2, 250, 6.0f, 2.0f, 14}, {3, 1561, 8.0f, 3.0f, 10}, {0, 32, 12.0f, 0.0f, 22},
};
static const float AXE_DAMAGE[5] = {6.0f, 8.0f, 8.0f, 8.0f, 6.0f};
static const float AXE_SPEED[5] = {-3.2f, -3.2f, -3.1f, -3.0f, -3.0f};

typedef struct { int factor; int reduction[4]; int enchantability; float toughness; } ArmorMat;
enum { AM_LEATHER, AM_CHAIN, AM_IRON, AM_GOLD, AM_DIAMOND };
static const ArmorMat ARMOR_MATS[5] = {
    {5, {1, 2, 3, 1}, 15, 0.0f}, {15, {1, 4, 5, 2}, 12, 0.0f}, {15, {2, 5, 6, 2}, 9, 0.0f},
    {7, {1, 3, 5, 2}, 25, 0.0f}, {33, {3, 6, 8, 3}, 10, 2.0f},
};
static const int ARMOR_MAX_DAMAGE[4] = {13, 15, 16, 11};
enum { SLOT_FEET, SLOT_LEGS, SLOT_CHEST, SLOT_HEAD };  /* EntityEquipmentSlot.getIndex() */

/* ------------------------------------------------------------------ regular item table */
typedef struct { short id; const char *name; const char *key; uint8_t type, stack; short dmg; uint8_t sub; short a, b, h; float f; } ItemDef;

#define G(id, n, k)                 {id, n, k, T_ITEM, 64, 0, 0, 0, 0, 0, 0.0f}
#define G1(id, n, k)                {id, n, k, T_ITEM, 1, 0, 0, 0, 0, 0, 0.0f}
#define O(id, n, k, t, st, dm, sb)  {id, n, k, t, st, dm, sb, 0, 0, 0, 0.0f}
#define OA(id, n, k, t, st, a, b)   {id, n, k, t, st, 0, 0, a, b, 0, 0.0f}
#define TOOL(id, n, k, t, m)        {id, n, k, t, 1, -1, 0, m, 0, 0, 0.0f}
#define ARM(id, n, k, m, s)         {id, n, k, T_ARMOR, 1, -1, 0, m, s, 0, 0.0f}
#define FOOD(id, n, k, h, s)        {id, n, k, T_FOOD, 64, 0, 0, 0, 0, h, s}

static const ItemDef ITEMS[] = {
    TOOL(256, "iron_shovel", "shovelIron", T_SPADE, TM_IRON),
    TOOL(257, "iron_pickaxe", "pickaxeIron", T_PICKAXE, TM_IRON),
    TOOL(258, "iron_axe", "hatchetIron", T_AXE, TM_IRON),
    O(259, "flint_and_steel", "flintAndSteel", T_FLINT, 1, 64, 0),
    FOOD(260, "apple", "apple", 4, 0.3f),
    O(261, "bow", "bow", T_BOW, 1, 384, 0),
    O(262, "arrow", "arrow", T_ARROW, 64, 0, 0),
    O(263, "coal", "coal", T_COAL, 64, 0, 1),
    G(264, "diamond", "diamond"),
    G(265, "iron_ingot", "ingotIron"),
    G(266, "gold_ingot", "ingotGold"),
    TOOL(267, "iron_sword", "swordIron", T_SWORD, TM_IRON),
    TOOL(268, "wooden_sword", "swordWood", T_SWORD, TM_WOOD),
    TOOL(269, "wooden_shovel", "shovelWood", T_SPADE, TM_WOOD),
    TOOL(270, "wooden_pickaxe", "pickaxeWood", T_PICKAXE, TM_WOOD),
    TOOL(271, "wooden_axe", "hatchetWood", T_AXE, TM_WOOD),
    TOOL(272, "stone_sword", "swordStone", T_SWORD, TM_STONE),
    TOOL(273, "stone_shovel", "shovelStone", T_SPADE, TM_STONE),
    TOOL(274, "stone_pickaxe", "pickaxeStone", T_PICKAXE, TM_STONE),
    TOOL(275, "stone_axe", "hatchetStone", T_AXE, TM_STONE),
    TOOL(276, "diamond_sword", "swordDiamond", T_SWORD, TM_DIAMOND),
    TOOL(277, "diamond_shovel", "shovelDiamond", T_SPADE, TM_DIAMOND),
    TOOL(278, "diamond_pickaxe", "pickaxeDiamond", T_PICKAXE, TM_DIAMOND),
    TOOL(279, "diamond_axe", "hatchetDiamond", T_AXE, TM_DIAMOND),
    G(280, "stick", "stick"),
    G(281, "bowl", "bowl"),
    {282, "mushroom_stew", "mushroomStew", T_SOUP, 1, 0, 0, 0, 0, 6, 0.6f},
    TOOL(283, "golden_sword", "swordGold", T_SWORD, TM_GOLD),
    TOOL(284, "golden_shovel", "shovelGold", T_SPADE, TM_GOLD),
    TOOL(285, "golden_pickaxe", "pickaxeGold", T_PICKAXE, TM_GOLD),
    TOOL(286, "golden_axe", "hatchetGold", T_AXE, TM_GOLD),
    OA(287, "string", "string", T_SPECIAL, 64, 132, 0),
    G(288, "feather", "feather"),
    G(289, "gunpowder", "sulphur"),
    TOOL(290, "wooden_hoe", "hoeWood", T_HOE, TM_WOOD),
    TOOL(291, "stone_hoe", "hoeStone", T_HOE, TM_STONE),
    TOOL(292, "iron_hoe", "hoeIron", T_HOE, TM_IRON),
    TOOL(293, "diamond_hoe", "hoeDiamond", T_HOE, TM_DIAMOND),
    TOOL(294, "golden_hoe", "hoeGold", T_HOE, TM_GOLD),
    OA(295, "wheat_seeds", "seeds", T_SEEDS, 64, 59, 60),
    G(296, "wheat", "wheat"),
    FOOD(297, "bread", "bread", 5, 0.6f),
    ARM(298, "leather_helmet", "helmetCloth", AM_LEATHER, SLOT_HEAD),
    ARM(299, "leather_chestplate", "chestplateCloth", AM_LEATHER, SLOT_CHEST),
    ARM(300, "leather_leggings", "leggingsCloth", AM_LEATHER, SLOT_LEGS),
    ARM(301, "leather_boots", "bootsCloth", AM_LEATHER, SLOT_FEET),
    ARM(302, "chainmail_helmet", "helmetChain", AM_CHAIN, SLOT_HEAD),
    ARM(303, "chainmail_chestplate", "chestplateChain", AM_CHAIN, SLOT_CHEST),
    ARM(304, "chainmail_leggings", "leggingsChain", AM_CHAIN, SLOT_LEGS),
    ARM(305, "chainmail_boots", "bootsChain", AM_CHAIN, SLOT_FEET),
    ARM(306, "iron_helmet", "helmetIron", AM_IRON, SLOT_HEAD),
    ARM(307, "iron_chestplate", "chestplateIron", AM_IRON, SLOT_CHEST),
    ARM(308, "iron_leggings", "leggingsIron", AM_IRON, SLOT_LEGS),
    ARM(309, "iron_boots", "bootsIron", AM_IRON, SLOT_FEET),
    ARM(310, "diamond_helmet", "helmetDiamond", AM_DIAMOND, SLOT_HEAD),
    ARM(311, "diamond_chestplate", "chestplateDiamond", AM_DIAMOND, SLOT_CHEST),
    ARM(312, "diamond_leggings", "leggingsDiamond", AM_DIAMOND, SLOT_LEGS),
    ARM(313, "diamond_boots", "bootsDiamond", AM_DIAMOND, SLOT_FEET),
    ARM(314, "golden_helmet", "helmetGold", AM_GOLD, SLOT_HEAD),
    ARM(315, "golden_chestplate", "chestplateGold", AM_GOLD, SLOT_CHEST),
    ARM(316, "golden_leggings", "leggingsGold", AM_GOLD, SLOT_LEGS),
    ARM(317, "golden_boots", "bootsGold", AM_GOLD, SLOT_FEET),
    G(318, "flint", "flint"),
    FOOD(319, "porkchop", "porkchopRaw", 3, 0.3f),
    FOOD(320, "cooked_porkchop", "porkchopCooked", 8, 0.8f),
    O(321, "painting", "painting", T_STUB, 64, 0, 0),
    {322, "golden_apple", "appleGold", T_GOLDAPPLE, 64, 0, 1, 1, 0, 4, 1.2f},
    O(323, "sign", "sign", T_SIGN, 16, 0, 0),
    OA(324, "wooden_door", "doorOak", T_DOOR, 64, 64, 0),
    OA(325, "bucket", "bucket", T_BUCKET, 16, 0, 0),
    OA(326, "water_bucket", "bucketWater", T_BUCKET, 1, 8, 0),
    OA(327, "lava_bucket", "bucketLava", T_BUCKET, 1, 10, 0),
    O(328, "minecart", "minecart", T_STUB, 1, 0, 0),
    O(329, "saddle", "saddle", T_STUB, 1, 0, 0),
    OA(330, "iron_door", "doorIron", T_DOOR, 64, 71, 0),
    O(331, "redstone", "redstone", T_REDSTONE, 64, 0, 0),
    O(332, "snowball", "snowball", T_THROWABLE, 16, 0, 0),
    O(333, "boat", "boat.oak", T_STUB, 1, 0, 0),
    G(334, "leather", "leather"),
    O(335, "milk_bucket", "milk", T_MILK, 1, 0, 0),
    G(336, "brick", "brick"),
    G(337, "clay_ball", "clay"),
    OA(338, "reeds", "reeds", T_SPECIAL, 64, 83, 0),
    G(339, "paper", "paper"),
    O(340, "book", "book", T_STUB, 64, 0, 0),
    G(341, "slime_ball", "slimeball"),
    O(342, "chest_minecart", "minecartChest", T_STUB, 1, 0, 0),
    O(343, "furnace_minecart", "minecartFurnace", T_STUB, 1, 0, 0),
    O(344, "egg", "egg", T_THROWABLE, 16, 0, 0),
    O(345, "compass", "compass", T_STUB, 64, 0, 0),
    O(346, "fishing_rod", "fishingRod", T_STUB, 1, 64, 0),
    O(347, "clock", "clock", T_STUB, 64, 0, 0),
    G(348, "glowstone_dust", "yellowDust"),
    {349, "fish", "fish", T_FISH, 64, 0, 1, 0, 0, 0, 0.0f},
    {350, "cooked_fish", "fish", T_FISH, 64, 0, 1, 1, 0, 0, 0.0f},
    O(351, "dye", "dyePowder", T_DYE, 64, 0, 1),
    G(352, "bone", "bone"),
    G(353, "sugar", "sugar"),
    OA(354, "cake", "cake", T_SPECIAL, 1, 92, 0),
    O(355, "bed", "bed", T_BED, 1, 0, 1),
    OA(356, "repeater", "diode", T_SPECIAL, 64, 93, 0),
    FOOD(357, "cookie", "cookie", 2, 0.1f),
    O(358, "filled_map", "map", T_MAP, 64, 0, 1),
    O(359, "shears", "shears", T_SHEARS, 1, 238, 0),
    FOOD(360, "melon", "melon", 2, 0.3f),
    OA(361, "pumpkin_seeds", "seeds_pumpkin", T_SEEDS, 64, 104, 60),
    OA(362, "melon_seeds", "seeds_melon", T_SEEDS, 64, 105, 60),
    FOOD(363, "beef", "beefRaw", 3, 0.3f),
    FOOD(364, "cooked_beef", "beefCooked", 8, 0.8f),
    FOOD(365, "chicken", "chickenRaw", 2, 0.3f),
    FOOD(366, "cooked_chicken", "chickenCooked", 6, 0.6f),
    FOOD(367, "rotten_flesh", "rottenFlesh", 4, 0.1f),
    O(368, "ender_pearl", "enderPearl", T_THROWABLE, 16, 0, 0),
    G(369, "blaze_rod", "blazeRod"),
    G(370, "ghast_tear", "ghastTear"),
    G(371, "gold_nugget", "goldNugget"),
    OA(372, "nether_wart", "netherStalkSeeds", T_SEEDS, 64, 115, 88),
    O(373, "potion", "potion", T_POTION, 1, 0, 0),
    O(374, "glass_bottle", "glassBottle", T_BOTTLE, 64, 0, 0),
    FOOD(375, "spider_eye", "spiderEye", 2, 0.8f),
    G(376, "fermented_spider_eye", "fermentedSpiderEye"),
    G(377, "blaze_powder", "blazePowder"),
    G(378, "magma_cream", "magmaCream"),
    OA(379, "brewing_stand", "brewingStand", T_SPECIAL, 64, 117, 0),
    OA(380, "cauldron", "cauldron", T_SPECIAL, 64, 118, 0),
    O(381, "ender_eye", "eyeOfEnder", T_ENDEREYE, 64, 0, 0),
    G(382, "speckled_melon", "speckledMelon"),
    O(383, "spawn_egg", "monsterPlacer", T_STUB, 64, 0, 0),
    O(384, "experience_bottle", "expBottle", T_THROWABLE, 64, 0, 0),
    O(385, "fire_charge", "fireball", T_FIREBALL, 64, 0, 0),
    O(386, "writable_book", "writingBook", T_STUB, 1, 0, 0),
    O(387, "written_book", "writtenBook", T_STUB, 16, 0, 0),
    G(388, "emerald", "emerald"),
    O(389, "item_frame", "frame", T_STUB, 64, 0, 0),
    OA(390, "flower_pot", "flowerPot", T_SPECIAL, 64, 140, 0),
    {391, "carrot", "carrots", T_SEEDFOOD, 64, 0, 0, 141, 60, 3, 0.6f},
    {392, "potato", "potato", T_SEEDFOOD, 64, 0, 0, 142, 60, 1, 0.3f},
    FOOD(393, "baked_potato", "potatoBaked", 5, 0.6f),
    FOOD(394, "poisonous_potato", "potatoPoisonous", 2, 0.3f),
    O(395, "map", "emptyMap", T_STUB, 64, 0, 0),
    FOOD(396, "golden_carrot", "carrotGolden", 6, 1.2f),
    O(397, "skull", "skull", T_SKULL, 64, 0, 1),
    O(398, "carrot_on_a_stick", "carrotOnAStick", T_STUB, 1, 25, 0),
    G(399, "nether_star", "netherStar"),
    FOOD(400, "pumpkin_pie", "pumpkinPie", 8, 0.3f),
    O(401, "fireworks", "fireworks", T_STUB, 64, 0, 0),
    G(402, "firework_charge", "fireworksCharge"),
    G1(403, "enchanted_book", "enchantedBook"),
    OA(404, "comparator", "comparator", T_SPECIAL, 64, 149, 0),
    G(405, "netherbrick", "netherbrick"),
    G(406, "quartz", "netherquartz"),
    O(407, "tnt_minecart", "minecartTnt", T_STUB, 1, 0, 0),
    O(408, "hopper_minecart", "minecartHopper", T_STUB, 1, 0, 0),
    G(409, "prismarine_shard", "prismarineShard"),
    G(410, "prismarine_crystals", "prismarineCrystals"),
    FOOD(411, "rabbit", "rabbitRaw", 3, 0.3f),
    FOOD(412, "cooked_rabbit", "rabbitCooked", 5, 0.6f),
    {413, "rabbit_stew", "rabbitStew", T_SOUP, 1, 0, 0, 0, 0, 10, 0.6f},
    G(414, "rabbit_foot", "rabbitFoot"),
    G(415, "rabbit_hide", "rabbitHide"),
    O(416, "armor_stand", "armorStand", T_STUB, 16, 0, 0),
    G1(417, "iron_horse_armor", "horsearmormetal"),
    G1(418, "golden_horse_armor", "horsearmorgold"),
    G1(419, "diamond_horse_armor", "horsearmordiamond"),
    O(420, "lead", "leash", T_STUB, 64, 0, 0),
    O(421, "name_tag", "nameTag", T_STUB, 64, 0, 0),
    O(422, "command_block_minecart", "minecartCommandBlock", T_STUB, 1, 0, 0),
    FOOD(423, "mutton", "muttonRaw", 2, 0.3f),
    FOOD(424, "cooked_mutton", "muttonCooked", 6, 0.8f),
    O(425, "banner", "banner", T_BANNER, 16, 0, 1),
    O(426, "end_crystal", "end_crystal", T_STUB, 64, 0, 0),
    OA(427, "spruce_door", "doorSpruce", T_DOOR, 64, 193, 0),
    OA(428, "birch_door", "doorBirch", T_DOOR, 64, 194, 0),
    OA(429, "jungle_door", "doorJungle", T_DOOR, 64, 195, 0),
    OA(430, "acacia_door", "doorAcacia", T_DOOR, 64, 196, 0),
    OA(431, "dark_oak_door", "doorDarkOak", T_DOOR, 64, 197, 0),
    {432, "chorus_fruit", "chorusFruit", T_CHORUS, 64, 0, 0, 1, 0, 4, 0.3f},
    G(433, "chorus_fruit_popped", "chorusFruitPopped"),
    FOOD(434, "beetroot", "beetroot", 1, 0.6f),
    OA(435, "beetroot_seeds", "beetroot_seeds", T_SEEDS, 64, 207, 60),
    {436, "beetroot_soup", "beetroot_soup", T_SOUP, 1, 0, 0, 0, 0, 6, 0.6f},
    G(437, "dragon_breath", "dragon_breath"),
    O(438, "splash_potion", "splash_potion", T_THROWN_POTION, 1, 0, 0),
    O(439, "spectral_arrow", "spectral_arrow", T_ARROW, 64, 0, 0),
    O(440, "tipped_arrow", "tipped_arrow", T_ARROW, 64, 0, 0),
    O(441, "lingering_potion", "lingering_potion", T_THROWN_POTION, 1, 0, 0),
    O(442, "shield", "shield", T_SHIELD, 1, 336, 0),
    O(443, "elytra", "elytra", T_STUB, 1, 432, 0),
    O(444, "spruce_boat", "boat.spruce", T_STUB, 1, 0, 0),
    O(445, "birch_boat", "boat.birch", T_STUB, 1, 0, 0),
    O(446, "jungle_boat", "boat.jungle", T_STUB, 1, 0, 0),
    O(447, "acacia_boat", "boat.acacia", T_STUB, 1, 0, 0),
    O(448, "dark_oak_boat", "boat.dark_oak", T_STUB, 1, 0, 0),
    G1(449, "totem_of_undying", "totem"),
    G(450, "shulker_shell", "shulkerShell"),
    G(452, "iron_nugget", "ironNugget"),
    O(453, "knowledge_book", "knowledgeBook", T_STUB, 1, 0, 0),
    O(2256, "record_13", "record", T_RECORD, 1, 0, 0),
    O(2257, "record_cat", "record", T_RECORD, 1, 0, 0),
    O(2258, "record_blocks", "record", T_RECORD, 1, 0, 0),
    O(2259, "record_chirp", "record", T_RECORD, 1, 0, 0),
    O(2260, "record_far", "record", T_RECORD, 1, 0, 0),
    O(2261, "record_mall", "record", T_RECORD, 1, 0, 0),
    O(2262, "record_mellohi", "record", T_RECORD, 1, 0, 0),
    O(2263, "record_stal", "record", T_RECORD, 1, 0, 0),
    O(2264, "record_strad", "record", T_RECORD, 1, 0, 0),
    O(2265, "record_ward", "record", T_RECORD, 1, 0, 0),
    O(2266, "record_11", "record", T_RECORD, 1, 0, 0),
    O(2267, "record_wait", "record", T_RECORD, 1, 0, 0),
};

/* ------------------------------------------------------------------ class table */
static int   ic_on_item_use(const Item *it, Entity *p, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz);
static int   ic_right_click(const Item *it, World *w, Entity *p, int hand);
static float ic_destroy_speed(const Item *it, const ItemStack *st, BState s);
static int   ic_can_harvest(const Item *it, BState s);
static int   ic_stack_limit(const Item *it, const ItemStack *st) { return it->max_stack; }
static int   ic_has_subtypes(const Item *it) { return it->has_subtypes; }
static int   ic_metadata(const Item *it, int d) {
    switch (XI(it)->type) {
    case T_MULTI: case T_CLOTH: case T_COLORED: case T_SLAB: case T_SNOW: case T_LILYPAD: case T_SKULL: return d;
    case T_LEAVES: return d | 4;
    case T_PISTON: return 7;
    case T_ANVIL: return d << 2;
    default: return 0;
    }
}

static const ItemClass ITEM_CLASS = {
    ic_on_item_use, ic_right_click, ic_destroy_speed, ic_can_harvest, ic_stack_limit, ic_has_subtypes, ic_metadata,
};

/* ------------------------------------------------------------------ registration */
static char *fmt_str(const char *a, const char *b) {
    size_t n = strlen(a) + strlen(b) + 1;
    char *s = xmalloc(n);
    snprintf(s, n, "%s%s", a, b);
    return s;
}

static ItemX *reg(int id, const char *name, char *full_key, int type) {
    if (id < 0 || id >= MAX_ITEM_ID || g_items[id]) fatal("bad item registration %d %s", id, name);
    ItemX *x = xcalloc(1, sizeof *x);
    x->base.id = id;
    x->base.name = name;
    x->base.translation_key = full_key;
    x->base.cls = &ITEM_CLASS;
    x->base.max_stack = 64;
    x->type = type;
    g_items[id] = x;
    strmap_put(&g_item_names, name, x);
    if (IS_ITEMBLOCK(type)) x->base.kind = ITEM_BLOCK;
    else if (type == T_ITEM) x->base.kind = ITEM_GENERIC;
    else if (type >= T_PICKAXE && type <= T_SHEARS) x->base.kind = ITEM_TOOL;
    else if (IS_FOOD(type)) x->base.kind = ITEM_FOOD;
    else if (type == T_ARMOR) x->base.kind = ITEM_ARMOR;
    else x->base.kind = ITEM_OTHER;
    return x;
}

static void reg_block_item(int id, const char *name, const char *key, int type, int arg) {
    ItemX *x = reg(id, name, fmt_str("tile.", key), type);
    x->arg = arg;
    x->base.block = BLOCKS[id];
    if (type == T_MULTI || type == T_CLOTH || type == T_LEAVES || type == T_SLAB || type == T_ANVIL || (type == T_COLORED && arg))
        x->base.has_subtypes = 1;
    if (type == T_SHULKER) x->base.max_stack = 1;
    if (type != T_AIR) g_block_item[id] = id;
}

static char *cap_key(const char *prefix, const char *color) {
    char buf[64];
    snprintf(buf, sizeof buf, "%s%s", prefix, color);
    size_t pl = strlen(prefix);
    if (buf[pl] >= 'a' && buf[pl] <= 'z') buf[pl] = (char)(buf[pl] - 'a' + 'A');
    return xstrdup(buf);
}

extern void (*g_tile_prepare_save_hook)(Nbt *list);    /* region.c */
extern void (*g_world_dir_hook)(const char *save_dir);  /* world.c */
void tile_prepare_save(Nbt *list);                      /* tileentity.c */
void loot_set_world_dir(const char *save_dir);          /* loot.c */

void item_init(void) {
    if (g_inited) return;
    g_inited = 1;
    /* the world / chunk code reaches the tile entity and loot code through hooks, so programs that link world.c and
     * region.c without them (render and particle tests) still link: every program with items installs them here */
    g_tile_prepare_save_hook = tile_prepare_save;
    g_world_dir_hook = loot_set_world_dir;
    for (int i = 0; i < 4096; i++) g_block_item[i] = -1;
    for (int i = 0; i < COUNT(BLOCK_ITEMS); i++) {
        const BlockItemDef *d = &BLOCK_ITEMS[i];
        reg_block_item(d->id, d->name, d->key, d->type, d->arg);
    }
    for (int c = 0; c < 16; c++) {
        char *key = cap_key("shulkerBox", COLOR_KEY[c]);
        reg_block_item(219 + c, fmt_str(COLOR_NAME[c], "_shulker_box"), key, T_SHULKER, 0);
        free(key);
        key = cap_key("glazedTerracotta", COLOR_KEY[c]);
        reg_block_item(235 + c, fmt_str(COLOR_NAME[c], "_glazed_terracotta"), key, T_BLOCK, 0);
        free(key);
    }
    for (int i = 0; i < COUNT(ITEMS); i++) {
        const ItemDef *d = &ITEMS[i];
        ItemX *x = d->type == T_BANNER ? reg(d->id, d->name, fmt_str("tile.", d->key), d->type)
                                       : reg(d->id, d->name, fmt_str("item.", d->key), d->type);
        Item *it = &x->base;
        it->max_stack = d->stack;
        it->max_damage = d->dmg > 0 ? d->dmg : 0;
        it->has_subtypes = d->sub;
        x->arg = d->a;
        x->arg2 = d->b;
        it->food_amount = d->h;
        it->saturation = d->f;
        switch (d->type) {
        case T_PICKAXE: case T_AXE: case T_SPADE: case T_SWORD: case T_HOE: {
            const ToolMat *m = &TOOL_MATS[d->a];
            it->max_damage = m->uses;
            it->tool_level = m->level;
            it->efficiency = m->efficiency;
            x->enchantability = m->enchantability;
            if (d->type == T_PICKAXE) { it->attack_damage = 1.0f + m->damage; x->attack_speed = -2.8f; }
            else if (d->type == T_SPADE) { it->attack_damage = 1.5f + m->damage; x->attack_speed = -3.0f; }
            else if (d->type == T_AXE) { it->attack_damage = AXE_DAMAGE[d->a]; x->attack_speed = AXE_SPEED[d->a]; }
            else if (d->type == T_SWORD) { it->attack_damage = 3.0f + m->damage; x->attack_speed = -2.4f; }
            else { it->attack_damage = 0.0f; x->attack_speed = m->damage + 1.0f - 4.0f; x->enchantability = 0; }
            break;
        }
        case T_ARMOR: {
            const ArmorMat *m = &ARMOR_MATS[d->a];
            it->armor_slot = d->b;
            it->armor_amount = m->reduction[d->b];
            it->max_damage = ARMOR_MAX_DAMAGE[d->b] * m->factor;
            x->enchantability = m->enchantability;
            x->toughness = m->toughness;
            break;
        }
        case T_GOLDAPPLE: case T_CHORUS: x->always_edible = 1; break;
        case T_BANNER: it->block = BLOCKS[176]; break;
        case T_BOW: x->enchantability = 1; break;
        default: break;
        }
        if (d->id == 340 || d->id == 346) x->enchantability = 1;   /* ItemBook / ItemFishingRod.getItemEnchantability */
    }
    if (g_mods_items_hook) g_mods_items_hook();
    log_info("registered %d items", (int)g_item_names.count);
}

/* ---- mod items (mods.c) ----
 * The item registry is two static tables and a private ItemX, so a mod cannot be given a pointer into it; this is
 * the one door, and it is the narrowest door that does the job. block_id >= 0 makes an ItemBlock (T_BLOCK, which
 * places its block exactly as a vanilla one does); otherwise the item is T_MOD, whose use behaviour is the Lua
 * callback. Ids are taken from MOD_ITEM_ID_FIRST upwards, never from vanilla's range. Returns the id, or -1. */
const ItemModHooks *g_item_mod_hooks;

void item_set_mod(int id, int handle, int max_damage, int has_subtypes) {
    if (id < 0 || id >= MAX_ITEM_ID || !g_items[id]) return;
    g_items[id]->base.mod_handle = handle;
    if (max_damage > 0) g_items[id]->base.max_damage = max_damage;
    if (has_subtypes) g_items[id]->base.has_subtypes = 1;
}

void item_set_mod_kind(int id, const ItemModKind *k) {
    static const int TYPE[] = {T_MOD, T_PICKAXE, T_AXE, T_SPADE, T_SWORD, T_HOE, T_SHEARS, T_ARMOR, T_FOOD};
    if (id < 0 || id >= MAX_ITEM_ID || !g_items[id] || !k || k->kind < ITEMK_PLAIN || k->kind > ITEMK_FOOD) return;
    ItemX *x = g_items[id];
    Item *it = &x->base;
    int t = TYPE[k->kind];
    if (k->kind == ITEMK_PLAIN) t = x->type;               /* durability, repair and the like on a plain item */
    x->type = t;
    it->kind = t >= T_PICKAXE && t <= T_SHEARS ? ITEM_TOOL : t == T_FOOD ? ITEM_FOOD : t == T_ARMOR ? ITEM_ARMOR
             : t == T_ITEM ? ITEM_GENERIC : ITEM_OTHER;
    if (k->max_damage > 0) it->max_damage = k->max_damage;
    if (t >= T_PICKAXE && t <= T_HOE) {
        it->max_stack = 1;
        it->tool_level = k->harvest_level;
        it->efficiency = k->efficiency;
        it->attack_damage = k->attack_damage;
        x->attack_speed = k->attack_speed;
    } else if (t == T_SHEARS) {
        it->max_stack = 1;
    } else if (t == T_ARMOR) {
        it->max_stack = 1;
        it->armor_slot = k->armor_slot;
        it->armor_amount = k->armor_points;
        x->toughness = k->toughness;
        x->arg = k->equip_sound >= 0 && k->equip_sound < 5 ? k->equip_sound : 2;
        x->arg2 = k->armor_slot;
        free(x->armor_tex);
        x->armor_tex = k->armor_texture && k->armor_texture[0] ? xstrdup(k->armor_texture) : NULL;
    } else if (t == T_FOOD) {
        it->food_amount = k->hunger;
        it->saturation = k->saturation;
        x->always_edible = k->always_edible;
        x->eat_ticks = k->eat_ticks;
    }
    x->enchantability = k->enchantability;
    x->repair_item = k->repair_item >= 0 ? k->repair_item + 1 : 0;
    x->lua_use = k->lua_use && t != T_MOD;
}

const char *item_armor_texture(const Item *it) { return it ? XI(it)->armor_tex : NULL; }

int item_class_kind(const Item *it) {
    if (!it) return ITEMK_PLAIN;
    switch (XI(it)->type) {
    case T_PICKAXE: return ITEMK_PICKAXE;
    case T_AXE: return ITEMK_AXE;
    case T_SPADE: return ITEMK_SHOVEL;
    case T_SWORD: return ITEMK_SWORD;
    case T_HOE: return ITEMK_HOE;
    case T_SHEARS: return ITEMK_SHEARS;
    case T_ARMOR: return ITEMK_ARMOR;
    case T_BOW: return ITEMK_BOW;
    default: return IS_FOOD(XI(it)->type) ? ITEMK_FOOD : ITEMK_PLAIN;
    }
}

int item_eat_ticks(const Item *it) { return it && XI(it)->eat_ticks > 0 ? XI(it)->eat_ticks : 32; }

/* the hooks, when this stack's item is a front end's */
static const ItemModHooks *mod_hooks(const ItemStack *s) {
    const Item *it;
    if (!g_item_mod_hooks || stack_empty(s) || !(it = item_by_id(s->id)) || it->mod_handle <= 0) return NULL;
    return g_item_mod_hooks;
}

int item_entity_lifespan(const ItemStack *s, World *w) {
    const ItemModHooks *h = mod_hooks(s);
    int l = 6000;
    if (h && h->entity_lifespan && h->entity_lifespan(s, w, &l)) return l;
    if (mods_item_entity_lifespan(s, w, &l)) return l;   /* r4: a Lua item's sc.items.register entity_lifespan */
    return 6000;
}

static uint64_t nbt_hash(const Nbt *t, uint64_t h) {
    if (!t) return h * 1099511628211ull;
    h = (h ^ (uint64_t)t->type) * 1099511628211ull;
    for (const char *c = t->name; c && *c; c++) h = (h ^ (uint8_t)*c) * 1099511628211ull;
    switch (t->type) {
    case TAG_STRING: for (const char *c = t->str; c && *c; c++) h = (h ^ (uint8_t)*c) * 1099511628211ull; break;
    case TAG_BYTE_ARRAY: for (int i = 0; t->bytes && i < t->count; i++) h = (h ^ t->bytes[i]) * 1099511628211ull; break;
    case TAG_INT_ARRAY: for (int i = 0; t->ints && i < t->count; i++) h = (h ^ (uint32_t)t->ints[i]) * 1099511628211ull; break;
    case TAG_LONG_ARRAY: for (int i = 0; t->longs && i < t->count; i++) h = (h ^ (uint64_t)t->longs[i]) * 1099511628211ull; break;
    case TAG_LIST: case TAG_COMPOUND:
        for (int i = 0; t->children && i < t->count; i++) h = nbt_hash(t->children[i], h);
        break;
    default: h = (h ^ (uint64_t)t->v.i) * 1099511628211ull; break;
    }
    return h;
}

uint64_t nbt_content_hash(const Nbt *t) { return nbt_hash(t, 14695981039346656037ull); }

/* A mod item's equipment slot is asked whenever a piece is drawn or a slot is checked, so the answer is kept as the
 * attribute modifiers' is (below): per thread, by the stack's item, damage and tag */
#define MOD_SLOT_CACHE 16
typedef struct { int id, damage, slot, flags; uint64_t tag; } ModSlotEntry;
static __thread ModSlotEntry t_mod_slot[MOD_SLOT_CACHE];
static __thread int t_mod_slot_next;

int stack_mod_equip_slot(const ItemStack *s, int *flags) {
    const ItemModHooks *h = mod_hooks(s);
    int slot = -1, f = 0;
    if (flags) *flags = 0;
    if (!h || !h->equip_slot) return -1;
    uint64_t tag = s->tag ? nbt_content_hash(s->tag) : 0;
    for (int i = 0; i < MOD_SLOT_CACHE; i++) {
        const ModSlotEntry *c = &t_mod_slot[i];
        if (c->id == s->id && c->damage == s->damage && c->tag == tag) {
            if (flags) *flags = c->flags;
            return c->slot;
        }
    }
    if (!h->equip_slot(s, &slot, &f) || slot < EQ_MAINHAND || slot > EQ_HEAD) { slot = -1; f = 0; }
    ModSlotEntry *c = &t_mod_slot[t_mod_slot_next];
    t_mod_slot_next = (t_mod_slot_next + 1) % MOD_SLOT_CACHE;
    c->id = s->id; c->damage = s->damage; c->tag = tag; c->slot = slot; c->flags = f;
    if (flags) *flags = f;
    return slot;
}

int item_mod_repairable(const ItemStack *tool, const ItemStack *material) {
    const ItemModHooks *h = mod_hooks(tool);
    const Item *it;
    int ok = 0;
    if (h && h->repairable && h->repairable(tool, material, &ok)) return ok != 0;
    if (stack_empty(tool) || !(it = item_by_id(tool->id)) || !XI(it)->repair_item) return -1;
    /* ItemTool.getIsRepairable: the material's repair stack, by item (OreDictionary.itemMatches with no wildcard) */
    return !stack_empty(material) && material->id == XI(it)->repair_item - 1;
}

int stack_mod_valid_armor(const ItemStack *s, int slot, Entity *e) {
    const ItemModHooks *h = mod_hooks(s);
    int ok = 0;
    if (!h || !h->valid_armor || !h->valid_armor(s, slot, e, &ok)) return -1;
    return ok != 0;
}

/* A mod item's attribute modifiers (Item.getAttributeModifiers(slot, stack)) are asked for every time vanilla reads
 * an attribute - an entity's speed, its attack damage, its armour - so the answer is kept per thread (the client's
 * and the server's threads read attributes, and need no lock between them this way), keyed by what the answer is a
 * function of under Forge: the stack's item, damage and tag, and the slot. A tag is told apart by a hash of its
 * whole contents, so a tool whose modifiers follow its NBT (Tinkers' Construct's) is asked again when that changes. */
#define MOD_ATTR_CACHE 32
#define MOD_ATTR_MAX 8
typedef struct { int id, damage, slot, n; uint64_t tag; ItemAttrMod mods[MOD_ATTR_MAX]; } ModAttrEntry;
static __thread ModAttrEntry t_mod_attr[MOD_ATTR_CACHE];
static __thread int t_mod_attr_next;

static int mod_attribute_modifiers(const ItemModHooks *h, const ItemStack *s, int slot, ItemAttrMod *out, int max) {
    uint64_t tag = s->tag ? nbt_content_hash(s->tag) : 0;
    ModAttrEntry *e = NULL;
    for (int i = 0; i < MOD_ATTR_CACHE; i++) {
        ModAttrEntry *c = &t_mod_attr[i];
        if (c->id == s->id && c->n >= 0 && c->damage == s->damage && c->slot == slot && c->tag == tag && c->id) { e = c; break; }
    }
    if (!e) {
        ItemAttrMod tmp[MOD_ATTR_MAX];
        int n = h->attributes(s, slot, tmp, MOD_ATTR_MAX);
        if (n < 0) return -1;
        e = &t_mod_attr[t_mod_attr_next];
        t_mod_attr_next = (t_mod_attr_next + 1) % MOD_ATTR_CACHE;
        e->id = s->id; e->damage = s->damage; e->slot = slot; e->tag = tag;
        e->n = n > MOD_ATTR_MAX ? MOD_ATTR_MAX : n;
        memcpy(e->mods, tmp, sizeof(ItemAttrMod) * (size_t)e->n);
    }
    int n = e->n < max ? e->n : max;
    memcpy(out, e->mods, sizeof(ItemAttrMod) * (size_t)n);
    return n;
}

int item_register_mod(const char *full_name, const char *translation_key, int block_id, int max_stack, int has_use) {
    static int next = MOD_ITEM_ID_FIRST;
    ItemX *x;
    char *key;
    int id;
    while (next < MAX_ITEM_ID && g_items[next]) next++;
    if (next >= MAX_ITEM_ID) { log_warn("items: no free id left for %s (ids run to %d, as Forge's)", full_name, MAX_ITEM_ID - 1); return -1; }
    id = next++;
    key = fmt_str(block_id >= 0 ? "tile." : "item.", translation_key);
    x = reg(id, xstrdup(full_name), key, block_id >= 0 ? T_BLOCK : (has_use ? T_MOD : T_ITEM));
    x->base.max_stack = max_stack;
    if (block_id >= 0) {
        x->base.block = BLOCKS[block_id];
        BLOCKS[block_id]->item_id = id;
        g_block_item[block_id] = id;
    }
    return id;
}

const Item *item_by_id(int id) {
    if (id < 0 || id >= MAX_ITEM_ID || !g_items[id]) return NULL;
    return &g_items[id]->base;
}

/* [fgmisc] ForgeRegistry's aliases of the items (item_alias_add): a mod's name -> the name it answers to now */
#define ITEM_ALIASES_MAX 128
static char g_item_alias_from[ITEM_ALIASES_MAX][128], g_item_alias_to[ITEM_ALIASES_MAX][128];
static int g_item_alias_count;

void item_alias_add(const char *from, const char *to) {
    if (!from || !to || !strcmp(from, to)) return;
    for (int i = 0; i < g_item_alias_count; i++)
        if (!strcmp(g_item_alias_from[i], from)) { snprintf(g_item_alias_to[i], sizeof g_item_alias_to[i], "%s", to); return; }
    if (g_item_alias_count >= ITEM_ALIASES_MAX) return;
    snprintf(g_item_alias_from[g_item_alias_count], sizeof g_item_alias_from[0], "%s", from);
    snprintf(g_item_alias_to[g_item_alias_count++], sizeof g_item_alias_to[0], "%s", to);
}

const Item *item_by_name(const char *name) {
    char buf[128];
    size_t n = 0;
    if (!name) return NULL;
    const char *colon = strchr(name, ':');
    if (colon) {
        if ((size_t)(colon - name) != 9 || strncmp(name, "minecraft", 9)) {
            /* ResourceLocation lowercases the namespace */
            char ns[64];
            size_t l = (size_t)(colon - name);
            if (l >= sizeof ns) return NULL;
            for (size_t i = 0; i < l; i++) ns[i] = (char)((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);
            ns[l] = 0;
            if (strcmp(ns, "minecraft")) {
                /* a mod's namespace: mod items are registered under the whole "mod:name", so that is what is
                 * looked up. With no mods loaded there is no such key and this is the NULL it was before. */
                ItemX *mx = strmap_get(&g_item_names, name);
                for (int i = 0; !mx && i < g_item_alias_count; i++)   /* [fgmisc] a remapped name */
                    if (!strcmp(g_item_alias_from[i], name)) mx = strmap_get(&g_item_names, g_item_alias_to[i]);
                return mx ? &mx->base : NULL;
            }
        }
        name = colon + 1;
    }
    for (; name[n] && n < sizeof buf - 1; n++) buf[n] = (char)((name[n] >= 'A' && name[n] <= 'Z') ? name[n] + 32 : name[n]);
    buf[n] = 0;
    ItemX *x = strmap_get(&g_item_names, buf);
    if (x) return &x->base;
    if (!colon && n > 0) { /* Item.getByNameOrId numeric fallback */
        char *end;
        long v = strtol(buf, &end, 10);
        if (*end == 0) return item_by_id((int)v);
    }
    return NULL;
}

const Item *item_from_block(const Block *b) {
    if (!b || b->id < 0 || b->id >= 4096 || g_block_item[b->id] < 0) return item_by_id(0);  /* Items.AIR */
    return item_by_id(g_block_item[b->id]);
}

const Block *block_from_item(const Item *it) {
    if (!it || !IS_ITEMBLOCK(XI(it)->type)) return NULL;
    return it->block;
}

int   item_is_block_item(const Item *it) { return it && IS_ITEMBLOCK(XI(it)->type); }
int   item_enchantability(const Item *it) { return it ? XI(it)->enchantability : 0; }
float item_attack_speed(const Item *it) { return it ? XI(it)->attack_speed : 0.0f; }
float item_armor_toughness(const Item *it) { return it ? XI(it)->toughness : 0.0f; }

int uuid_from_string(const char *s, int64_t *most, int64_t *least);   /* entity.c: UUID.fromString */

/* EntityEquipmentSlot.getName by EQ_* index */
const char *equipment_slot_name(int slot) {
    static const char *const N[6] = {"mainhand", "offhand", "feet", "legs", "chest", "head"};
    return slot >= 0 && slot < 6 ? N[slot] : "";
}

static void attr_mod_put(ItemAttrMod *out, int *n, int max, const char *attr, const char *uuid, double amount, int op) {
    if (*n >= max) return;
    ItemAttrMod *m = &out[(*n)++];
    snprintf(m->attr, sizeof m->attr, "%s", attr);
    uuid_from_string(uuid, &m->most, &m->least);
    m->amount = amount;
    m->op = op;
    m->is_default = 1;
}

/* the bucket of a java.util.HashMap / HashSet entry: (h ^ h >>> 16) & (table - 1) */
static int java_bucket(int32_t h, int table) { uint32_t u = (uint32_t)h; return (int)((u ^ (u >> 16)) & (uint32_t)(table - 1)); }

/* the table a HashMap that started at 'initial' slots (threshold 3/4) has after n insertions */
static int java_table_size(int initial, int n) {
    int t = initial;
    while (n > t / 4 * 3) t *= 2;
    return t;
}

/* Puts mods[0..n) in the iteration order of a HashMultimap filled in that order: keys (attribute names) in a HashMap
 * of 16 slots, each key's modifiers in a HashSet of Sets.newHashSetWithExpectedSize(2) (4 slots) hashed by
 * UUID.hashCode, a modifier whose UUID the key already holds being dropped (AttributeModifier.equals). Entries of one
 * bucket keep their insertion order. Returns the new count. */
static int multimap_order(ItemAttrMod *mods, int n) {
    int keep = 0;
    for (int i = 0; i < n; i++) {   /* HashSet.add: a duplicate UUID under the same name is not added */
        int dup = 0;
        for (int j = 0; j < keep && !dup; j++)
            dup = !strcmp(mods[j].attr, mods[i].attr) && mods[j].most == mods[i].most && mods[j].least == mods[i].least;
        if (!dup) mods[keep++] = mods[i];
    }
    n = keep;
    int nkeys = 0;
    for (int i = 0; i < n; i++) {
        int first = 1;
        for (int j = 0; j < i && first; j++) first = strcmp(mods[j].attr, mods[i].attr) != 0;
        nkeys += first;
    }
    int ktable = java_table_size(16, nkeys);
    /* sort key: key bucket, key first insertion, value bucket in that key's set, insertion */
    int64_t rank[64];
    if (n > 64) n = 64;
    for (int i = 0; i < n; i++) {
        int kfirst = i, nvals = 0;
        for (int j = 0; j < n; j++)
            if (!strcmp(mods[j].attr, mods[i].attr)) { if (j < kfirst) kfirst = j; nvals++; }
        int vtable = java_table_size(4, nvals);
        int64_t hilo = mods[i].most ^ mods[i].least;
        int32_t uh = (int32_t)(uint32_t)((uint64_t)hilo >> 32) ^ (int32_t)(uint32_t)(uint64_t)hilo;
        rank[i] = ((int64_t)java_bucket(java_string_hash(mods[i].attr), ktable) << 40) | ((int64_t)kfirst << 28) |
                  ((int64_t)java_bucket(uh, vtable) << 12) | i;
    }
    for (int i = 1; i < n; i++) {   /* insertion sort: n is a handful */
        ItemAttrMod m = mods[i];
        int64_t r = rank[i];
        int j = i - 1;
        while (j >= 0 && rank[j] > r) { mods[j + 1] = mods[j]; rank[j + 1] = rank[j]; j--; }
        mods[j + 1] = m;
        rank[j + 1] = r;
    }
    return n;
}

static int stack_attribute_modifiers_raw(const ItemStack *s, int slot, ItemAttrMod *out, int max);

/* ItemStack.getAttributeModifiers(slot), in the order its HashMultimap iterates (the tooltip lists them that way and
 * AbstractAttributeMap.applyAttributeModifiers applies them that way) */
int stack_attribute_modifiers(const ItemStack *s, int slot, ItemAttrMod *out, int max) {
    return multimap_order(out, stack_attribute_modifiers_raw(s, slot, out, max));
}

/* ItemStack.getAttributeModifiers(slot): the stack's "AttributeModifiers" list when present (entries with a Slot
 * other than this one, an empty Name, an Operation outside 0..2 or a zero UUID half are skipped), else
 * Item.getItemAttributeModifiers (ItemSword / ItemTool / ItemHoe in the main hand, ItemArmor in its own slot). */
static int stack_attribute_modifiers_raw(const ItemStack *s, int slot, ItemAttrMod *out, int max) {
    int n = 0;
    if (stack_empty(s)) return 0;
    const Nbt *list = s->tag ? nbt_get(s->tag, "AttributeModifiers") : NULL;
    if (list && list->type == TAG_LIST) {
        for (int i = 0; i < list->count && n < max; i++) {
            const Nbt *c = list->children[i];
            if (c->type != TAG_COMPOUND) continue;
            const Nbt *nm = nbt_get(c, "Name");
            int op = (int)nbt_int(c, "Operation", 0);
            if (!nm || nm->type != TAG_STRING || !nm->str || !nm->str[0] || op < 0 || op > 2) continue;   /* readAttributeModifierFromNBT -> null */
            const Nbt *sl = nbt_get(c, "Slot");
            if (sl && sl->type == TAG_STRING && strcmp(sl->str ? sl->str : "", equipment_slot_name(slot))) continue;
            int64_t most = nbt_int(c, "UUIDMost", 0), least = nbt_int(c, "UUIDLeast", 0);
            if (most == 0 || least == 0) continue;
            ItemAttrMod *m = &out[n++];
            snprintf(m->attr, sizeof m->attr, "%s", nbt_string(c, "AttributeName", ""));
            m->most = most;
            m->least = least;
            m->amount = nbt_double(c, "Amount", 0.0);
            m->op = op;
            m->is_default = 0;
        }
        return n;
    }
    const Item *it = item_by_id(s->id);
    if (!it) return 0;
    if (it->mod_handle > 0) {
        /* Forge's ItemStack.getAttributeModifiers: the NBT list above, else Item.getAttributeModifiers(slot, stack) -
         * a mod's sword its damage and speed, a mod's armour its armour and toughness, anything else it gives */
        const ItemModHooks *h = mod_hooks(s);
        if (h && h->attributes) {
            int k = mod_attribute_modifiers(h, s, slot, out, max);
            if (k >= 0) return k;
        }
    }
    int t = XI(it)->type;
    if (slot == 0 && t >= T_PICKAXE && t <= T_HOE) {
        attr_mod_put(out, &n, max, "generic.attackDamage", "CB3F55D3-645C-4F38-A497-9C13A33DB5CF", (double)it->attack_damage, 0);
        attr_mod_put(out, &n, max, "generic.attackSpeed", "FA233E1C-4180-4865-B01B-BCCE9785ACA3", (double)XI(it)->attack_speed, 0);
    } else if (t == T_ARMOR && slot == it->armor_slot + 2) {
        static const char *const ARMOR_UUID[4] = {"845DB27C-C624-495F-8C9F-6020A9A58B6B", "D8499B04-0E66-4726-AB29-64469D734E0D",
                                                  "9F3D476D-C118-4544-8365-64846904B48E", "2AD3F246-FEE1-4E67-B886-69FD380BB150"};
        attr_mod_put(out, &n, max, "generic.armor", ARMOR_UUID[it->armor_slot], (double)it->armor_amount, 0);
        attr_mod_put(out, &n, max, "generic.armorToughness", ARMOR_UUID[it->armor_slot], (double)XI(it)->toughness, 0);
    }
    return n;
}

static const Item *stack_item(const ItemStack *s) {
    if (stack_empty(s)) return item_by_id(0);
    return item_by_id(s->id);
}

/* ------------------------------------------------------------------ NBT helpers */
Nbt *nbt_clone(const Nbt *t) {
    if (!t) return NULL;
    Nbt *c = xcalloc(1, sizeof *c);
    c->type = t->type;
    c->name = t->name ? xstrdup(t->name) : NULL;
    c->v = t->v;
    c->str = t->str ? xstrdup(t->str) : NULL;
    c->count = t->count;
    c->list_type = t->list_type;
    if (t->bytes) { c->bytes = xmalloc((size_t)t->count + 1); memcpy(c->bytes, t->bytes, (size_t)t->count); }
    if (t->ints) { c->ints = xmalloc(sizeof(int32_t) * ((size_t)t->count + 1)); memcpy(c->ints, t->ints, sizeof(int32_t) * (size_t)t->count); }
    if (t->longs) { c->longs = xmalloc(sizeof(int64_t) * ((size_t)t->count + 1)); memcpy(c->longs, t->longs, sizeof(int64_t) * (size_t)t->count); }
    if (t->children && t->count > 0) {
        c->children = xmalloc(sizeof(Nbt *) * (size_t)t->count);
        for (int i = 0; i < t->count; i++) c->children[i] = nbt_clone(t->children[i]);
    }
    return c;
}

int nbt_equal(const Nbt *a, const Nbt *b) {
    if (a == b) return 1;
    if (!a || !b || a->type != b->type) return 0;
    switch (a->type) {
    case TAG_END: return 1;
    case TAG_BYTE: case TAG_SHORT: case TAG_INT: case TAG_LONG: return a->v.i == b->v.i;
    case TAG_FLOAT: case TAG_DOUBLE: return a->v.d == b->v.d;
    case TAG_STRING: return !strcmp(a->str ? a->str : "", b->str ? b->str : "");
    case TAG_BYTE_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->bytes, b->bytes, (size_t)a->count));
    case TAG_INT_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->ints, b->ints, sizeof(int32_t) * (size_t)a->count));
    case TAG_LONG_ARRAY: return a->count == b->count && (!a->count || !memcmp(a->longs, b->longs, sizeof(int64_t) * (size_t)a->count));
    case TAG_LIST:
        if (a->count != b->count || (a->count && a->list_type != b->list_type)) return 0;
        for (int i = 0; i < a->count; i++) if (!nbt_equal(a->children[i], b->children[i])) return 0;
        return 1;
    case TAG_COMPOUND:
        if (a->count != b->count) return 0;
        for (int i = 0; i < a->count; i++) {
            const Nbt *ca = a->children[i];
            if (!ca->name || !nbt_equal(ca, nbt_get(b, ca->name))) return 0;
        }
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ stacks */
ItemStack stack_make(int id, int count, int damage) {
    ItemStack s;
    s.id = id;
    s.count = count;
    s.damage = damage < 0 ? 0 : damage;
    s.tag = NULL;
    s.animations_to_go = 0;
    static unsigned next_uid;   /* stacks are made on the client and the server threads */
    s.uid = (unsigned)__sync_add_and_fetch(&next_uid, 1);
    return s;
}

ItemStack stack_copy(const ItemStack *s) {
    ItemStack c = stack_make(s->id, s->count, s->damage);
    c.tag = nbt_clone(s->tag);
    c.animations_to_go = s->animations_to_go;   /* ItemStack.copy keeps animationsToGo */
    return c;
}

void stack_free(ItemStack *s) {
    if (!s) return;
    nbt_free(s->tag);
    s->tag = NULL;
    s->id = 0;
    s->count = 0;
    s->damage = 0;
}

int stack_max_size(const ItemStack *s) {
    const Item *it = stack_item(s);
    const ItemModHooks *h = mod_hooks(s);
    int n;
    if (h && h->stack_limit && h->stack_limit(s, &n)) return n;
    return it ? it->cls->item_stack_limit(it, s) : 64;
}

int stack_is_damageable(const ItemStack *s) {  /* ItemStack.isItemStackDamageable */
    const Item *it;
    if (stack_empty(s) || !(it = item_by_id(s->id)) || it->max_damage <= 0) return 0;
    return !(s->tag && nbt_int(s->tag, "Unbreakable", 0) != 0);
}

int stack_is_stackable(const ItemStack *s) {
    return stack_max_size(s) > 1 && !(stack_is_damageable(s) && s->damage > 0);
}

int stack_tags_equal(const ItemStack *a, const ItemStack *b) {  /* ItemStack.areItemStackTagsEqual */
    if (stack_empty(a) && stack_empty(b)) return 1;
    if (stack_empty(a) || stack_empty(b)) return 0;
    if (!a->tag && b->tag) return 0;
    return !a->tag || nbt_equal(a->tag, b->tag);
}

int stack_can_merge(const ItemStack *a, const ItemStack *b) {
    if (stack_empty(a) || stack_empty(b) || a->id != b->id) return 0;
    const Item *it = item_by_id(a->id);
    if (!it) return 0;
    if (it->cls->has_subtypes(it) && a->damage != b->damage) return 0;
    return stack_tags_equal(a, b) && stack_is_stackable(a);
}

extern struct Nbt *(*g_stack_share_tag_hook)(const ItemStack *s);   /* net_protocol.c: the mod layer's stack capabilities */
Nbt *stack_to_nbt(const ItemStack *s, const char *name) {
    Nbt *c = nbt_new(TAG_COMPOUND, name);
    const Item *it = item_by_id(s->id);
    char buf[160];
    /* ItemStack.writeToNBT: Item.REGISTRY.getNameForObject(item).toString(), a ResourceLocation, so
     * "<namespace>:<path>". Vanilla's registry names are kept here without their namespace and a mod item's
     * carries its own, so only the bare ones get "minecraft:" - prefixing unconditionally wrote
     * "minecraft:examplemod:copper_ingot", which no vanilla or Forge client can resolve. */
    const char *reg = it ? it->name : "air";
    snprintf(buf, sizeof buf, strchr(reg, ':') ? "%s" : "minecraft:%s", reg);
    nbt_set_string(c, "id", buf);
    nbt_set_int(c, TAG_BYTE, "Count", (int8_t)s->count);
    nbt_set_int(c, TAG_SHORT, "Damage", (int16_t)s->damage);
    if (s->tag) {
        Nbt *t = nbt_clone(s->tag);
        free(t->name);
        t->name = xstrdup("tag");
        t->type = TAG_COMPOUND;
        /* [luaent] Forge's ItemStack.writeToNBT: the stack's capabilities (CapabilityDispatcher.serializeNBT) are
         * "ForgeCaps" beside "tag", not in it. The engine keeps them in the tag while the stack lives (so two stacks
         * whose capabilities differ do not stack, as areCapsCompatible keeps them apart) and puts them back here. Only
         * with the mod layer's stack capabilities in use (g_stack_share_tag_hook): vanilla's ItemStack writes its tag as
         * it is. */
        Nbt *caps = NULL;
        for (int i = 0; g_stack_share_tag_hook && i < t->count; i++)
            if (t->children[i]->name && !strcmp(t->children[i]->name, "ForgeCaps")) {
                caps = t->children[i];
                memmove(&t->children[i], &t->children[i + 1], sizeof t->children[0] * (size_t)(t->count - i - 1));
                t->count--;
                break;
            }
        if (t->count || !caps) nbt_add(c, t);
        else nbt_free(t);
        if (caps) nbt_add(c, caps);
    }
    return c;
}

ItemStack stack_from_nbt(const Nbt *c) {
    ItemStack r = stack_make(0, 0, 0);
    if (!c || c->type != TAG_COMPOUND) return r;
    const Nbt *idt = nbt_get(c, "id");
    const Item *it = NULL;
    if (idt && idt->type == TAG_STRING) it = item_by_name(idt->str);
    else if (idt && idt->type >= TAG_BYTE && idt->type <= TAG_LONG) it = item_by_id((int)idt->v.i);
    if (!it) return r;
    r.id = it->id;
    r.count = (int8_t)nbt_int(c, "Count", 0);
    r.damage = (int16_t)nbt_int(c, "Damage", 0);
    if (r.damage < 0) r.damage = 0;
    const Nbt *tag = nbt_get(c, "tag");
    if (tag && tag->type == TAG_COMPOUND) r.tag = nbt_clone(tag);
    /* [luaent] ItemStack(NBTTagCompound): capNBT = "ForgeCaps", deserialized into the stack's capabilities - kept in the
     * tag here (stack_to_nbt); without the mod layer's stack capabilities, vanilla's, which never reads it */
    const Nbt *caps = g_stack_share_tag_hook ? nbt_get(c, "ForgeCaps") : NULL;
    if (caps && caps->type == TAG_COMPOUND && caps->count) {
        if (!r.tag) r.tag = nbt_new(TAG_COMPOUND, "tag");
        Nbt *old = (Nbt *)nbt_get(r.tag, "ForgeCaps");
        if (!old) nbt_add(r.tag, nbt_clone(caps));
    }
    return r;
}

/* ------------------------------------------------------------------ translation keys */
const char *item_translation_key(const ItemStack *s) {
    static __thread char bufs[8][160];   /* per thread: tooltips and the server's messages */
    static __thread int slot;
    const Item *it = stack_item(s);
    if (!it) return "item.null";
    int d = stack_empty(s) ? 0 : s->damage;
    const char *base = it->translation_key;
    char *out = bufs[slot = (slot + 1) % 8];
    const ItemX *x = XI(it);
    switch (x->type) {
    case T_MULTI: case T_ANVIL: snprintf(out, 160, "%s.%s", base, mapper_name(x->arg, d)); return out;
    case T_CLOTH: case T_BED: snprintf(out, 160, "%s.%s", base, pick(COLOR_KEY, 16, d)); return out;
    case T_COLORED:
        if (x->arg && d >= 0 && d < 3) { snprintf(out, 160, "%s.%s", base, N_TALLGRASS[d]); return out; }
        return base;
    case T_LEAVES:
        snprintf(out, 160, "%s.%s", base, x->arg ? pick(N_WOOD, 6, (d & 3) + 4) : N_WOOD[(d & 3) % 4]);
        return out;
    case T_SLAB:
        switch (it->id) {
        case 44: snprintf(out, 160, "%s.%s", base, pick(N_STONESLAB, 8, d)); return out;
        case 126: snprintf(out, 160, "%s.%s", base, pick(N_WOOD, 6, d)); return out;
        case 182: snprintf(out, 160, "%s.red_sandstone", base); return out;
        default: return base;
        }
    case T_COAL: return d == 1 ? "item.charcoal" : "item.coal";
    case T_FISH: {
        int t = (d >= 0 && d < 4) ? d : 0;
        snprintf(out, 160, "%s.%s.%s", base, N_FISH[t], (x->arg && t < 2) ? "cooked" : "raw");
        return out;
    }
    case T_DYE: snprintf(out, 160, "%s.%s", base, COLOR_KEY[15 - ((d >= 0 && d < 16) ? d : 0)]); return out;
    case T_SKULL: snprintf(out, 160, "%s.%s", base, pick(N_SKULL, 6, d)); return out;
    default: return base;
    }
}

/* ------------------------------------------------------------------ Item.getItemStackDisplayName */
const char *i18n(const char *key);                 /* gui.c: returns key itself when missing */
const char *i18n_fmt(const char *key, ...);
const char *book_display_name(const ItemStack *st); /* maps.c: ItemWrittenBook title or NULL */

/* PotionType.REGISTRY names; PotionUtils.getPotionFromItem falls back to "empty" for anything else */
static const char *const POTION_TYPES[] = {
    "empty", "water", "mundane", "thick", "awkward", "night_vision", "long_night_vision", "invisibility",
    "long_invisibility", "leaping", "long_leaping", "strong_leaping", "fire_resistance", "long_fire_resistance",
    "swiftness", "long_swiftness", "strong_swiftness", "slowness", "long_slowness", "water_breathing",
    "long_water_breathing", "healing", "strong_healing", "harming", "strong_harming", "poison", "long_poison",
    "strong_poison", "regeneration", "long_regeneration", "strong_regeneration", "strength", "long_strength",
    "strong_strength", "weakness", "long_weakness", "luck",
};

/* PotionType.getNamePrefixed: the base name (long_ / strong_ variants share it) */
static const char *potion_base_name(const ItemStack *s) {
    const char *n = s->tag ? nbt_string(s->tag, "Potion", "empty") : "empty";
    char low[64];
    size_t k = 0;
    const char *colon = strchr(n, ':');
    if (colon) {
        if (colon - n != 9 || strncmp(n, "minecraft", 9)) {
            /* a mod's PotionType (mods_reg.c): its baseName */
            const ModPotionTypeDef *t = mods_reg_potion_type_by_name(n);
            return t ? t->base : "empty";
        }
        n = colon + 1;
    }
    for (; n[k] && k < sizeof low - 1; k++) low[k] = (char)(n[k] >= 'A' && n[k] <= 'Z' ? n[k] + 32 : n[k]);
    low[k] = 0;
    for (int i = 0; i < COUNT(POTION_TYPES); i++) {
        if (strcmp(POTION_TYPES[i], low)) continue;
        const char *b = POTION_TYPES[i];
        if (!strncmp(b, "long_", 5)) return b + 5;
        if (!strncmp(b, "strong_", 7)) return b + 7;
        return b;
    }
    return "empty";
}

/* Item.getItemStackDisplayName (not ItemStack.getDisplayName: display.Name is the caller's business) with the
 * ItemPotion / ItemSplashPotion / ItemLingeringPotion / ItemTippedArrow / ItemBanner / ItemShield / ItemSkull /
 * ItemMonsterPlacer / ItemWrittenBook overrides. */
char *item_display_name(const ItemStack *st, char *out, int len) {
    char key[192];
    const char *v = NULL;
    int id = stack_empty(st) ? 0 : st->id;
    const ItemModHooks *h = mod_hooks(st);
    if (h && h->name && h->name(st, out, len)) return out;
    switch (id) {
    case 373: case 438: case 441: case 440: {
        const char *pre = id == 373 ? "potion" : id == 438 ? "splash_potion" : id == 441 ? "lingering_potion" : "tipped_arrow";
        snprintf(key, sizeof key, "%s.effect.%s", pre, potion_base_name(st));
        v = i18n(key);
        break;
    }
    case 425:   /* ItemBanner: EnumDyeColor.byDyeDamage(meta & 15) */
        snprintf(key, sizeof key, "item.banner.%s.name", COLOR_KEY[15 - (st->damage & 15)]);
        v = i18n(key);
        break;
    case 442: {  /* ItemShield: TileEntityBanner.getColor (BlockEntityTag.Base, default BLACK) */
        const Nbt *bet = st->tag ? nbt_get(st->tag, "BlockEntityTag") : NULL;
        if (bet && bet->type == TAG_COMPOUND) {
            const Nbt *base = nbt_get(bet, "Base");
            int d = base ? (int)base->v.i : 0;
            if (d < 0 || d > 15) d = 0;
            snprintf(key, sizeof key, "item.shield.%s.name", COLOR_KEY[15 - d]);
        } else {
            snprintf(key, sizeof key, "item.shield.name");
        }
        v = i18n(key);
        break;
    }
    case 397: {  /* ItemSkull: player heads with SkullOwner */
        const Nbt *o = st->damage == 3 && st->tag ? nbt_get(st->tag, "SkullOwner") : NULL;
        const char *owner = NULL;
        if (o && o->type == TAG_STRING) owner = o->str;
        else if (o && o->type == TAG_COMPOUND) { const Nbt *nm = nbt_get(o, "Name"); if (nm && nm->type == TAG_STRING) owner = nm->str; }
        if (owner) v = i18n_fmt("item.skull.player.name", owner, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        break;
    }
    case 383: {  /* ItemMonsterPlacer: "Spawn" + " " + entity.<translation name>.name */
        const Nbt *et = st->tag ? nbt_get(st->tag, "EntityTag") : NULL;
        const char *eid = et && et->type == TAG_COMPOUND ? nbt_string(et, "id", NULL) : NULL;
        const EntityType *t = eid ? entity_type_by_resource(eid) : NULL;   /* [player agent] getNamedIdFrom */
        char base[96];
        snprintf(base, sizeof base, "%s", i18n("item.monsterPlacer.name"));
        if (t && t->old_name) {
            snprintf(key, sizeof key, "entity.%s.name", t->old_name);
            snprintf(out, (size_t)len, "%s %s", base, i18n(key));
            return out;
        }
        snprintf(out, (size_t)len, "%s", base);
        return out;
    }
    case 387: v = book_display_name(st); break;
    default: break;
    }
    if (!v) {
        snprintf(key, sizeof key, "%s.name", item_translation_key(st));
        v = i18n(key);
        if (v == key) v = item_translation_key(st);   /* no translation: vanilla shows the key */
    }
    snprintf(out, (size_t)len, "%s", v);
    /* String.trim() */
    int n = (int)strlen(out);
    while (n > 0 && (unsigned char)out[n - 1] <= ' ') out[--n] = 0;
    int s = 0;
    while (out[s] && (unsigned char)out[s] <= ' ') s++;
    if (s) memmove(out, out + s, (size_t)(n - s + 1));
    return out;
}

/* Item.getRarity(stack).color as a formatting code char: 'f' COMMON, 'e' UNCOMMON, 'b' RARE, 'd' EPIC */
int item_rarity_code(const ItemStack *st) {
    if (stack_empty(st)) return 'f';
    const Item *it = item_by_id(st->id);
    const Nbt *ench = st->tag ? nbt_get(st->tag, "ench") : NULL;
    int enchanted = ench && ench->type == TAG_LIST && ench->count > 0;   /* ItemStack.isItemEnchanted */
    if (st->id == 322) return st->damage == 0 ? 'b' : 'd';               /* ItemAppleGold */
    if (st->id == 403) {                                                 /* ItemEnchantedBook */
        const Nbt *stored = st->tag ? nbt_get(st->tag, "StoredEnchantments") : NULL;
        if (stored && stored->type == TAG_LIST && stored->count > 0) return 'e';
    }
    if (it && XI(it)->type == T_RECORD) return 'b';                      /* ItemRecord */
    return enchanted ? 'b' : 'f';
}

/* ------------------------------------------------------------------ Item.addInformation */
#define FMT_GRAY "\xc2\xa7" "7"
#define FMT_RED "\xc2\xa7" "c"
#define FMT_BLUE "\xc2\xa7" "9"
#define FMT_PURPLE "\xc2\xa7" "5"

typedef struct { char (*l)[128]; int n, max; } InfoLines;
static void info_add(InfoLines *t, const char *fmt, ...) {
    if (t->n >= t->max) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t->l[t->n++], 128, fmt, ap);
    va_end(ap);
}
static const char *tr(const char *key) { return i18n(key); }
static const char *trf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return i18n(buf);
}

static const int FIREWORK_DYES[16] = {   /* ItemDye.DYE_COLORS, by dye damage */
    0x1E1B1B, 11743532, 3887386, 5320730, 2437522, 8073150, 2651799, 0xABABAB,
    0x434343, 14188952, 4312372, 14602026, 6719955, 12801229, 15435844, 0xF0F0F0,
};
static void color_list(const Nbt *arr, char *out, size_t n) {
    char key[64];
    size_t k = strlen(out);
    for (int i = 0; arr && i < arr->count; i++) {
        const char *name = tr("item.fireworksCharge.customColor");
        for (int d = 0; d < 16; d++)
            if (arr->ints[i] == FIREWORK_DYES[d]) { name = trf(key, sizeof key, "item.fireworksCharge.%s", COLOR_KEY[15 - d]); break; }
        k += (size_t)snprintf(out + k, k < n ? n - k : 0, "%s%s", i ? ", " : "", name);
        if (k >= n) break;
    }
}
/* ItemFireworkCharge.addExplosionInfo; indent = "  " for rocket sub-lines after the first */
static void explosion_info(InfoLines *t, const Nbt *ex, const char *indent) {
    char key[64], buf[128];
    int type = ex ? (int)(int8_t)nbt_int(ex, "Type", 0) : 0;
    if (type >= 0 && type <= 4) info_add(t, "%s", trf(key, sizeof key, "item.fireworksCharge.type.%d", type));
    else info_add(t, "%s", tr("item.fireworksCharge.type"));
    const Nbt *c = ex ? nbt_get(ex, "Colors") : NULL;
    if (c && c->type == TAG_INT_ARRAY && c->count > 0) { buf[0] = 0; color_list(c, buf, sizeof buf); info_add(t, "%s%s", indent, buf); }
    const Nbt *f = ex ? nbt_get(ex, "FadeColors") : NULL;
    if (f && f->type == TAG_INT_ARRAY && f->count > 0) {
        snprintf(buf, sizeof buf, "%s ", tr("item.fireworksCharge.fadeTo"));
        color_list(f, buf, sizeof buf);
        info_add(t, "%s%s", indent, buf);
    }
    if (ex && nbt_int(ex, "Trail", 0)) info_add(t, "%s%s", indent, tr("item.fireworksCharge.trail"));
    if (ex && nbt_int(ex, "Flicker", 0)) info_add(t, "%s%s", indent, tr("item.fireworksCharge.flicker"));
}

/* DecimalFormat("#.##") */
static void fmt_dec(double d, char *out, size_t n) {
    snprintf(out, n, "%.2f", d);
    char *dot = strchr(out, '.');
    if (!dot) return;
    char *e = out + strlen(out) - 1;
    while (e > dot && *e == '0') *e-- = 0;
    if (e == dot) *e = 0;
}

/* PotionUtils.addPotionTooltip(stack, list, durationFactor) */
static void potion_tooltip(InfoLines *t, const ItemStack *st, float factor) {
    PotionSpec sp[16];
    int n = potion_effects_from_stack(st, sp, 16);
    struct { const char *attr; double amount; int op; } mods[16];
    int nm = 0;
    char key[64], num[32], buf[128];
    if (n == 0) info_add(t, FMT_GRAY "%s", tr("effect.none"));
    for (int i = 0; i < n; i++) {
        int p = sp[i].potion, amp = sp[i].amplifier;
        const char *attr = NULL;
        double base = 0.0, amount;
        int op = 0;
        switch (p) {   /* Potion.registerPotionAttributeModifier values */
        case EFF_SPEED: attr = "generic.movementSpeed"; base = (double)0.2f; op = 2; break;
        case EFF_SLOWNESS: attr = "generic.movementSpeed"; base = (double)-0.15f; op = 2; break;
        case EFF_HASTE: attr = "generic.attackSpeed"; base = (double)0.1f; op = 2; break;
        case EFF_MINING_FATIGUE: attr = "generic.attackSpeed"; base = (double)-0.1f; op = 2; break;
        case EFF_STRENGTH: attr = "generic.attackDamage"; base = 3.0; break;    /* PotionAttackDamage.bonusPerLevel */
        case EFF_WEAKNESS: attr = "generic.attackDamage"; base = -4.0; break;
        case EFF_HEALTH_BOOST: attr = "generic.maxHealth"; base = 4.0; break;
        case EFF_LUCK: attr = "generic.luck"; base = 1.0; break;
        case EFF_UNLUCK: attr = "generic.luck"; base = -1.0; break;
        default: break;
        }
        amount = base * (double)(amp + 1);
        if (attr && nm < 16) { mods[nm].attr = attr; mods[nm].amount = amount; mods[nm].op = op; nm++; }
        /* a Lua mod's potion: the modifiers it registered (Potion.getAttributeModifierMap), each times amp + 1 */
        const ModPotionDef *mp = p >= EFF_COUNT || p == 0 ? mods_reg_potion_by_id(p) : NULL;
        for (int k = 0; mp && k < mp->attr_count && nm < 16; k++) {
            mods[nm].attr = attribute_name(mp->attrs[k].attr);
            mods[nm].amount = mp->attrs[k].amount * (double)(amp + 1);
            mods[nm].op = mp->attrs[k].op;
            nm++;
        }
        int k = snprintf(buf, sizeof buf, "%s", tr(potion_name(p)));
        if (amp > 0) k += snprintf(buf + k, sizeof buf - (size_t)k, " %s", trf(key, sizeof key, "potion.potency.%d", amp));
        if (sp[i].duration > 20) {
            int ticks = (int)floorf((float)sp[i].duration * factor), secs = ticks / 20, mins = secs / 60;
            secs %= 60;
            snprintf(buf + k, sizeof buf - (size_t)k, " (%d:%s%d)", mins, secs < 10 ? "0" : "", secs);
        }
        info_add(t, "%s%s", potion_is_bad(p) ? FMT_RED : FMT_BLUE, buf);
    }
    if (nm == 0) return;
    info_add(t, "%s", "");
    info_add(t, FMT_PURPLE "%s", tr("potion.whenDrank"));
    for (int i = 0; i < nm; i++) {
        double d = mods[i].amount, shown = mods[i].op == 1 || mods[i].op == 2 ? d * 100.0 : d;
        if (d == 0.0) continue;
        fmt_dec(d > 0.0 ? shown : -shown, num, sizeof num);
        const char *an = trf(key, sizeof key, "attribute.name.%s", mods[i].attr);
        char akey[48];
        snprintf(akey, sizeof akey, "attribute.modifier.%s.%d", d > 0.0 ? "plus" : "take", mods[i].op);
        info_add(t, "%s%s", d > 0.0 ? FMT_BLUE : FMT_RED, i18n_fmt(akey, num, an, NULL, NULL, NULL, NULL, NULL, NULL));
    }
}

/* Item.addInformation for ItemRecord, ItemFirework, ItemFireworkCharge, ItemBanner / ItemShield
 * (appendHoverTextFromTileEntityTag) and ItemPotion / ItemSplashPotion / ItemLingeringPotion / ItemTippedArrow.
 * Lines are translated, formatting codes included; ItemStack.getTooltip / GuiScreen add the rest. */
int item_add_information(const ItemStack *st, int advanced, char lines[][128], int max) {
    InfoLines t = {lines, 0, max};
    char key[96];
    const ItemModHooks *h = mod_hooks(st);
    int n;
    (void)advanced;
    if (stack_empty(st)) return 0;
    if (h && h->info && h->info(st, advanced, lines, max, &n)) return n;
    const Item *it = item_by_id(st->id);
    if (!it) return 0;
    if (XI(it)->type == T_RECORD) {
        info_add(&t, "%s", trf(key, sizeof key, "item.record.%s.desc", it->name + 7));   /* "record_13" -> "13" */
    } else if (st->id == 401) {
        const Nbt *fw = st->tag ? nbt_get(st->tag, "Fireworks") : NULL;
        if (fw && fw->type == TAG_COMPOUND) {
            const Nbt *fl = nbt_get(fw, "Flight");
            if (fl && fl->type >= TAG_BYTE && fl->type <= TAG_DOUBLE)
                info_add(&t, "%s %d", tr("item.fireworks.flight"), (int)(int8_t)(fl->type >= TAG_FLOAT ? (int64_t)fl->v.d : fl->v.i));
            const Nbt *ex = nbt_get(fw, "Explosions");
            for (int i = 0; ex && ex->type == TAG_LIST && i < ex->count; i++)
                if (ex->children[i]->type == TAG_COMPOUND) explosion_info(&t, ex->children[i], "  ");
        }
    } else if (st->id == 402) {
        if (st->tag) {   /* getCompoundTag never returns null: a tag without Explosion still lists "Small Ball" */
            const Nbt *ex = nbt_get(st->tag, "Explosion");
            explosion_info(&t, ex && ex->type == TAG_COMPOUND ? ex : NULL, "");
        }
    } else if (st->id == 425 || st->id == 442) {
        const Nbt *bet = st->tag ? nbt_get(st->tag, "BlockEntityTag") : NULL;
        const Nbt *pl = bet && bet->type == TAG_COMPOUND ? nbt_get(bet, "Patterns") : NULL;
        static const struct { const char *hash, *file; } BP[] = {
            {"b", "base"}, {"bl", "square_bottom_left"}, {"br", "square_bottom_right"}, {"tl", "square_top_left"},
            {"tr", "square_top_right"}, {"bs", "stripe_bottom"}, {"ts", "stripe_top"}, {"ls", "stripe_left"},
            {"rs", "stripe_right"}, {"cs", "stripe_center"}, {"ms", "stripe_middle"}, {"drs", "stripe_downright"},
            {"dls", "stripe_downleft"}, {"ss", "small_stripes"}, {"cr", "cross"}, {"sc", "straight_cross"},
            {"bt", "triangle_bottom"}, {"tt", "triangle_top"}, {"bts", "triangles_bottom"}, {"tts", "triangles_top"},
            {"ld", "diagonal_left"}, {"rd", "diagonal_up_right"}, {"lud", "diagonal_up_left"}, {"rud", "diagonal_right"},
            {"mc", "circle"}, {"mr", "rhombus"}, {"vh", "half_vertical"}, {"hh", "half_horizontal"},
            {"vhr", "half_vertical_right"}, {"hhb", "half_horizontal_bottom"}, {"bo", "border"}, {"cbo", "curly_border"},
            {"cre", "creeper"}, {"gra", "gradient"}, {"gru", "gradient_up"}, {"bri", "bricks"}, {"sku", "skull"},
            {"flo", "flower"}, {"moj", "mojang"},
        };
        for (int i = 0; pl && pl->type == TAG_LIST && i < pl->count && i < 6; i++) {
            const Nbt *p = pl->children[i];
            const char *hash = nbt_string(p, "Pattern", "");
            int c = (int)nbt_int(p, "Color", 0);
            if (c < 0 || c > 15) c = 0;
            for (size_t k = 0; k < sizeof BP / sizeof BP[0]; k++) {
                if (strcmp(BP[k].hash, hash)) continue;
                info_add(&t, "%s", trf(key, sizeof key, "item.banner.%s.%s", BP[k].file, COLOR_KEY[15 - c]));
                break;
            }
        }
    } else if (st->id == 373 || st->id == 438) {
        potion_tooltip(&t, st, 1.0f);
    } else if (st->id == 441) {
        potion_tooltip(&t, st, 0.25f);
    } else if (st->id == 440) {
        potion_tooltip(&t, st, 0.125f);
    }
    return t.n;
}

/* ------------------------------------------------------------------ food / use action */
static const struct { int raw_heal; float raw_sat; int cooked_heal; float cooked_sat; } FISH_FOOD[4] = {
    {2, 0.1f, 5, 0.6f}, {2, 0.1f, 6, 0.8f}, {1, 0.1f, 0, 0.0f}, {1, 0.1f, 0, 0.0f},
};

int stack_food_heal(const ItemStack *s) {
    const Item *it = stack_item(s);
    if (!it || !IS_FOOD(XI(it)->type)) return 0;
    if (XI(it)->type == T_FISH) {
        int t = (s->damage >= 0 && s->damage < 4) ? s->damage : 0;
        return (XI(it)->arg && t < 2) ? FISH_FOOD[t].cooked_heal : FISH_FOOD[t].raw_heal;
    }
    return it->food_amount;
}

float stack_food_saturation(const ItemStack *s) {
    const Item *it = stack_item(s);
    if (!it || !IS_FOOD(XI(it)->type)) return 0.0f;
    if (XI(it)->type == T_FISH) {
        int t = (s->damage >= 0 && s->damage < 4) ? s->damage : 0;
        return (XI(it)->arg && t < 2) ? FISH_FOOD[t].cooked_sat : FISH_FOOD[t].raw_sat;
    }
    return it->saturation;
}

/* EnumAction: 0 none, 1 eat, 2 drink, 3 block, 4 bow */
int item_use_action(const ItemStack *s) {
    const Item *it = stack_item(s);
    const ItemModHooks *h = mod_hooks(s);
    int action, duration;
    if (h && h->use_info && h->use_info(s, &action, &duration)) return action;
    if (!it) return 0;
    int t = XI(it)->type;
    if (IS_FOOD(t)) return 1;
    if (t == T_POTION || t == T_MILK) return 2;
    if (t == T_SHIELD) return 3;
    if (t == T_BOW) return 4;
    return 0;
}

int item_use_duration(const ItemStack *s) {
    const ItemModHooks *h = mod_hooks(s);
    int action, duration;
    if (h && h->use_info && h->use_info(s, &action, &duration)) return duration;
    switch (item_use_action(s)) {
    case 1: { const Item *it = stack_item(s); return it ? item_eat_ticks(it) : 32; }
    case 2: return 32;
    case 3: case 4: return 72000;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ mining */
static int in_set(int id, const short *set, int n) {
    for (int i = 0; i < n; i++) if (set[i] == id) return 1;
    return 0;
}
static const short PICKAXE_SET[] = {157, 16, 4, 28, 57, 56, 43, 27, 41, 14, 79, 42, 15, 22, 21, 74, 48, 87, 174, 66, 73, 24, 179, 1, 44, 77, 70};
static const short AXE_SET[] = {5, 47, 17, 162, 54, 86, 91, 103, 65, 143, 72};
static const short SPADE_SET[] = {82, 3, 60, 2, 13, 110, 12, 80, 78, 88, 208, 252};

static float ic_destroy_speed(const Item *it, const ItemStack *st, BState s) {
    const Material *m = blk_material(s);
    int id = BS_ID(s);
    switch (XI(it)->type) {
    case T_PICKAXE:
        if (m == &MAT_IRON || m == &MAT_ANVIL || m == &MAT_ROCK) return it->efficiency;
        return in_set(id, PICKAXE_SET, COUNT(PICKAXE_SET)) ? it->efficiency : 1.0f;
    case T_AXE:
        if (m == &MAT_WOOD || m == &MAT_PLANTS || m == &MAT_VINE) return it->efficiency;
        return in_set(id, AXE_SET, COUNT(AXE_SET)) ? it->efficiency : 1.0f;
    case T_SPADE:
        return in_set(id, SPADE_SET, COUNT(SPADE_SET)) ? it->efficiency : 1.0f;
    case T_SWORD:
        if (id == 30) return 15.0f;
        if (m == &MAT_PLANTS || m == &MAT_VINE || m == &MAT_CORAL || m == &MAT_LEAVES || m == &MAT_GOURD) return 1.5f;
        return 1.0f;
    case T_SHEARS:
        if (id == 30 || m == &MAT_LEAVES) return 15.0f;
        if (id == 35) return 5.0f;
        return 1.0f;
    default:
        return 1.0f;
    }
}

static int ic_can_harvest(const Item *it, BState s) {
    int id = BS_ID(s), lvl = it->tool_level;
    const Material *m;
    switch (XI(it)->type) {
    case T_PICKAXE:
        if (id == 49) return lvl == 3;
        if (id == 57 || id == 56 || id == 129 || id == 133 || id == 41 || id == 14 || id == 73 || id == 74) return lvl >= 2;
        if (id == 42 || id == 15 || id == 22 || id == 21) return lvl >= 1;
        m = blk_material(s);
        return m == &MAT_ROCK || m == &MAT_IRON || m == &MAT_ANVIL;
    case T_SPADE: return id == 78 || id == 80;
    case T_SWORD: return id == 30;
    case T_SHEARS: return id == 30 || id == 55 || id == 132;
    default: return 0;
    }
}

float stack_destroy_speed(const ItemStack *s, BState state) {
    const Item *it = stack_item(s);
    const ItemModHooks *h = mod_hooks(s);
    float f;
    if (h && h->destroy_speed && h->destroy_speed(s, state, &f)) return f;
    return it ? it->cls->destroy_speed(it, s, state) : 1.0f;
}

int stack_can_harvest(const ItemStack *s, BState state) {
    const Item *it = stack_item(s);
    const ItemModHooks *h = mod_hooks(s);
    int r;
    if (h && h->can_harvest && h->can_harvest(s, state, &r)) return r;
    return it ? it->cls->can_harvest(it, state) : 0;
}

/* ------------------------------------------------------------------ damage */
static __thread JRandom g_item_rand;  /* attemptDamageItem's Random when no entity is given */
double java_math_random(void);   /* entity.c: Math.random */

static int enchant_level(const ItemStack *s, int ench_id) {
    const Nbt *l = s->tag ? nbt_get(s->tag, "ench") : NULL;
    if (!l || l->type != TAG_LIST) return 0;
    for (int i = 0; i < l->count; i++)
        if (l->children[i]->type == TAG_COMPOUND && nbt_int(l->children[i], "id", -1) == ench_id)
            return (int)nbt_int(l->children[i], "lvl", 0);
    return 0;
}

struct Player;
void adv_trigger_item_durability_changed(struct Player *p, const ItemStack *item, int new_damage);   /* advancements.c */

/* ItemStack.damageItem -> attemptDamageItem(amount, entityIn.getRNG(), player): the Unbreaking rolls come from the
 * holder's own Random; a broken stack plays renderBrokenItemStack, shrinks by one and counts stat.breakItem */
void stack_damage_item(ItemStack *s, int n, Entity *e) {
    if (e && e->kind == ENT_PLAYER && entity_is_creative(e)) return;
    if (!stack_is_damageable(s)) return;
    JRandom *r = e ? &e->rand : &g_item_rand;
    if (n > 0) {
        int lvl = enchant_level(s, 34), neg = 0;  /* unbreaking */
        const Item *it = item_by_id(s->id);
        for (int i = 0; lvl > 0 && i < n; i++) {
            if (XI(it)->type == T_ARMOR && jr_next_float(r) < 0.6f) continue;
            if (jr_next_int_n(r, lvl + 1) > 0) neg++;
        }
        n -= neg;
        if (n <= 0) return;
    }
    s->damage += n;
    if (e && e->player) adv_trigger_item_durability_changed(e->player, s, s->damage);   /* advancements */
    if (s->damage > item_by_id(s->id)->max_damage) {
        if (e) living_render_broken_item(e, s);          /* EntityLivingBase.renderBrokenItemStack: sound + particles */
        s->count--;
        if (e && e->player) stat_add_item(e->player, "stat.breakItem.", s->id, 1);   /* StatList.getObjectBreakStats */
        s->damage = 0;
    }
}

/* ItemStack.onBlockDestroyed -> Item.onBlockDestroyed: ItemTool wears by one on the server for a block of non-zero
 * hardness, ItemSword by two on both sides, ItemShears by one on the server for any block; every other item
 * (hoes, bows, flint and steel ...) is left alone. A Forge item's own onBlockDestroyed is not reached from here: a
 * damageable one wears as an ItemTool does. When the item's method answers true, ItemStack.onBlockDestroyed counts
 * stat.useItem for the player (EntityPlayerSP.addStat does nothing, so only the server's counts). */
void stack_on_block_destroyed(ItemStack *s, World *w, BState state, int x, int y, int z, Entity *e) {
    const Item *it = stack_empty(s) ? NULL : item_by_id(s->id);
    if (!it) return;
    const Block *b = bs_block(state);
    int t = XI(it)->type, remote = w && w->is_remote, used = 0, id = s->id;
    int hard = (double)b->cls->block_hardness(b, state, w, x, y, z) != 0.0;
    if (t == T_PICKAXE || t == T_AXE || t == T_SPADE) {
        if (!remote && hard) stack_damage_item(s, 1, e);
        used = 1;
    } else if (t == T_SWORD) {
        if (hard) stack_damage_item(s, 2, e);
        used = 1;
    } else if (t == T_SHEARS) {
        if (!remote) stack_damage_item(s, 1, e);
        used = b->material == &MAT_LEAVES || b->id == 30 || b->id == 31 || b->id == 106 || b->id == 132 || b->id == 35;
    } else if (it->mod_handle > 0 && it->max_damage > 0) {
        if (!remote && hard) stack_damage_item(s, 1, e);
    }
    if (used && !remote && e && e->player) stat_add_item(e->player, "stat.useItem.", id, 1);
}

/* ItemStack.hitEntity -> Item.hitEntity: ItemTool wears by two, ItemSword and ItemHoe by one, and those answer true,
 * which counts stat.useItem for the attacking player */
void stack_hit_entity(ItemStack *s, Entity *attacker) {
    const Item *it = stack_empty(s) ? NULL : item_by_id(s->id);
    if (!it) return;
    int t = XI(it)->type, id = s->id;
    if (t == T_PICKAXE || t == T_AXE || t == T_SPADE) stack_damage_item(s, 2, attacker);
    else if (t == T_SWORD || t == T_HOE) stack_damage_item(s, 1, attacker);
    else return;
    if (attacker && attacker->player && !(attacker->world && attacker->world->is_remote))
        stat_add_item(attacker->player, "stat.useItem.", id, 1);
}

/* ------------------------------------------------------------------ use helpers */
/* Per thread: the client's use prediction (game.c) and the integrated server (server_play.c) run item uses at once. */
static __thread ItemStack *g_use;  /* EntityPlayer.getHeldItem(hand) for the active use call */
static __thread Entity *g_user;    /* the player of that call: the sounds below leave them out, as vanilla's do */
static __thread ItemStack g_empty_stack;

static ItemStack *held(void) { return g_use ? g_use : &g_empty_stack; }
static void shrink(ItemStack *s, int n) { if (s != &g_empty_stack) s->count -= n; }

static const struct { const char *place; float volume, pitch; } SOUND_TYPES[SOUND_COUNT] = {
    {"block.wood.place", 1.0f, 1.0f},  {"block.gravel.place", 1.0f, 1.0f}, {"block.grass.place", 1.0f, 1.0f},
    {"block.stone.place", 1.0f, 1.0f}, {"block.metal.place", 1.0f, 1.5f},  {"block.glass.place", 1.0f, 1.0f},
    {"block.cloth.place", 1.0f, 1.0f}, {"block.sand.place", 1.0f, 1.0f},   {"block.snow.place", 1.0f, 1.0f},
    {"block.ladder.place", 1.0f, 1.0f}, {"block.anvil.place", 0.3f, 1.0f}, {"block.slime.place", 1.0f, 1.0f},
};

/* World.playSound(player, pos, ...): an item use runs twice, once as the client's prediction and once on the
 * server, and the player hears the client's; the server's goes to everyone else. Excluding nobody here made every
 * placed block (and tilled field, lit fire, emptied bucket...) sound twice for the player who did it. */
static void sound_at(World *w, int x, int y, int z, const char *snd, int cat, float vol, float pitch) {
    world_play_sound(w, g_user, x + 0.5, y + 0.5, z + 0.5, snd, cat, vol, pitch);
}
/* World.playSound(null, pos, ...): the uses that return SUCCESS on the client before doing anything (ItemEnderEye,
 * ItemFireball, ItemBed) have no client prediction to hear, so the server's sound goes to everyone, the user too.
 * Through sound_at they were silent for the player who used the item. */
static void sound_at_all(World *w, int x, int y, int z, const char *snd, int cat, float vol, float pitch) {
    world_play_sound(w, NULL, x + 0.5, y + 0.5, z + 0.5, snd, cat, vol, pitch);
}
static void play_place(World *w, const Block *b, int x, int y, int z) {
    int st = (unsigned)b->sound < (unsigned)SOUND_COUNT ? (int)b->sound : SOUND_STONE;
    sound_at(w, x, y, z, SOUND_TYPES[st].place, CAT_BLOCKS, (SOUND_TYPES[st].volume + 1.0f) / 2.0f, SOUND_TYPES[st].pitch * 0.8f);
}

static const Block *blk_at(World *w, int x, int y, int z) { return bs_block(world_get_state(w, x, y, z)); }
static int replaceable_at(World *w, int x, int y, int z) {
    const Block *b = blk_at(w, x, y, z);
    return b->cls->is_replaceable(b, w, x, y, z);
}
static int meta_of(BState s) { int id; return block_state_to_legacy(s, &id); }

/* EntityPlayer.canPlayerEdit: capabilities.allowEdit (false in adventure/spectator). CanPlaceOn tags are ignored. */
/* EntityPlayer.canPlayerEdit(pos, facing, stack) (combat.c): allowEdit, else the stack's CanPlaceOn must list the block
 * at pos.offset(facing.getOpposite()); each item passes the pos vanilla passes */
int player_can_edit(Entity *player, int x, int y, int z, int face, const ItemStack *st);
static int can_edit_at(Entity *p, int x, int y, int z, Facing face) { return player_can_edit(p, x, y, z, (int)face, held()); }

static int no_entity_collision(World *w, const Block *b, BState s, int x, int y, int z, int *has_box) {
    AABB box;
    *has_box = b->cls->collision_box(b, s, w, x, y, z, &box);
    return !*has_box || world_check_no_entity_collision(w, aabb_offset(box, x, y, z), NULL);
}

/* World.mayPlace(block, pos, skipCollisionCheck, side, null) */
static int may_place(World *w, const Block *b, int x, int y, int z, int skip_collision, Facing side) {
    BState here = world_get_state(w, x, y, z);
    int has_box;
    if (!skip_collision && !no_entity_collision(w, b, b->default_state, x, y, z, &has_box)) return 0;
    if (blk_material(here) == &MAT_CIRCUITS && b->id == 145) return 1;
    return blk_material(here)->replaceable && b->cls->can_place_on_side(b, w, x, y, z, side);
}

static Facing facing_from_yaw(float yaw) { return HORIZONTAL[floor_i((double)yaw / 90.0 + 0.5) & 3]; }

static const Block *block_or_null(int id) { return (id >= 0 && id < 4096) ? BLOCKS[id] : NULL; }

/* ------------------------------------------------------------------ ItemBlock family */
struct Player;
void adv_trigger_placed_block(struct Player *p, int x, int y, int z, const ItemStack *item);   /* advancements.c */
/* CriteriaTriggers.PLACED_BLOCK.trigger for an EntityPlayerMP, where each item class fires it (ItemBlock,
 * ItemBlockSpecial, ItemSlab, ItemSnow, ItemBed, ItemSign, ItemBanner, ItemSkull, ItemSeeds, ItemRedstone,
 * ItemFlintAndSteel, ItemBucket, ItemLilyPad - not doors, cocoa beans, eyes of ender or carrots) */
static void placed_block(Entity *p, World *w, int x, int y, int z, const ItemStack *st) {
    if (w && !w->is_remote && p && p->player) adv_trigger_placed_block(p->player, x, y, z, st);
}

static int use_itemblock(const Item *it, Entity *p, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz) {
    const Block *b = it->block;
    if (!b) return 0;
    if (!replaceable_at(w, x, y, z)) { x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face]; }
    ItemStack *st = held();
    if (stack_empty(st) || !can_edit_at(p, x, y, z, face) || !may_place(w, b, x, y, z, 0, face)) return -1;
    int meta = it->cls->metadata(it, st->damage);
    BState s = b->cls->state_for_placement(b, w, x, y, z, face, hx, hy, hz, meta, p);
    if (world_set_state(w, x, y, z, s, 11)) {
        s = world_get_state(w, x, y, z);
        if (BS_ID(s) == b->id) {
            tile_entity_apply_item(w, x, y, z, p, st, 0);
            b->cls->on_placed_by(b, w, x, y, z, s, p, st);
            placed_block(p, w, x, y, z, st);
        }
        play_place(w, b, x, y, z);
        shrink(st, 1);
    }
    return 1;
}

/* BlockSlab.getTypeForItem compared as the variant meta bits */
static int slab_item_variant(int single, int damage) {
    int v = damage & 7;
    if (single == 126) return v < 6 ? v : 0;
    if (single == 44) return v;
    return 0;
}
static int slab_state_variant(int single, BState s) { return single == 205 || single == 182 ? 0 : (meta_of(s) & 7); }

static void slab_place_double(Entity *p, ItemStack *st, World *w, int x, int y, int z, int dbl, int variant) {
    const Block *db = block_or_null(dbl);
    if (!db) return;
    BState ds = block_state_from_legacy(dbl, variant);
    int has_box;
    if (no_entity_collision(w, db, ds, x, y, z, &has_box) && has_box && world_set_state(w, x, y, z, ds, 11)) {
        play_place(w, db, x, y, z);
        shrink(st, 1);
        placed_block(p, w, x, y, z, st);   /* ItemSlab: after the shrink */
    }
}

static int use_slab(const Item *it, Entity *p, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz) {
    ItemStack *st = held();
    if (!it->block) return 0;
    int single = it->block->id, dbl = XI(it)->arg;
    if (stack_empty(st) || !can_edit_at(p, x + FACE_DX[face], y + FACE_DY[face], z + FACE_DZ[face], face)) return -1;
    int variant = slab_item_variant(single, st->damage);
    BState here = world_get_state(w, x, y, z);
    if (BS_ID(here) == single) {
        int top = (meta_of(here) & 8) != 0;
        if (((face == FACE_UP && !top) || (face == FACE_DOWN && top)) && slab_state_variant(single, here) == variant) {
            slab_place_double(p, st, w, x, y, z, dbl, variant);
            return 1;
        }
    }
    int ox = x + FACE_DX[face], oy = y + FACE_DY[face], oz = z + FACE_DZ[face];
    BState o = world_get_state(w, ox, oy, oz);
    if (BS_ID(o) == single && slab_state_variant(single, o) == variant) {
        slab_place_double(p, st, w, ox, oy, oz, dbl, variant);
        return 1;
    }
    return use_itemblock(it, p, w, x, y, z, hand, face, hx, hy, hz);
}

static int use_snow(const Item *it, Entity *p, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz) {
    ItemStack *st = held();
    if (stack_empty(st) || !can_edit_at(p, x, y, z, face)) return -1;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    int px = x, py = y, pz = z;
    if (!((face == FACE_UP && b->id == 78) || b->cls->is_replaceable(b, w, x, y, z))) {
        px += FACE_DX[face]; py += FACE_DY[face]; pz += FACE_DZ[face];
        s = world_get_state(w, px, py, pz);
        b = bs_block(s);
    }
    if (b->id == 78) {
        int layers = (meta_of(s) & 7) + 1;
        if (layers < 8) {
            BState ns = block_state_from_legacy(78, layers);
            int has_box;
            if (no_entity_collision(w, b, ns, px, py, pz, &has_box) && has_box && world_set_state(w, px, py, pz, ns, 10)) {
                play_place(w, b, px, py, pz);
                placed_block(p, w, x, y, z, st);   /* ItemSnow passes the clicked position */
                shrink(st, 1);
                return 1;
            }
        }
    }
    return use_itemblock(it, p, w, x, y, z, hand, face, hx, hy, hz);
}

/* ItemBlock.canPlaceBlockOnSide (+ ItemSlab override); 1 for non-ItemBlock items */
int stack_can_place_block_on_side(const ItemStack *s, World *w, int x, int y, int z, Facing side, Entity *player) {
    const Item *it = stack_item(s);
    if (!it || !IS_ITEMBLOCK(XI(it)->type) || !it->block) return 1;
    if (XI(it)->type == T_SLAB) {
        int single = it->block->id, variant = slab_item_variant(single, s->damage);
        BState here = world_get_state(w, x, y, z);
        if (BS_ID(here) == single) {
            int top = (meta_of(here) & 8) != 0;
            if (((side == FACE_UP && !top) || (side == FACE_DOWN && top)) && variant == slab_state_variant(single, here)) return 1;
        }
        BState o = world_get_state(w, x + FACE_DX[side], y + FACE_DY[side], z + FACE_DZ[side]);
        if (BS_ID(o) == single && variant == slab_state_variant(single, o)) return 1;
    }
    const Block *here = blk_at(w, x, y, z);
    if (here->id == 78) side = FACE_UP;
    else if (!here->cls->is_replaceable(here, w, x, y, z)) { x += FACE_DX[side]; y += FACE_DY[side]; z += FACE_DZ[side]; }
    return may_place(w, it->block, x, y, z, 0, side);
}

/* ------------------------------------------------------------------ ItemBlockSpecial / doors / beds / signs / skulls */
static int use_special(const Item *it, Entity *p, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz) {
    const Block *b = block_or_null(XI(it)->arg);
    if (!b) return 0;
    if (!replaceable_at(w, x, y, z)) { x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face]; }
    ItemStack *st = held();
    if (stack_empty(st) || !can_edit_at(p, x, y, z, face) || !may_place(w, b, x, y, z, 0, face)) return -1;
    BState s = b->cls->state_for_placement(b, w, x, y, z, face, hx, hy, hz, 0, p);
    if (!world_set_state(w, x, y, z, s, 11)) return -1;
    s = world_get_state(w, x, y, z);
    if (BS_ID(s) == b->id) {
        tile_entity_apply_item(w, x, y, z, p, st, 0);
        b->cls->on_placed_by(b, w, x, y, z, s, p, st);
        placed_block(p, w, x, y, z, st);
    }
    play_place(w, b, x, y, z);
    shrink(st, 1);
    return 1;
}

static void place_door(World *w, int x, int y, int z, Facing f, const Block *door, int hinge_right) {
    Facing r = facing_rotate_y(f), l = facing_rotate_y_ccw(f);
    int x2 = x + FACE_DX[r], z2 = z + FACE_DZ[r], x3 = x + FACE_DX[l], z3 = z + FACE_DZ[l];
    int n = blk_is_normal_cube(world_get_state(w, x3, y, z3)) + blk_is_normal_cube(world_get_state(w, x3, y + 1, z3));
    int n2 = blk_is_normal_cube(world_get_state(w, x2, y, z2)) + blk_is_normal_cube(world_get_state(w, x2, y + 1, z2));
    int left_door = BS_ID(world_get_state(w, x3, y, z3)) == door->id || BS_ID(world_get_state(w, x3, y + 1, z3)) == door->id;
    int right_door = BS_ID(world_get_state(w, x2, y, z2)) == door->id || BS_ID(world_get_state(w, x2, y + 1, z2)) == door->id;
    if ((left_door && !right_door) || n2 > n) hinge_right = 1;
    else if ((right_door && !left_door) || n2 < n) hinge_right = 0;
    int powered = world_is_block_powered(w, x, y, z) || world_is_block_powered(w, x, y + 1, z);
    BState s = door->default_state;
    s = bs_with(s, &PROP_HFACING, (int)f - 2);
    s = bs_with(s, &PROP_HINGE, hinge_right ? 1 : 0);
    s = bs_with(s, &PROP_POWERED, powered);
    s = bs_with(s, &PROP_OPEN, powered);
    world_set_state(w, x, y, z, bs_with(s, &PROP_HALF_DOOR, 1), 2);
    world_set_state(w, x, y + 1, z, bs_with(s, &PROP_HALF_DOOR, 0), 2);
    world_notify_neighbors(w, x, y, z, door, 0);
    world_notify_neighbors(w, x, y + 1, z, door, 0);
}

static int use_door(const Item *it, Entity *p, World *w, int x, int y, int z, Facing face, float hx, float hz) {
    const Block *door = block_or_null(XI(it)->arg);
    if (!door || face != FACE_UP) return -1;
    if (!replaceable_at(w, x, y, z)) y++;
    ItemStack *st = held();
    if (!can_edit_at(p, x, y, z, face) || !door->cls->can_place_at(door, w, x, y, z)) return -1;
    Facing f = facing_from_yaw(p->rotationYaw);
    int dx = FACE_DX[f], dz = FACE_DZ[f];
    int hinge = (dx < 0 && hz < 0.5f) || (dx > 0 && hz > 0.5f) || (dz < 0 && hx > 0.5f) || (dz > 0 && hx < 0.5f);
    place_door(w, x, y, z, f, door, hinge);
    play_place(w, door, x, y, z);
    shrink(st, 1);
    return 1;
}

static int top_solid_at(World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    return b->cls->is_top_solid(b, s);
}

static int use_bed(Entity *p, World *w, int x, int y, int z, Facing face) {
    const Block *bed = block_or_null(26);
    if (w->is_remote) return 1;
    if (face != FACE_UP || !bed) return -1;
    const Block *here = blk_at(w, x, y, z);
    int here_repl = here->cls->is_replaceable(here, w, x, y, z);
    if (!here_repl) y++;
    Facing f = HORIZONTAL[floor_i((double)(p->rotationYaw * 4.0f / 360.0f) + 0.5) & 3];
    int x2 = x + FACE_DX[f], z2 = z + FACE_DZ[f];
    ItemStack *st = held();
    if (!can_edit_at(p, x, y, z, face) || !can_edit_at(p, x2, y, z2, face)) return -1;
    const Block *other = blk_at(w, x2, y, z2);
    int other_repl = other->cls->is_replaceable(other, w, x2, y, z2);
    int ok1 = here_repl || world_is_air(w, x, y, z);
    int ok2 = other_repl || world_is_air(w, x2, y, z2);
    if (!(ok1 && ok2 && top_solid_at(w, x, y - 1, z) && top_solid_at(w, x2, y - 1, z2))) return -1;
    BState s = bs_with(bed->default_state, &PROP_OCCUPIED, 0);
    s = bs_with(s, &PROP_HFACING, (int)f - 2);
    world_set_state(w, x, y, z, bs_with(s, &PROP_BED_PART, 1), 10);
    world_set_state(w, x2, y, z2, bs_with(s, &PROP_BED_PART, 0), 10);
    {   /* ItemBed: playSound(null, ...) - see sound_at_all */
        int bs = (unsigned)bed->sound < (unsigned)SOUND_COUNT ? (int)bed->sound : SOUND_STONE;
        sound_at_all(w, x, y, z, SOUND_TYPES[bs].place, CAT_BLOCKS, (SOUND_TYPES[bs].volume + 1.0f) / 2.0f, SOUND_TYPES[bs].pitch * 0.8f);
    }
    tile_entity_apply_item(w, x2, y, z2, p, st, 0);
    tile_entity_apply_item(w, x, y, z, p, st, 0);
    world_notify_neighbors(w, x, y, z, here, 0);
    world_notify_neighbors(w, x2, y, z2, other, 0);
    placed_block(p, w, x, y, z, st);
    shrink(st, 1);
    return 1;
}

/* ItemSign / ItemBanner */
static int use_sign_like(Entity *p, World *w, int x, int y, int z, Facing face, int standing_id, int wall_id, int flags, int is_sign) {
    const Block *standing = block_or_null(standing_id), *wall = block_or_null(wall_id);
    if (!standing || !wall) return 0;
    const Block *b = blk_at(w, x, y, z);
    int repl = b->cls->is_replaceable(b, w, x, y, z);
    if (face == FACE_DOWN || (!b->material->solid && !repl) || (repl && face != FACE_UP)) return -1;
    x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face];
    ItemStack *st = held();
    if (!can_edit_at(p, x, y, z, face) || !standing->cls->can_place_at(standing, w, x, y, z)) return -1;
    if (w->is_remote) return 1;
    if (repl) y--;
    if (face == FACE_UP) {
        int rot = floor_i((double)((p->rotationYaw + 180.0f) * 16.0f / 360.0f) + 0.5) & 15;
        world_set_state(w, x, y, z, bs_with(standing->default_state, &PROP_ROTATION16, rot), flags);
    } else {
        world_set_state(w, x, y, z, bs_with(wall->default_state, &PROP_HFACING, (int)face - 2), flags);
    }
    int applied = tile_entity_apply_item(w, x, y, z, p, st, 0);
    if (is_sign && !applied) player_open_sign_editor(p, x, y, z);
    placed_block(p, w, x, y, z, st);
    shrink(st, 1);
    return 1;
}

void block_skull_check_wither_spawn(World *w, int x, int y, int z);   /* block_patterns.c */
static int use_skull(Entity *p, World *w, int x, int y, int z, Facing face) {
    const Block *skull = block_or_null(144);
    if (face == FACE_DOWN || !skull) return -1;
    const Block *b = blk_at(w, x, y, z);
    if (!b->cls->is_replaceable(b, w, x, y, z)) {
        if (!b->material->solid) return -1;
        x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face];
    }
    ItemStack *st = held();
    if (!can_edit_at(p, x, y, z, face) || !skull->cls->can_place_at(skull, w, x, y, z)) return -1;
    if (w->is_remote) return 1;
    world_set_state(w, x, y, z, bs_with(skull->default_state, &PROP_FACING, (int)face), 11);
    int rot = face == FACE_UP ? floor_i((double)(p->rotationYaw * 16.0f / 360.0f) + 0.5) & 15 : 0;
    tile_entity_apply_item(w, x, y, z, p, st, rot);
    block_skull_check_wither_spawn(w, x, y, z);
    placed_block(p, w, x, y, z, st);
    shrink(st, 1);
    return 1;
}

/* ------------------------------------------------------------------ farming / tools */
static int use_seeds(const Item *it, Entity *p, World *w, int x, int y, int z, Facing face, int flags) {
    const Block *crop = block_or_null(XI(it)->arg);
    if (!crop || face != FACE_UP || !can_edit_at(p, x, y + 1, z, face) || BS_ID(world_get_state(w, x, y, z)) != XI(it)->arg2 || !world_is_air(w, x, y + 1, z))
        return -1;
    world_set_state(w, x, y + 1, z, crop->default_state, flags);
    if (XI(it)->type == T_SEEDS) placed_block(p, w, x, y + 1, z, held());   /* ItemSeeds; ItemSeedFood has no trigger */
    shrink(held(), 1);
    return 1;
}

static void hoe_till(Entity *p, World *w, int x, int y, int z, BState s) {
    sound_at(w, x, y, z, "item.hoe.till", CAT_BLOCKS, 1.0f, 1.0f);
    if (!w->is_remote) {
        world_set_state(w, x, y, z, s, 11);
        stack_damage_item(held(), 1, p);
    }
}

static int use_hoe(Entity *p, World *w, int x, int y, int z, Facing face) {
    if (!can_edit_at(p, x + FACE_DX[face], y + FACE_DY[face], z + FACE_DZ[face], face)) return -1;
    /* ForgeEventFactory.onHoeUse: UseHoeEvent - cancelled is FAIL; ALLOW (the mod tilled it) wears the hoe, SUCCESS */
    int hook = mods_event_use_hoe(p, x, y, z, held());
    if (hook < 0) return -1;
    if (hook > 0) { stack_damage_item(held(), 1, p); return 1; }
    BState s = world_get_state(w, x, y, z);
    int id = BS_ID(s);
    const Block *farmland = block_or_null(60);
    if (face != FACE_DOWN && blk_material(world_get_state(w, x, y + 1, z)) == &MAT_AIR && farmland) {
        if (id == 2 || id == 208) { hoe_till(p, w, x, y, z, farmland->default_state); return 1; }
        if (id == 3) {
            int v = meta_of(s);
            if (v == 0) { hoe_till(p, w, x, y, z, farmland->default_state); return 1; }
            if (v == 1) { hoe_till(p, w, x, y, z, block_state_from_legacy(3, 0)); return 1; }
        }
    }
    return 0;
}

static int use_spade(Entity *p, World *w, int x, int y, int z, Facing face) {
    const Block *path = block_or_null(208);
    if (!can_edit_at(p, x + FACE_DX[face], y + FACE_DY[face], z + FACE_DZ[face], face)) return -1;
    if (face == FACE_DOWN || blk_material(world_get_state(w, x, y + 1, z)) != &MAT_AIR || BS_ID(world_get_state(w, x, y, z)) != 2 || !path)
        return 0;
    sound_at(w, x, y, z, "item.shovel.flatten", CAT_BLOCKS, 1.0f, 1.0f);
    if (!w->is_remote) {
        world_set_state(w, x, y, z, path->default_state, 11);
        stack_damage_item(held(), 1, p);
    }
    return 1;
}

/* fire placement; BlockFire.onBlockAdded's portal attempt is done up front via block_portal_try_create */
static void ignite(World *w, int x, int y, int z, int flags) {
    const Block *fire = block_or_null(51);
    if ((w->dimension == 0 || w->dimension == -1) && block_portal_try_create(w, x, y, z)) return;
    if (fire) world_set_state(w, x, y, z, fire->default_state, flags);
}

static int use_flint(Entity *p, World *w, int x, int y, int z, Facing face) {
    x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face];
    if (!can_edit_at(p, x, y, z, face)) return -1;
    if (blk_material(world_get_state(w, x, y, z)) == &MAT_AIR) {
        float pitch = jr_next_float(&w->rand) * 0.4f + 0.8f;
        sound_at(w, x, y, z, "item.flintandsteel.use", CAT_BLOCKS, 1.0f, pitch);
        ignite(w, x, y, z, 11);
    }
    placed_block(p, w, x, y, z, held());   /* whether or not fire was set */
    stack_damage_item(held(), 1, p);
    return 1;
}

static int use_fireball(Entity *p, World *w, int x, int y, int z, Facing face) {
    if (w->is_remote) return 1;
    x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face];
    if (!can_edit_at(p, x, y, z, face)) return -1;
    if (blk_material(world_get_state(w, x, y, z)) == &MAT_AIR) {
        float a = jr_next_float(&w->rand), b = jr_next_float(&w->rand);
        sound_at_all(w, x, y, z, "item.firecharge.use", CAT_BLOCKS, 1.0f, (a - b) * 0.2f + 1.0f);
        ignite(w, x, y, z, 3);
    }
    if (!entity_is_creative(p)) shrink(held(), 1);
    return 1;
}

static int use_redstone(Entity *p, World *w, int x, int y, int z, Facing face) {
    const Block *wire = block_or_null(55);
    if (!wire) return 0;
    if (!replaceable_at(w, x, y, z)) { x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face]; }
    if (!(can_edit_at(p, x, y, z, face) && may_place(w, blk_at(w, x, y, z), x, y, z, 0, face) && wire->cls->can_place_at(wire, w, x, y, z))) return -1;
    world_set_state(w, x, y, z, wire->default_state, 3);
    placed_block(p, w, x, y, z, held());
    shrink(held(), 1);
    return 1;
}

static int use_dye(Entity *p, World *w, int x, int y, int z, Facing face, float hx, float hy, float hz) {
    ItemStack *st = held();
    if (!can_edit_at(p, x + FACE_DX[face], y + FACE_DY[face], z + FACE_DZ[face], face)) return -1;
    int dd = (st->damage >= 0 && st->damage < 16) ? st->damage : 0;  /* EnumDyeColor.byDyeDamage */
    if (dd == 15) {  /* white: bone meal */
        /* Forge's ItemDye.applyBonemeal begins with BonemealEvent: cancelled, nothing; allowed, the meal is used */
        int ev = g_forge_bonemeal_hook ? g_forge_bonemeal_hook(w, p, x, y, z, 0) : 0;
        if (ev == 0) ev = mods_event_bonemeal(w, p, x, y, z, world_get_state(w, x, y, z));   /* the Lua mods' */
        if (ev < 0) return 0;
        if (ev > 0) {
            if (!w->is_remote) {
                shrink(st, 1);
                world_play_event(w, NULL, 2005, x, y, z, 0);
            }
            return 1;
        }
        if (block_try_bonemeal(w, x, y, z, &w->rand)) {
            if (!w->is_remote) {
                shrink(st, 1);
                world_play_event(w, NULL, 2005, x, y, z, 0);
            }
            return 1;
        }
        return 0;
    }
    if (dd == 3) {  /* brown: cocoa beans on jungle logs */
        BState s = world_get_state(w, x, y, z);
        const Block *cocoa = block_or_null(127);
        if (BS_ID(s) == 17 && (meta_of(s) & 3) == 3 && cocoa) {
            if (face == FACE_DOWN || face == FACE_UP) return -1;
            x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face];
            if (world_is_air(w, x, y, z)) {
                BState cs = cocoa->cls->state_for_placement(cocoa, w, x, y, z, face, hx, hy, hz, 0, p);
                world_set_state(w, x, y, z, cs, 10);
                if (!entity_is_creative(p)) shrink(st, 1);
                return 1;
            }
        }
        return -1;
    }
    return 0;
}

int block_end_portal_try_create(World *w, int x, int y, int z);   /* block_patterns.c: BlockPattern portalShape */
/* Item.itemRand: the static Random the items share (new Random(), seeded once) - never a World's */
static JRandom *item_rand(void) {
    static __thread JRandom r;   /* one per thread: Java's is safe to share, a JRandom is not */
    static __thread int seeded;
    if (!seeded) { jr_seed(&r, (int64_t)time(NULL) * 0x5DEECE66DLL + 11); seeded = 1; }
    return &r;
}
void world_update_comparator_output(World *w, int x, int y, int z, const Block *b);   /* blocks_redstone.c */

static int use_ender_eye(Entity *p, World *w, int x, int y, int z, Facing face) {
    BState s = world_get_state(w, x, y, z);
    ItemStack *st = held();
    if (!can_edit_at(p, x + FACE_DX[face], y + FACE_DY[face], z + FACE_DZ[face], face) || BS_ID(s) != 120 || (meta_of(s) & 4)) return -1;
    if (w->is_remote) return 1;
    world_set_state(w, x, y, z, block_state_from_legacy(120, meta_of(s) | 4), 2);
    world_update_comparator_output(w, x, y, z, bs_block(s));   /* World.updateComparatorOutputLevel */
    shrink(st, 1);
    /* the smoke comes from Item.itemRand and goes to World.spawnParticle - on this server world it shows nothing
     * (ServerWorldEventHandler), and the client returned SUCCESS above without making any */
    for (int i = 0; i < 16; i++) {
        double px = (float)x + (5.0f + jr_next_float(item_rand()) * 6.0f) / 16.0f;
        double py = (float)y + 0.8125f;
        double pz = (float)z + (5.0f + jr_next_float(item_rand()) * 6.0f) / 16.0f;
        world_spawn_particle(w, PARTICLE_SMOKE_NORMAL, px, py, pz, 0.0, 0.0, 0.0, 0);
    }
    sound_at_all(w, x, y, z, "block.end_portal_frame.fill", CAT_BLOCKS, 1.0f, 1.0f);
    block_end_portal_try_create(w, x, y, z);
    return 1;
}

/* ItemRecord.onItemUse: an empty jukebox takes the record (a copy of the stack), starts playing it (event 1010 with
 * the item id) and counts stat.recordPlayed; anything else passes. */
void jukebox_insert_record(World *w, int x, int y, int z, BState s, const ItemStack *record);   /* blocks_containers.c */
static int use_record(Entity *p, World *w, int x, int y, int z) {
    BState s = world_get_state(w, x, y, z);
    ItemStack *st = held();
    if (BS_ID(s) != 84 || bs_get(s, &PROP_HAS_RECORD) == 1) return 0;
    if (w->is_remote) return 1;
    int id = st->id;
    jukebox_insert_record(w, x, y, z, s, st);
    world_play_event(w, NULL, 1010, x, y, z, id);
    shrink(st, 1);
    if (p && p->player) stat_add(p->player, "stat.recordPlayed", 1);
    return 1;
}

/* ------------------------------------------------------------------ dispatch: onItemUse */
static int ic_on_item_use(const Item *it, Entity *p, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz) {
    /* a Forge item, its ItemBlocks included, is used by its own Item.onItemUse (the block's subtype, its facing,
     * its tile entity's data are the mod's to decide) */
    if (it->mod_handle > 0) return mods_item_use_on_block(it, p, w, x, y, z, hand, (int)face, hx, hy, hz);
    if (XI(it)->lua_use) {
        /* a Lua item of a kind (a hoe, a food) with its own on_use_block: the mod's override answers first, and a
         * PASS leaves it to the kind's own use, as a subclass's super.onItemUse would */
        int r = mods_item_use_on_block(it, p, w, x, y, z, hand, (int)face, hx, hy, hz);
        if (r != 0) return r;
    }
    switch (XI(it)->type) {
    case T_BLOCK: case T_MULTI: case T_CLOTH: case T_COLORED: case T_LEAVES: case T_PISTON: case T_ANVIL:
    case T_LILYPAD: case T_SHULKER:
        return use_itemblock(it, p, w, x, y, z, hand, face, hx, hy, hz);
    case T_SLAB: return use_slab(it, p, w, x, y, z, hand, face, hx, hy, hz);
    case T_SNOW: return use_snow(it, p, w, x, y, z, hand, face, hx, hy, hz);
    case T_BANNER: return use_sign_like(p, w, x, y, z, face, 176, 177, 3, 0);
    case T_SIGN: return use_sign_like(p, w, x, y, z, face, 63, 68, 11, 1);
    case T_SPECIAL: return use_special(it, p, w, x, y, z, hand, face, hx, hy, hz);
    case T_DOOR: return use_door(it, p, w, x, y, z, face, hx, hz);
    case T_BED: return use_bed(p, w, x, y, z, face);
    case T_SKULL: return use_skull(p, w, x, y, z, face);
    case T_SEEDS: return use_seeds(it, p, w, x, y, z, face, 3);
    case T_SEEDFOOD: return use_seeds(it, p, w, x, y, z, face, 11);
    case T_HOE: return use_hoe(p, w, x, y, z, face);
    case T_SPADE: return use_spade(p, w, x, y, z, face);
    case T_FLINT: return use_flint(p, w, x, y, z, face);
    case T_FIREBALL: return use_fireball(p, w, x, y, z, face);
    case T_REDSTONE: return use_redstone(p, w, x, y, z, face);
    case T_DYE: return use_dye(p, w, x, y, z, face, hx, hy, hz);
    case T_ENDEREYE: return use_ender_eye(p, w, x, y, z, face);
    case T_RECORD: return use_record(p, w, x, y, z);
    case T_MOD: return mods_item_use_on_block(it, p, w, x, y, z, hand, (int)face, hx, hy, hz);
    default: return 0;  /* PASS (minecart, painting, item frame, armor stand, end crystal, spawn egg, lead: stubbed) */
    }
}

int stack_use_on_block(ItemStack *s, Entity *player, World *w, int x, int y, int z, int hand, Facing face, float hx, float hy, float hz) {
    if (stack_empty(s)) return 0;
    const Item *it = item_by_id(s->id);
    if (!it) return 0;
    ItemStack *prev = g_use;
    Entity *prev_user = g_user;
    int creative = player && entity_is_creative(player);
    int count = s->count, damage = s->damage;
    g_use = s;
    g_user = player;
    int r = it->cls->on_item_use(it, player, w, x, y, z, hand, face, hx, hy, hz);
    g_use = prev;
    g_user = prev_user;
    if (creative) {  /* PlayerControllerMP.processRightClickBlock restores the stack in creative */
        s->count = count;
        s->damage = damage;
    } else if (s->count <= 0) {
        stack_free(s);
    }
    return r;
}

/* ------------------------------------------------------------------ onItemRightClick */
static void give_or_drop(World *w, Entity *p, ItemStack n) {
    if (!player_inventory_add(p, &n)) world_spawn_item(w, p->posX, p->posY, p->posZ, n);
}

static void replace_held(ItemStack *st, ItemStack n) {
    stack_free(st);
    *st = n;
}

/* ItemBucket.fillBucket / ItemGlassBottle.turnBottleIntoItem */
static void convert_held(World *w, Entity *p, ItemStack *st, ItemStack n, int respect_creative) {
    if (respect_creative && entity_is_creative(p)) { stack_free(&n); return; }
    shrink(st, 1);
    if (st->count <= 0) { replace_held(st, n); return; }
    give_or_drop(w, p, n);
}

static int liquid_source_at(World *w, int x, int y, int z, const Material *m) {
    BState s = world_get_state(w, x, y, z);
    return blk_material(s) == m && meta_of(s) == 0;
}

static int bucket_place(const Item *it, World *w, int x, int y, int z) {
    const Block *liquid = block_or_null(XI(it)->arg);
    if (!XI(it)->arg || !liquid) return 0;
    BState s = world_get_state(w, x, y, z);
    const Material *m = blk_material(s);
    int not_solid = !m->solid, repl = replaceable_at(w, x, y, z);
    if (!(world_is_air(w, x, y, z) || not_solid || repl)) return 0;
    if (w->dimension == -1 && XI(it)->arg == 8) {
        float a = jr_next_float(&w->rand), b = jr_next_float(&w->rand);
        sound_at(w, x, y, z, "block.fire.extinguish", CAT_BLOCKS, 0.5f, 2.6f + (a - b) * 0.8f);
        /* Math.random, not World.rand; both sides run this, and only the client's world draws the smoke */
        for (int i = 0; i < 8; i++) {
            double px = x + java_math_random(), py = y + java_math_random(), pz = z + java_math_random();
            world_spawn_particle(w, PARTICLE_SMOKE_LARGE, px, py, pz, 0.0, 0.0, 0.0, 0);
        }
    } else {
        if (!w->is_remote && (not_solid || repl) && !m->liquid) world_destroy_block(w, x, y, z, 1);
        sound_at(w, x, y, z, XI(it)->arg == 10 ? "item.bucket.empty_lava" : "item.bucket.empty", CAT_BLOCKS, 1.0f, 1.0f);
        world_set_state(w, x, y, z, liquid->default_state, 11);
    }
    return 1;
}

/* Forge's ForgeEventFactory.onBucketUse, which its ItemBucket.onItemRightClick begins with (FillBucketEvent: what a
 * mod - the universal bucket's own handler - does with a bucket); NULL without the Forge layer */
int (*g_forge_bucket_hook)(World *w, Entity *player, int hand, const ItemStack *held, int hit_type, int x, int y, int z,
                           int face, double hx, double hy, double hz, ItemStack *filled);

static int rc_bucket(const Item *it, World *w, Entity *p, int hand) {
    ItemStack *st = held();
    int empty = XI(it)->arg == 0;
    RayHit h = player_ray_trace_liquid(p, empty);
    if (g_forge_bucket_hook) {
        ItemStack filled = stack_make(0, 0, 0);
        switch (g_forge_bucket_hook(w, p, hand, st, h.type == HIT_BLOCK ? 1 : h.type == HIT_ENTITY ? 2 : 0, h.x, h.y, h.z,
                                    (int)h.face, h.hit.x, h.hit.y, h.hit.z, &filled)) {
        case 1: return -1;                                      /* cancelled: FAIL */
        case 2:                                                 /* ALLOW: the handler's filled bucket */
            convert_held(w, p, st, filled, 1);
            return 1;
        default: break;
        }
    }
    {
        /* the Lua mods' FillBucketEvent */
        ItemStack filled = stack_make(0, 0, 0);
        int r = mods_event_fill_bucket(p, st, h.type == HIT_BLOCK ? 1 : h.type == HIT_ENTITY ? 2 : 0, h.x, h.y, h.z, &filled);
        if (r < 0) return -1;
        if (r > 0) { convert_held(w, p, st, filled, 1); return 1; }
    }
    if (h.type != HIT_BLOCK) return 0;
    if (!world_border_allows(w, h.x, h.z)) return -1;          /* World.isBlockModifiable: FAIL */
    if (empty) {
        if (!can_edit_at(p, h.x + FACE_DX[h.face], h.y + FACE_DY[h.face], h.z + FACE_DZ[h.face], h.face)) return -1;
        if (liquid_source_at(w, h.x, h.y, h.z, &MAT_WATER)) {
            world_set_state(w, h.x, h.y, h.z, BS_AIR, 11);
            stat_use_item(p, it->id);   /* the empty bucket's use, before fillBucket */
            world_play_sound(w, p, p->posX, p->posY, p->posZ, "item.bucket.fill", CAT_PLAYERS, 1.0f, 1.0f);
            convert_held(w, p, st, stack_make(326, 1, 0), 1);
            return 1;
        }
        if (liquid_source_at(w, h.x, h.y, h.z, &MAT_LAVA)) {
            world_play_sound(w, p, p->posX, p->posY, p->posZ, "item.bucket.fill_lava", CAT_PLAYERS, 1.0f, 1.0f);
            world_set_state(w, h.x, h.y, h.z, BS_AIR, 11);
            stat_use_item(p, it->id);
            convert_held(w, p, st, stack_make(327, 1, 0), 1);
            return 1;
        }
        return -1;
    }
    int x = h.x, y = h.y, z = h.z;
    if (!(replaceable_at(w, x, y, z) && h.face == FACE_UP)) { x += FACE_DX[h.face]; y += FACE_DY[h.face]; z += FACE_DZ[h.face]; }
    if (!can_edit_at(p, x, y, z, h.face)) return -1;
    if (bucket_place(it, w, x, y, z)) {
        placed_block(p, w, x, y, z, st);
        stat_use_item(p, it->id);   /* the full bucket's use */
        if (!entity_is_creative(p)) replace_held(st, stack_make(325, 1, 0));
        return 1;
    }
    return -1;
}

static int rc_lilypad(const Item *it, World *w, Entity *p, int hand) {
    ItemStack *st = held();
    const Block *lily = block_or_null(111);
    RayHit h = player_ray_trace_liquid(p, 1);
    if (h.type != HIT_BLOCK) return 0;
    if (!world_border_allows(w, h.x, h.z) ||                    /* World.isBlockModifiable */
        !can_edit_at(p, h.x + FACE_DX[h.face], h.y + FACE_DY[h.face], h.z + FACE_DZ[h.face], h.face) || !lily) return -1;
    if (liquid_source_at(w, h.x, h.y, h.z, &MAT_WATER) && world_is_air(w, h.x, h.y + 1, h.z)) {
        world_set_state(w, h.x, h.y + 1, h.z, lily->default_state, 11);
        placed_block(p, w, h.x, h.y + 1, h.z, st);
        if (!entity_is_creative(p)) shrink(st, 1);
        stat_use_item(p, it->id);
        sound_at(w, h.x, h.y, h.z, "block.waterlily.place", CAT_BLOCKS, 1.0f, 1.0f);
        return 1;
    }
    return -1;
}

static int rc_bottle(World *w, Entity *p) {
    RayHit h = player_ray_trace_liquid(p, 1);
    if (h.type != HIT_BLOCK) return 0;
    if (!world_border_allows(w, h.x, h.z) ||                    /* World.isBlockModifiable: PASS */
        !can_edit_at(p, h.x + FACE_DX[h.face], h.y + FACE_DY[h.face], h.z + FACE_DZ[h.face], h.face)) return 0;
    if (blk_material(world_get_state(w, h.x, h.y, h.z)) != &MAT_WATER) return 0;
    world_play_sound(w, p, p->posX, p->posY, p->posZ, "item.bottle.fill", CAT_NEUTRAL, 1.0f, 1.0f);
    ItemStack n = stack_make(373, 1, 0);
    n.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_set_string(n.tag, "Potion", "minecraft:water");
    stat_use_item(p, 374);   /* ItemGlassBottle.turnBottleIntoItem counts the bottle's use */
    convert_held(w, p, held(), n, 0);
    return 1;
}

/* ItemBow.findAmmo: off hand, main hand, then inventory order (main 0..35, armor, off hand) */
static int is_arrow(const ItemStack *s) { return !stack_empty(s) && (s->id == 262 || s->id == 439 || s->id == 440); }
static int player_has_ammo(Player *pl) {
    if (is_arrow(&pl->offhand) || is_arrow(player_held(pl))) return 1;
    for (int i = 0; i < INV_MAIN; i++) if (is_arrow(&pl->main[i])) return 1;
    return 0;
}

/* ItemArmor / ItemElytra.onItemRightClick: equip into an empty armour slot (EntityLiving.getSlotForItemStack) */
static int rc_equip(const Item *it, Entity *p) {
    Player *pl = p->player;
    ItemStack *st = held();
    if (!pl || stack_empty(st)) return 0;
    int slot = it->kind == ITEM_ARMOR ? it->armor_slot : SLOT_CHEST;   /* elytra: CHEST */
    if (!stack_empty(&pl->armor[slot])) return -1;
    static const char *const SOUNDS[5] = {"item.armor.equip_leather", "item.armor.equip_chain", "item.armor.equip_iron",
                                          "item.armor.equip_gold", "item.armor.equip_diamond"};
    const char *snd = it->kind == ITEM_ARMOR ? SOUNDS[XI(it)->arg] : "item.armor.equip_elytra";   /* playEquipSound */
    world_play_sound(p->world, p, p->posX, p->posY, p->posZ, snd, CAT_PLAYERS, 1.0f, 1.0f);   /* playEquipSound: EntityPlayer.playSound(this) */
    pl->armor[slot] = stack_copy(st);
    st->count = 0;                                     /* itemStack.setCount(0), also in creative */
    return 1;
}

/* ItemCarrotOnAStick.onItemRightClick (server half; the client half returns PASS) */
static int rc_carrot_on_a_stick(Entity *p) {
    int pig_boost(Entity *e);   /* mobs_passive.c */
    ItemStack *st = held();
    Entity *r = p->riding;
    if (r && r->type && r->type->name && !strcmp(r->type->name, "minecraft:pig")) {
        const Item *it = item_by_id(st->id);
        if (it && it->max_damage - st->damage >= 7 && pig_boost(r)) {
            Nbt *tag = st->tag ? nbt_clone(st->tag) : NULL;
            stack_damage_item(st, 7, p);
            if (st->count <= 0) {                     /* worn out: a fishing rod keeping the tag */
                stack_free(st);
                *st = stack_make(346, 1, 0);
                st->tag = tag;
            } else {
                nbt_free(tag);
            }
            return 1;
        }
    }
    /* not boosting: the stick's use is counted (and PASS answered) - the boost itself counts nothing */
    if (!p->world->is_remote) stat_use_item(p, 398);
    return 0;
}

int crafting_recipe_exists(const char *name);          /* crafting.c: CraftingManager.getRecipe != null */
void adv_trigger_recipe_unlocked(struct Player *p, const char *recipe);   /* advancements.c */

/* ItemKnowledgeBook.onItemRightClick */
static int rc_knowledge_book(Entity *p) {
    ItemStack *st = held();
    Nbt *tag = st->tag ? nbt_clone(st->tag) : NULL;
    if (!entity_is_creative(p)) { stack_free(st); *st = stack_make(0, 0, 0); }   /* setHeldItem(EMPTY) */
    const Nbt *list = tag ? nbt_get(tag, "Recipes") : NULL;
    int r = -1;
    if (list && list->type == TAG_LIST) {
        r = 1;
        for (int i = 0; i < list->count && r > 0; i++) {
            const Nbt *s = list->children[i];
            const char *name = s->type == TAG_STRING && s->str ? s->str : "";
            if (!crafting_recipe_exists(name)) { log_warn("Invalid recipe: %s", name); r = -1; }
        }
        for (int i = 0; r > 0 && p->player && i < list->count; i++) adv_trigger_recipe_unlocked(p->player, list->children[i]->str);
        if (r > 0) stat_use_item(p, 453);   /* after unlockRecipes, on the server only (stat_use_item) */
    } else {
        log_warn("Tag not valid: knowledge book without Recipes");
    }
    nbt_free(tag);
    return r;
}

static int ic_right_click_impl(const Item *it, World *w, Entity *p, int hand) {
    if (it->mod_handle > 0) return mods_item_right_click(it, w, p, hand);
    if (XI(it)->lua_use) {
        int r = mods_item_right_click(it, w, p, hand);     /* a Lua item's on_use before its kind's (see above) */
        if (r != 0) return r;
    }
    int t = XI(it)->type;
    if (IS_FOOD(t)) {
        if (player_can_eat(p, XI(it)->always_edible)) { player_set_active_hand(p, hand); return 1; }
        return -1;
    }
    if (t == T_ARMOR || it->id == 443) return rc_equip(it, p);
    if (it->id == 398) return rc_carrot_on_a_stick(p);
    if (it->id == 453) return rc_knowledge_book(p);
    switch (t) {
    case T_BUCKET: return rc_bucket(it, w, p, hand);
    case T_LILYPAD: return rc_lilypad(it, w, p, hand);
    case T_BOTTLE: return rc_bottle(w, p);
    case T_BOW: {
        int ammo = entity_is_creative(p) || (p->player && player_has_ammo(p->player));
        /* ForgeEventFactory.onArrowNock: an ArrowNockEvent's action, when a listener set one, is the answer */
        int nock = mods_event_arrow_nock(p, held(), hand, ammo);
        if (nock > 0) { player_set_active_hand(p, hand); return 1; }
        if (nock < 0) return -1;
        if (ammo) { player_set_active_hand(p, hand); return 1; }
        return -1;
    }
    case T_SHIELD: case T_MILK: case T_POTION:
        player_set_active_hand(p, hand);
        return 1;
    case T_ENDEREYE: {
        int ender_eye_launch(World *w, Entity *player);   /* projectiles.c */
        RayHit h = player_ray_trace_liquid(p, 0);
        if (h.type == HIT_BLOCK && BS_ID(world_get_state(w, h.x, h.y, h.z)) == 120) return 0;
        player_set_active_hand(p, hand);
        /* locates the nearest stronghold and sends an EntityEnderEye towards it; only a launched eye counts */
        if (!w->is_remote && ender_eye_launch(w, p)) {
            if (!entity_is_creative(p)) shrink(held(), 1);
            stat_use_item(p, it->id);
        }
        return 1;
    }
    case T_MOD: return mods_item_right_click(it, w, p, hand);
    default: return item_extra_right_click(it, w, p, hand);
    }
}

/* player.c calls the class hook directly: bind the acting hand's stack so held() is the real stack. A call already
 * bound for this player (stack_use_right_click) keeps its stack; one bound for someone else is not theirs. */
static int ic_right_click(const Item *it, World *w, Entity *p, int hand) {
    if ((g_use && g_user == p) || !p || !p->player) return ic_right_click_impl(it, w, p, hand);
    ItemStack *prev = g_use;
    Entity *prev_user = g_user;
    g_use = hand ? &p->player->offhand : player_held(p->player);
    g_user = p;
    int r = ic_right_click_impl(it, w, p, hand);
    g_use = prev;
    g_user = prev_user;
    return r;
}

int stack_use_right_click(ItemStack *s, World *w, Entity *player, int hand) {
    if (stack_empty(s)) return 0;
    const Item *it = item_by_id(s->id);
    if (!it) return 0;
    ItemStack *prev = g_use;
    Entity *prev_user = g_user;
    g_use = s;
    g_user = player;
    int r = it->cls->on_item_right_click(it, w, player, hand);
    g_use = prev;
    g_user = prev_user;
    if (s->count <= 0) stack_free(s);
    return r;
}

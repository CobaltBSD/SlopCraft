/* gen_biome.h - biome table / colours (public, used by the renderer) and the internal world-generation API shared
 * by the gen_*.c files (noise generators, GenLayer stack, block/material tables, world access helpers).
 * Everything here is a port of Minecraft 1.12.2 net.minecraft.world.gen / net.minecraft.world.biome. */
#ifndef SC_GEN_BIOME_H
#define SC_GEN_BIOME_H

#include <stddef.h>   /* size_t: OpenBSD's <stdint.h> does not bring it in */
#include <stdint.h>
#include <string.h>   /* memcpy: java_round */
#include "mathx.h"
#include "gen.h"

/* ================================================================== public (renderer) API */
const char *gen_biome_name(int id);                 /* Biome.getBiomeName(), "" for unknown ids */
float gen_biome_temperature(int id);                /* Biome.getDefaultTemperature() */
float gen_biome_rainfall(int id);                   /* Biome.getRainfall() */
float gen_biome_temperature_at(int id, int x, int y, int z); /* Biome.getTemperature(BlockPos) */
int gen_biome_can_rain(int id);                     /* Biome.canRain() */
/* 256x256 RGBA images (textures/colormap/grass.png, foliage.png). Pointers are copied into internal ARGB buffers. */
void gen_biome_set_colormaps(const uint8_t *grass_rgba256, const uint8_t *foliage_rgba256);
int gen_biome_grass_color(int id, int x, int y, int z);   /* Biome.getGrassColorAtPos -> 0xRRGGBB */
int gen_biome_foliage_color(int id, int x, int y, int z); /* Biome.getFoliageColorAtPos -> 0xRRGGBB */
int gen_biome_water_color(int id);                        /* Biome.getWaterColor -> 0xRRGGBB */
/* A mod's biome (a Forge mod's, at the id Forge's registry gave it - never a vanilla one's): what the client and the
 * weather read of it - its name, climate and colours. grass/foliage -1 for the colour maps' colour at its climate,
 * else that colour everywhere (a biome that overrides getGrassColorAtPos with a constant). It is not a biome vanilla's
 * generator can pick; only a mod's own generator writes its id into chunks. */
void gen_biome_register_mod(int id, const char *name, float temperature, float rainfall, int water_color,
                            int grass, int foliage, int snow, int rain);
/* a mod biome's registry name ("twilightforest:fire_swamp"), and the id of the one with that name (-1 none) */
void gen_biome_set_mod_registry_name(int id, const char *registry_name);
int  gen_biome_mod_registry_name(int id, char *out, size_t n);   /* 0 when it has none */
int  gen_biome_sky_color(int id);   /* a Lua mod's biome's getSkyColorByTemp override (0xRRGGBB), -1 for vanilla's */
int  gen_biome_mod_by_registry_name(const char *registry_name);

/* ================================================================== internal API */
struct World;
struct Chunk;

/* ---- java.util.Random helpers (overflow-safe, identical results to Java) ---- */
static inline int32_t gr_int(JRandom *r, int32_t bound) {
    if ((bound & -bound) == bound) return (int32_t)(((int64_t)bound * (int64_t)jr_next(r, 31)) >> 31);
    int32_t bits, val;
    do {
        bits = jr_next(r, 31);
        val = bits % bound;
    } while ((int32_t)((uint32_t)bits - (uint32_t)val + (uint32_t)(bound - 1)) < 0);
    return val;
}
#define gr_next(r) jr_next_int(r)
#define gr_long(r) jr_next_long(r)
#define gr_float(r) jr_next_float(r)
#define gr_double(r) jr_next_double(r)
#define gr_bool(r) jr_next_bool(r)
static inline int64_t jl_mul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }
static inline int64_t jl_add(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
static inline int32_t ji_mul(int32_t a, int32_t b) { return (int32_t)((uint32_t)a * (uint32_t)b); }
static inline int32_t ji_add(int32_t a, int32_t b) { return (int32_t)((uint32_t)a + (uint32_t)b); }
static inline int32_t ji_shl(int32_t a, int s) { return (int32_t)((uint32_t)a << s); }
/* Java (int) cast of a double: saturating, NaN -> 0 */
static inline int32_t jd2i(double d) {
    if (d != d) return 0;
    if (d >= 2147483647.0) return 2147483647;
    if (d <= -2147483648.0) return (-2147483647 - 1);
    return (int32_t)d;
}
static inline int64_t jd2l(double d) {
    if (d != d) return 0;
    if (d >= 9223372036854775807.0) return INT64_MAX;
    if (d <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)d;
}
/* Math.round(double), JDK 8's: floor(a + 0.5) without the rounding of the addition (0.49999999999999994 is 0) */
static inline int64_t java_round(double a) {
    uint64_t bits;
    memcpy(&bits, &a, sizeof bits);
    int64_t biased_exp = (int64_t)((bits & 0x7FF0000000000000ULL) >> 52);
    int64_t shift = (53 - 2 + 1023) - biased_exp;   /* SIGNIFICAND_WIDTH - 2 + EXP_BIAS */
    if ((shift & -64) == 0) {
        int64_t r = (int64_t)((bits & 0x000FFFFFFFFFFFFFULL) | 0x0010000000000000ULL);
        if ((int64_t)bits < 0) r = -r;
        return ((r >> shift) + 1) >> 1;
    }
    return jd2l(a);
}
static inline int mh_floor(double d) { int i = jd2i(d); return d < (double)i ? i - 1 : i; }
static inline int mh_ceil(double d) { int i = jd2i(d); return d > (double)i ? i + 1 : i; }
static inline int64_t mh_lfloor(double d) { int64_t i = jd2l(d); return d < (double)i ? i - 1 : i; }
static inline double mh_clamped_lerp(double lo, double hi, double t) { return t < 0.0 ? lo : t > 1.0 ? hi : lo + (hi - lo) * t; }

/* ---- noise (gen_noise.c) ---- */
typedef struct { int p[512]; double xo, yo, zo; } NoiseImproved;
typedef struct { int count; NoiseImproved gen[16]; } NoiseOctaves;
typedef struct { int p[512]; double xo, yo, zo; } NoiseSimplex;
typedef struct { int count; NoiseSimplex gen[4]; } NoisePerlin;
void noise_improved_init(NoiseImproved *n, JRandom *r);
void noise_octaves_init(NoiseOctaves *o, JRandom *r, int octaves);
/* NoiseGeneratorOctaves.generateNoiseOctaves (3D); arr must hold xs*ys*zs doubles */
void noise_octaves_gen3(const NoiseOctaves *o, double *arr, int x, int y, int z, int xs, int ys, int zs, double sx, double sy, double sz);
/* 2D overload: generateNoiseOctaves(arr, x, z, xs, zs, sx, sz, exponent) */
void noise_octaves_gen2(const NoiseOctaves *o, double *arr, int x, int z, int xs, int zs, double sx, double sz);
void noise_simplex_init(NoiseSimplex *n, JRandom *r);
double noise_simplex_value(const NoiseSimplex *n, double x, double y);
void noise_perlin_init(NoisePerlin *p, JRandom *r, int levels);
double noise_perlin_value(const NoisePerlin *p, double x, double z);
/* NoiseGeneratorPerlin.getRegion(arr, x, z, w, h, sx, sz, d5[, d6 = 0.5]) */
void noise_perlin_region(const NoisePerlin *p, double *arr, double x, double z, int w, int h, double sx, double sz, double d5, double d6);

/* ---- biomes (gen_biome.c) ---- */
enum {
    BIOME_OCEAN = 0, BIOME_PLAINS = 1, BIOME_DESERT = 2, BIOME_EXTREME_HILLS = 3, BIOME_FOREST = 4, BIOME_TAIGA = 5,
    BIOME_SWAMPLAND = 6, BIOME_RIVER = 7, BIOME_HELL = 8, BIOME_SKY = 9, BIOME_FROZEN_OCEAN = 10, BIOME_FROZEN_RIVER = 11,
    BIOME_ICE_PLAINS = 12, BIOME_ICE_MOUNTAINS = 13, BIOME_MUSHROOM_ISLAND = 14, BIOME_MUSHROOM_ISLAND_SHORE = 15,
    BIOME_BEACH = 16, BIOME_DESERT_HILLS = 17, BIOME_FOREST_HILLS = 18, BIOME_TAIGA_HILLS = 19,
    BIOME_EXTREME_HILLS_EDGE = 20, BIOME_JUNGLE = 21, BIOME_JUNGLE_HILLS = 22, BIOME_JUNGLE_EDGE = 23,
    BIOME_DEEP_OCEAN = 24, BIOME_STONE_BEACH = 25, BIOME_COLD_BEACH = 26, BIOME_BIRCH_FOREST = 27,
    BIOME_BIRCH_FOREST_HILLS = 28, BIOME_ROOFED_FOREST = 29, BIOME_COLD_TAIGA = 30, BIOME_COLD_TAIGA_HILLS = 31,
    BIOME_REDWOOD_TAIGA = 32, BIOME_REDWOOD_TAIGA_HILLS = 33, BIOME_EXTREME_HILLS_WITH_TREES = 34, BIOME_SAVANNA = 35,
    BIOME_SAVANNA_PLATEAU = 36, BIOME_MESA = 37, BIOME_MESA_ROCK = 38, BIOME_MESA_CLEAR_ROCK = 39, BIOME_VOID = 127,
    BIOME_MUTATED_PLAINS = 129, BIOME_MUTATED_DESERT = 130, BIOME_MUTATED_EXTREME_HILLS = 131, BIOME_MUTATED_FOREST = 132,
    BIOME_MUTATED_TAIGA = 133, BIOME_MUTATED_SWAMPLAND = 134, BIOME_MUTATED_ICE_FLATS = 140, BIOME_MUTATED_JUNGLE = 149,
    BIOME_MUTATED_JUNGLE_EDGE = 151, BIOME_MUTATED_BIRCH_FOREST = 155, BIOME_MUTATED_BIRCH_FOREST_HILLS = 156,
    BIOME_MUTATED_ROOFED_FOREST = 157, BIOME_MUTATED_TAIGA_COLD = 158, BIOME_MUTATED_REDWOOD_TAIGA = 160,
    BIOME_MUTATED_REDWOOD_TAIGA_HILLS = 161, BIOME_MUTATED_EXTREME_HILLS_WITH_TREES = 162, BIOME_MUTATED_SAVANNA = 163,
    BIOME_MUTATED_SAVANNA_ROCK = 164, BIOME_MUTATED_MESA = 165, BIOME_MUTATED_MESA_ROCK = 166,
    BIOME_MUTATED_MESA_CLEAR_ROCK = 167
};
/* Java classes (Biome.getBiomeClass()) */
typedef enum {
    BC_NONE, BC_OCEAN, BC_PLAINS, BC_DESERT, BC_HILLS, BC_FOREST, BC_TAIGA, BC_SWAMP, BC_RIVER, BC_HELL, BC_END,
    BC_SNOW, BC_MUSHROOM, BC_BEACH, BC_JUNGLE, BC_STONE_BEACH, BC_SAVANNA, BC_SAVANNA_MUTATED, BC_MESA, BC_VOID
} BiomeClass;
enum { TEMP_OCEAN, TEMP_COLD, TEMP_MEDIUM, TEMP_WARM };

typedef struct GenBiome {
    int valid;
    const char *name, *reg_name;
    float base_height, height_variation, temperature, rainfall;
    int water_color;
    uint8_t snow, rain;
    int16_t mutation_base;          /* base biome id for mutations, -1 otherwise */
    int16_t mutation;               /* mutated biome id whose base is this, -1 if none */
    BiomeClass cls;
    int subtype;                    /* class-specific: hills/forest/taiga type, plains sunflowers, jungle edge, snow superIcy,
                                     * mesa: bit0 bryce, bit1 forest */
    uint16_t top_block, filler_block; /* legacy (id<<4|meta), as the (mutable) Java fields */
    /* BiomeDecorator fields */
    int waterlily, trees, flowers, grass, dead_bush, mushrooms, reeds, cacti, gravel_patches, sand_patches, clay, big_mushrooms;
    float extra_tree_chance;
    /* a Lua mod's biome (gen_biome_add): a class of its own that extends cls, so Biome.isEqualTo matches it alone; its
     * getGrassColorAtPos / getFoliageColorAtPos when it overrides them (-1: the colour maps') */
    uint8_t lua;
    int grass_color, foliage_color;
    int sky_color;                  /* getSkyColorByTemp's answer, -1: vanilla's from the temperature */
} GenBiome;

extern GenBiome gen_biomes[256];
void gen_biomes_init(void);        /* idempotent */
/* A Lua mod's biome (mods_reg.c): one of the engine's generators' biomes like vanilla's, at an id vanilla leaves free,
 * of the vanilla class named by base ("plains", "forest", "birch_forest", "taiga", "mega_taiga", "swamp", "desert",
 * "hills", "snow", "jungle", "savanna", "mesa", "beach", ...; "" for Biome itself) with that class's decorator and
 * top blocks, which the caller then overrides with what the mod's BiomeProperties and decorator say. NULL for an
 * id taken or a base no class has. *spawn_base: the vanilla biome whose spawn lists the class starts from. */
GenBiome *gen_biome_add(int id, const char *reg_name, const char *name, const char *base, int *spawn_base);
void gen_biome_remove(int id);     /* mods_shutdown */
void gen_biome_relink(void);       /* Biome.MUTATION_TO_BASE_ID_MAP again, once the mods' mutations are set */
/* Forge's BiomeManager. The overworld's GenLayerBiome draws from these lists, one per BiomeType, Forge's own vanilla
 * entries first (WARM: forest, roofed forest, extreme hills, plains, birch forest, swamp, each 10; COOL: forest,
 * extreme hills, taiga, plains; ICY: ice plains 30, cold taiga 10; DESERT: none, GenLayerBiome adding desert 30,
 * savanna 20, plains 10 after them). A list nobody changed draws as vanilla's array does (nextInt(total / 10) * 10
 * over the same order), one a mod changed draws nextInt(total) - Forge's isTypeListModded. */
enum { BMT_DESERT, BMT_WARM, BMT_COOL, BMT_ICY, BMT_COUNT };
void biome_manager_add(int type, int biome, int weight);          /* addBiome(type, new BiomeEntry(biome, weight)) */
int  biome_manager_remove(int type, int biome);                   /* removeBiome of that biome's entry; 0: none */
int  biome_manager_count(int type);                               /* getBiomes(type).size() */
int  biome_manager_at(int type, int i, int *weight);              /* its i-th biome id */
int  biome_manager_modded(int type);                              /* isTypeListModded */
/* addSpawnBiome / removeSpawnBiome (BiomeProvider.allowedBiomes, where a world's spawn is looked for),
 * addVillageBiome / removeVillageBiome (MapGenVillage.VILLAGE_SPAWN_BIOMES), addStrongholdBiome /
 * removeStrongholdBiome (MapGenStronghold's list: every biome above sea level unless black-listed), and
 * oceanBiomes (GenLayer.isBiomeOceanic) */
void biome_manager_spawn(int biome, int allow);
int  biome_manager_spawn_allowed(int biome);
void biome_manager_village(int biome, int allow);
int  biome_manager_village_allowed(int biome);
void biome_manager_stronghold(int biome, int allow);
int  biome_manager_stronghold_allowed(int biome);                 /* -1: no word, vanilla's own test stands */
void biome_manager_ocean(int biome);
/* the lists themselves (vanilla's, then what mods added, less what they removed), for the searches that take one */
int  biome_manager_spawn_list(int *out, int max);
int  biome_manager_village_list(int *out, int max);
void biome_manager_reset(void);                                   /* mods_shutdown: Forge's defaults again */
/* a Lua mod's biome's own Biome.decorate (after its class's, drawing from the decorator's Random) and
 * getRandomTreeFeature (*kind a feature_tree kind): 0 when it has none (mods_reg.c; NULL without the mod layer) */
extern int (*g_gen_biome_decorate_hook)(struct World *w, JRandom *rand, int biome, int bx, int bz);
extern int (*g_gen_biome_tree_hook)(int biome, JRandom *rand, int *kind);
static inline int biome_valid(int id) { return id >= 0 && id < 256 && gen_biomes[id].valid; }
static inline GenBiome *biome_get(int id) { return biome_valid(id) ? &gen_biomes[id] : 0; }
int gen_biome_is_mod(int id);                          /* a biome a mod registered (gen_biome_register_mod) */
int gw_biome_any(struct World *w, int x, int z);       /* gw_biome, a mod's biome included (World.getBiome for a mod) */
int biome_temp_category(int id);
int biome_is_oceanic(int id);                         /* GenLayer.isBiomeOceanic (Forge: BiomeManager.oceanBiomes) */
int biome_equal_or_mesa_plateau(int a, int b);        /* GenLayer.biomesEqualOrMesaPlateau */
float biome_temperature_pos(int id, int x, int y, int z);
double biome_grass_noise(double x, double z);         /* Biome.GRASS_COLOR_NOISE.getValue */

/* ChunkPrimer: legacy ids, index x<<12 | z<<8 | y */
typedef struct { uint16_t data[65536]; } Primer;
static inline uint16_t primer_get(const Primer *p, int x, int y, int z) { return p->data[(x << 12) | (z << 8) | y]; }
static inline void primer_set(Primer *p, int x, int y, int z, uint16_t v) { p->data[(x << 12) | (z << 8) | y] = v; }

/* Biome.genTerrainBlocks (mutates the biome's top/filler like Java). */
void biome_gen_terrain_blocks(ChunkGenerator *g, int id, int64_t world_seed, int sea_level, JRandom *rand, Primer *p, int x, int z, double noise);
void biome_surface_init(ChunkGenerator *g);   /* fill g->surf from the registry defaults (gen_create) */
void biome_surface_free(ChunkGenerator *g);   /* release g->mesa (gen_destroy) */

/* ---- GenLayer stack (gen_layer.c) ---- */
typedef struct LayerStack LayerStack;
/* world_type: 0 default, 1 largeBiomes, 2 amplified (== default), 3 customized, 4 default_1_1 */
LayerStack *layers_create(int64_t seed, int world_type, int biome_size, int river_size, int fixed_biome);
void layers_destroy(LayerStack *s);
/* genBiomes (1:4 resolution) and biomeIndexLayer (voronoi, 1:1) */
void layers_get_gen(LayerStack *s, int x, int z, int w, int h, int *out);
void layers_get_index(LayerStack *s, int x, int z, int w, int h, int *out);
int layers_biome_at(LayerStack *s, int x, int z);  /* BiomeCache semantics */

/* ---- legacy block ids / materials (gen_biome.c) ---- */
enum {
    B_AIR = 0, B_STONE = 1, B_GRASS = 2, B_DIRT = 3, B_COBBLESTONE = 4, B_PLANKS = 5, B_SAPLING = 6, B_BEDROCK = 7,
    B_FLOWING_WATER = 8, B_WATER = 9, B_FLOWING_LAVA = 10, B_LAVA = 11, B_SAND = 12, B_GRAVEL = 13, B_GOLD_ORE = 14,
    B_IRON_ORE = 15, B_COAL_ORE = 16, B_LOG = 17, B_LEAVES = 18, B_SPONGE = 19, B_GLASS = 20, B_LAPIS_ORE = 21,
    B_SANDSTONE = 24, B_BED = 26, B_GOLDEN_RAIL = 27, B_WEB = 30, B_TALLGRASS = 31, B_DEADBUSH = 32, B_WOOL = 35,
    B_YELLOW_FLOWER = 37, B_RED_FLOWER = 38, B_BROWN_MUSHROOM = 39, B_RED_MUSHROOM = 40, B_DOUBLE_STONE_SLAB = 43,
    B_STONE_SLAB = 44, B_BRICK_BLOCK = 45, B_BOOKSHELF = 47, B_MOSSY_COBBLESTONE = 48, B_OBSIDIAN = 49, B_TORCH = 50,
    B_FIRE = 51, B_MOB_SPAWNER = 52, B_OAK_STAIRS = 53, B_CHEST = 54, B_REDSTONE_WIRE = 55, B_DIAMOND_ORE = 56,
    B_CRAFTING_TABLE = 58, B_WHEAT = 59, B_FARMLAND = 60, B_FURNACE = 61, B_LIT_FURNACE = 62, B_STANDING_SIGN = 63,
    B_WOODEN_DOOR = 64, B_LADDER = 65, B_RAIL = 66, B_STONE_STAIRS = 67, B_WALL_SIGN = 68, B_LEVER = 69,
    B_STONE_PRESSURE_PLATE = 70, B_IRON_DOOR = 71, B_WOODEN_PRESSURE_PLATE = 72, B_REDSTONE_ORE = 73,
    B_REDSTONE_TORCH = 76, B_STONE_BUTTON = 77, B_SNOW_LAYER = 78, B_ICE = 79, B_SNOW = 80, B_CACTUS = 81, B_CLAY = 82,
    B_REEDS = 83, B_FENCE = 85, B_PUMPKIN = 86, B_NETHERRACK = 87, B_SOUL_SAND = 88, B_GLOWSTONE = 89, B_PORTAL = 90,
    B_LIT_PUMPKIN = 91, B_STAINED_GLASS = 95, B_TRAPDOOR = 96, B_MONSTER_EGG = 97, B_STONEBRICK = 98,
    B_BROWN_MUSHROOM_BLOCK = 99, B_RED_MUSHROOM_BLOCK = 100, B_IRON_BARS = 101, B_GLASS_PANE = 102, B_MELON_BLOCK = 103,
    B_PUMPKIN_STEM = 104, B_MELON_STEM = 105, B_VINE = 106, B_FENCE_GATE = 107, B_BRICK_STAIRS = 108,
    B_STONE_BRICK_STAIRS = 109, B_MYCELIUM = 110, B_WATERLILY = 111, B_NETHER_BRICK = 112, B_NETHER_BRICK_FENCE = 113,
    B_NETHER_BRICK_STAIRS = 114, B_NETHER_WART = 115, B_BREWING_STAND = 117, B_CAULDRON = 118, B_END_PORTAL = 119,
    B_END_PORTAL_FRAME = 120, B_END_STONE = 121, B_DRAGON_EGG = 122, B_WOODEN_SLAB = 126, B_COCOA = 127,
    B_SANDSTONE_STAIRS = 128, B_EMERALD_ORE = 129, B_TRIPWIRE_HOOK = 131, B_TRIPWIRE = 132, B_SPRUCE_STAIRS = 134,
    B_BIRCH_STAIRS = 135, B_JUNGLE_STAIRS = 136, B_BEACON = 138, B_COBBLESTONE_WALL = 139, B_FLOWER_POT = 140,
    B_CARROTS = 141, B_POTATOES = 142, B_SKULL = 144, B_QUARTZ_ORE = 153, B_HOPPER = 154, B_QUARTZ_BLOCK = 155,
    B_STAINED_HARDENED_CLAY = 159, B_LEAVES2 = 161, B_LOG2 = 162, B_ACACIA_STAIRS = 163, B_DARK_OAK_STAIRS = 164,
    B_BARRIER = 166, B_PRISMARINE = 168, B_SEA_LANTERN = 169, B_HAY_BLOCK = 170, B_CARPET = 171,
    B_HARDENED_CLAY = 172, B_COAL_BLOCK = 173, B_PACKED_ICE = 174, B_DOUBLE_PLANT = 175, B_RED_SANDSTONE = 179,
    B_SPRUCE_FENCE = 188, B_BIRCH_FENCE = 189, B_JUNGLE_FENCE = 190, B_DARK_OAK_FENCE = 191, B_ACACIA_FENCE = 192,
    B_SPRUCE_DOOR = 193, B_BIRCH_DOOR = 194, B_JUNGLE_DOOR = 195, B_ACACIA_DOOR = 196, B_DARK_OAK_DOOR = 197,
    B_END_ROD = 198, B_CHORUS_PLANT = 199, B_CHORUS_FLOWER = 200, B_PURPUR_BLOCK = 201, B_PURPUR_PILLAR = 202,
    B_PURPUR_STAIRS = 203, B_PURPUR_DOUBLE_SLAB = 204, B_PURPUR_SLAB = 205, B_END_BRICKS = 206, B_GRASS_PATH = 208,
    B_END_GATEWAY = 209, B_MAGMA = 213, B_BONE_BLOCK = 216, B_STRUCTURE_VOID = 217, B_CONCRETE = 251
};
#define LEG(id, meta) ((uint16_t)(((id) << 4) | ((meta) & 15)))
#define LEG_ID(v) ((int)((v) >> 4))
#define LEG_META(v) ((int)((v) & 15))

typedef enum {
    M_AIR, M_GRASS, M_GROUND, M_WOOD, M_ROCK, M_IRON, M_ANVIL, M_WATER, M_LAVA, M_LEAVES, M_PLANTS, M_VINE, M_SPONGE,
    M_CLOTH, M_FIRE, M_SAND, M_CIRCUITS, M_CARPET, M_GLASS, M_REDSTONE_LIGHT, M_TNT, M_CORAL, M_ICE, M_PACKED_ICE,
    M_SNOW, M_CRAFTED_SNOW, M_CACTUS, M_CLAY, M_GOURD, M_DRAGON_EGG, M_PORTAL, M_CAKE, M_WEB, M_PISTON, M_BARRIER,
    M_STRUCTURE_VOID
} GenMaterial;
GenMaterial gen_material(int id);
int gen_mat_solid(GenMaterial m);            /* Material.isSolid */
int gen_mat_liquid(GenMaterial m);           /* Material.isLiquid */
int gen_mat_blocks_movement(GenMaterial m);  /* Material.blocksMovement */
int gen_mat_replaceable(GenMaterial m);      /* Material.isReplaceable */
int gen_mat_opaque(GenMaterial m);           /* Material.isOpaque (not translucent) */
int gen_light_opacity(int id);               /* Block.getLightOpacity */
int gen_light_value(int id);                 /* Block.getLightValue */
int gen_full_block(int id);                  /* IBlockState.isFullBlock (Block.fullBlock) */
int gen_is_full_cube(int id, int meta);      /* Block.isFullCube / isNormalCube approximation */
int gen_face_up_solid(int id, int meta);     /* getBlockFaceShape(UP) == SOLID */
int gen_is_wood(int id);                     /* Forge's Block.isWood of a mod's block (vanilla logs: by id) */

/* ---- world access used during population (gen.c) ---- */
uint16_t gw_get(struct World *w, int x, int y, int z);               /* loads/generates the chunk like World.getBlockState */
void gw_set(struct World *w, int x, int y, int z, uint16_t v, int flags);
static inline int gw_id(struct World *w, int x, int y, int z) { return LEG_ID(gw_get(w, x, y, z)); }
static inline GenMaterial gw_mat(struct World *w, int x, int y, int z) { return gen_material(LEG_ID(gw_get(w, x, y, z))); }
static inline int gw_is_air(struct World *w, int x, int y, int z) { return gw_id(w, x, y, z) == 0; }
int gw_height(struct World *w, int x, int z);                         /* World.getHeight */
/* TileEntityLockableLoot.setLootTable on the chest/dispenser at x,y,z (no-op for other blocks; seed already drawn) */
void gw_set_loot_table(struct World *w, int x, int y, int z, const char *table, int64_t seed);

int  gw_has_tile(struct World *w, int x, int y, int z);
/* replaces the tile entity compound at x,y,z with a copy of data (x/y/z rewritten) */
void gw_set_tile_nbt(struct World *w, int x, int y, int z, const struct Nbt *data);
/* MobSpawnerBaseLogic.setEntityId on the spawner at x,y,z ("minecraft:skeleton", ...) */
void gw_set_spawner_entity(struct World *w, int x, int y, int z, const char *entity);
/* world.spawnEntity for structure mobs ("villager", "witch", "elder_guardian", ...; profession -1 = keep) */
void gw_spawn_structure_mob(struct World *w, const char *name, double x, double y, double z, int profession);
/* world.spawnEntity for an entity described by its save compound (takes ownership of tag) */
void gw_spawn_entity_nbt(struct World *w, struct Nbt *tag);
void gw_spawn_template_entity(struct World *w, struct Nbt *tag, float yaw);   /* Template.addEntitiesToWorld */
int gw_top_solid_or_liquid(struct World *w, int x, int z);            /* World.getTopSolidOrLiquidBlock */
int gw_precipitation_height(struct World *w, int x, int z);           /* World.getPrecipitationHeight */
int gw_light_block(struct World *w, int x, int y, int z);
int gw_light_sky(struct World *w, int x, int y, int z);
int gw_light(struct World *w, int x, int y, int z);                   /* World.getLight(pos) */
int gw_biome(struct World *w, int x, int z);                          /* World.getBiome */
int gw_can_block_freeze(struct World *w, int x, int y, int z, int no_water_adj);
int gw_can_snow_at(struct World *w, int x, int y, int z, int check_light);
int gw_is_area_loaded(struct World *w, int x0, int y0, int z0, int x1, int y1, int z1);
/* World.immediateBlockTick for liquids placed by WorldGenLiquids / hell springs (scheduledUpdatesAreImmediate) */
void gw_immediate_liquid_tick(struct World *w, int x, int y, int z, int block_id, JRandom *rand);

/* ---- generator ---- */
typedef struct GenSettings {
    float coordinateScale, heightScale, upperLimitScale, lowerLimitScale, depthNoiseScaleX, depthNoiseScaleZ,
          depthNoiseScaleExponent, mainNoiseScaleX, mainNoiseScaleY, mainNoiseScaleZ, baseSize, stretchY,
          biomeDepthWeight, biomeDepthOffset, biomeScaleWeight, biomeScaleOffset;
    int seaLevel;
    int useCaves, useDungeons, dungeonChance, useStrongholds, useVillages, useMineShafts, useTemples, useMonuments,
        useMansions, useRavines, useWaterLakes, waterLakeChance, useLavaLakes, lavaLakeChance, useLavaOceans;
    int fixedBiome, biomeSize, riverSize;
    int dirtSize, dirtCount, dirtMinHeight, dirtMaxHeight;
    int gravelSize, gravelCount, gravelMinHeight, gravelMaxHeight;
    int graniteSize, graniteCount, graniteMinHeight, graniteMaxHeight;
    int dioriteSize, dioriteCount, dioriteMinHeight, dioriteMaxHeight;
    int andesiteSize, andesiteCount, andesiteMinHeight, andesiteMaxHeight;
    int coalSize, coalCount, coalMinHeight, coalMaxHeight;
    int ironSize, ironCount, ironMinHeight, ironMaxHeight;
    int goldSize, goldCount, goldMinHeight, goldMaxHeight;
    int redstoneSize, redstoneCount, redstoneMinHeight, redstoneMaxHeight;
    int diamondSize, diamondCount, diamondMinHeight, diamondMaxHeight;
    int lapisSize, lapisCount, lapisCenterHeight, lapisSpread;
} GenSettings;
void gen_settings_defaults(GenSettings *s);
/* ChunkGeneratorSettings.Factory.jsonToFactory (defaults on empty / invalid JSON). Returns 1 if a JSON object was parsed. */
int gen_settings_parse(GenSettings *s, const char *json);

enum { GEN_OVERWORLD, GEN_FLAT, GEN_HELL, GEN_END, GEN_DEBUG, GEN_MOD };
enum { WT_DEFAULT = 0, WT_LARGE_BIOMES = 1, WT_AMPLIFIED = 2, WT_CUSTOMIZED = 3, WT_DEFAULT_1_1 = 4, WT_FLAT = 5, WT_DEBUG = 6 };

typedef struct FlatGen FlatGen;
typedef struct HellGen HellGen;
typedef struct EndGen EndGen;
typedef struct StructGen StructGen;

/* Biome.topBlock / Biome.fillerBlock are instance fields that genTerrainBlocks writes (BiomeHills, BiomeTaiga,
 * BiomeSavanna) and that MapGenCaves.digBlock / the decorators read back afterwards - so the write has to stay
 * visible, but it must not be shared between generators. Each ChunkGenerator carries its own copy of the two
 * mutable fields, seeded from the registry defaults; the global gen_biomes table is now read-only at run time.
 * BiomeMesa's lazily built bands and pillar noise (mesa[]) move here for the same reason: they are Java instance
 * fields whose rebuild deliberately depends on the PREVIOUS worldSeed the instance saw. */
typedef struct { uint16_t top, filler; } BiomeSurface;
typedef struct MesaState MesaState;
typedef struct GenPool GenPool;

struct ChunkGenerator {
    int kind, world_type, dimension, map_features;
    int64_t seed;
    char *options;
    int sea_level;                 /* World.getSeaLevel() */
    GenSettings settings;          /* ChunkGeneratorOverworld.settings */
    GenSettings deco_settings;     /* BiomeDecorator.chunkProviderSettings (from WorldInfo.generatorOptions) */
    LayerStack *layers;            /* BiomeProvider (NULL when single_biome >= 0) */
    int single_biome;              /* BiomeProviderSingle */
    JRandom rand;                  /* the generator's shared Random (reseeded by generateChunk and populate) */
    NoiseOctaves min_limit, max_limit, main_noise, scale_noise, depth_noise, forest_noise;
    NoisePerlin surface_noise;
    float biome_weights[25];
    FlatGen *flat;
    HellGen *hell;
    EndGen *end;
    StructGen *structs;
    int spawn_x, spawn_y, spawn_z;  /* World.getSpawnPoint (used by the void biome decorator) */
    BiomeSurface surf[256];         /* per-instance Biome.topBlock / fillerBlock (see above) */
    MesaState *mesa[256];           /* per-instance BiomeMesa state, allocated on first use of that biome */
    char *mod_generator;            /* GEN_MOD: the mod generator's name (mods.h, MOD_GEN_CUSTOM) */
    /* gen_pool.c: terrain generated ahead on worker threads, each with an instance made from the same arguments */
    char *create_name;              /* gen_create's generator_name and dimension, for those instances */
    int create_dimension;
    GenPool *pool;                  /* NULL until the first gen_prefetch */
    int pool_failed;                /* no workers (SC_GEN_WORKERS=0, one core, a generator the pool cannot run) */
    int track_surf;                 /* a worker's instance: record which surf[] entries generation writes */
    int pool_has_sky;               /* the World's sky light, for gen_pool_light_fn */
    uint8_t surf_touched[256];
    struct World *world;            /* the server world it generates, once it has generated for one (Forge's events) */
    /* InitMapGenEvent (gen.c gen_map_gens): the map generators a Forge handler replaced (1 << MT_*), asked once */
    unsigned java_map_gens;
    int map_gens_asked;
};

/* ---- Forge's terrain events (gen.c; the Forge layer, forge_ext.c, posts them) ----
 * Forge 1.12.2 patches vanilla's generators to post these at fixed points, and a handler may deny a feature, draw
 * from the generator's Random, change the primer or replace a map generator. The engine's generators post them at
 * the same points. g_gen_event_mask says which have a handler at all (it is refreshed when a chunk is generated or
 * populated); without the Forge layer, or with no handler, an event point costs one test and nothing else. */
enum { GEV_POP_PRE, GEV_POP_POST, GEV_POPULATE, GEV_DEC_PRE, GEV_DEC_POST, GEV_DECORATE, GEV_ORE_PRE, GEV_ORE_POST,
       GEV_ORE, GEV_REPLACE_BIOME_BLOCKS, GEV_INIT_NOISE_FIELD, GEV_SAPLING, GEV_INIT_MAPGEN, GEV_GRASS_COLOR,
       GEV_FOLIAGE_COLOR, GEV_WATER_COLOR };
/* PopulateChunkEvent.Populate.EventType, DecorateBiomeEvent.Decorate.EventType, OreGenEvent.GenerateMinable.EventType
 * and InitMapGenEvent.EventType, by ordinal */
enum { EVP_DUNGEON, EVP_FIRE, EVP_GLOWSTONE, EVP_ICE, EVP_LAKE, EVP_LAVA, EVP_NETHER_LAVA, EVP_NETHER_LAVA2, EVP_NETHER_MAGMA,
       EVP_ANIMALS };
enum { EVD_BIG_SHROOM, EVD_CACTUS, EVD_CLAY, EVD_DEAD_BUSH, EVD_DESERT_WELL, EVD_LILYPAD, EVD_FLOWERS, EVD_FOSSIL, EVD_GRASS,
       EVD_ICE, EVD_LAKE_WATER, EVD_LAKE_LAVA, EVD_PUMPKIN, EVD_REED, EVD_ROCK, EVD_SAND, EVD_SAND_PASS2, EVD_SHROOM, EVD_TREE };
enum { EVO_COAL, EVO_DIAMOND, EVO_DIRT, EVO_GOLD, EVO_GRAVEL, EVO_IRON, EVO_LAPIS, EVO_REDSTONE, EVO_QUARTZ, EVO_DIORITE,
       EVO_GRANITE, EVO_ANDESITE, EVO_EMERALD, EVO_SILVERFISH };
enum { EVM_CAVE, EVM_MINESHAFT, EVM_NETHER_BRIDGE, EVM_NETHER_CAVE, EVM_RAVINE, EVM_SCATTERED_FEATURE, EVM_STRONGHOLD,
       EVM_VILLAGE, EVM_OCEAN_MONUMENT, EVM_WOODLAND_MANSION, EVM_END_CITY };

extern volatile unsigned g_gen_event_mask;
extern unsigned (*g_gen_event_mask_hook)(void);
/* an event around a feature: 1 = go ahead, 0 = a handler denied it. flag: hasVillageGenerated (populate events) or
 * "(x, y, z) is the placement position" (Decorate); a0, a1: an ore's legacy state and size | predicate << 16 */
extern int (*g_gen_event_hook)(int ev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z,
                               int flag, int a0, int a1);
/* ReplaceBiomeBlocks: the handlers see and may change the primer; 0 when they denied the surface pass */
extern int (*g_gen_replace_biome_blocks_hook)(struct World *w, int cx, int cz, Primer *p);
/* InitNoiseField: 1 when a handler denied the computation and field[] holds what it left */
extern int (*g_gen_init_noise_field_hook)(struct World *w, double *field, int n, int x, int y, int z, int sx, int sy, int sz);
/* InitMapGenEvent for a generator of the given kind (GEN_*): the MT_* a handler replaced, as bits */
extern unsigned (*g_gen_map_gens_hook)(struct World *w, int kind);
/* a replaced carver (EVM_CAVE, EVM_RAVINE, EVM_NETHER_CAVE) run on the primer */
extern void (*g_gen_map_gen_carve_hook)(struct World *w, int type, int cx, int cz, Primer *p);
/* a replaced structure: op 0 generate, 1 generateStructure, 2 nearest (flag findUnexplored; *ox, *oy, *oz),
 * 3 isInsideStructure, 4 isPositionInStructure, 5 isSwampHut; the result */
extern int (*g_gen_map_gen_structure_hook)(struct World *w, int type, int op, JRandom *r, int cx, int cz, int x, int y,
                                           int z, int flag, int *ox, int *oy, int *oz);
/* [luaevents] the pointers above belong to mods.c, which hands each call on to the Forge layer's half (set by
 * forge_ext.c here) and fires the Lua mods' events after it; the mask is the two front ends' together */
extern unsigned (*g_mods_forge_gen_mask)(void);
extern int (*g_mods_forge_gen_event)(int ev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z,
                                     int flag, int a0, int a1);
extern int (*g_mods_forge_replace_biome_blocks)(struct World *w, int cx, int cz, Primer *p);
extern int (*g_mods_forge_init_noise_field)(struct World *w, double *field, int n, int x, int y, int z, int sx, int sy,
                                            int sz);
extern int (*g_mods_forge_biome_color)(int ev, int biome, int original);
/* forge.cfg fixVanillaCascading (the Nether's second lava pass and the mountains' emeralds move by 8) */
extern int g_gen_fix_vanilla_cascading;

int gen_event_post(int ev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z, int flag, int a0, int a1);
static inline int gen_ev(int ev, int type, struct World *w, JRandom *r, int cx, int cz, int x, int y, int z, int flag) {
    return !(g_gen_event_mask & (1u << ev)) ? 1 : gen_event_post(ev, type, w, r, cx, cz, x, y, z, flag, 0, 0);
}
/* OreGenEvent.GenerateMinable for one of the decorator's ores, at the chunk's corner */
static inline int gen_ore_ev(int type, struct World *w, JRandom *r, int bx, int bz, uint16_t ore, int size, int predicate) {
    return !(g_gen_event_mask & (1u << GEV_ORE)) ? 1
         : gen_event_post(GEV_ORE, type, w, r, bx >> 4, bz >> 4, bx, 0, bz, 0, ore, size | predicate << 16);
}
void gen_events_refresh(void);                                  /* re-reads g_gen_event_mask */
int  gen_events_need_inline(ChunkGenerator *g);                 /* no generation pool while this is 1 */
/* BiomeEvent.GetGrassColor / GetFoliageColor / GetWaterColor (ev GEV_*_COLOR): the colour the handlers make of
 * vanilla's; called from the chunk mesher's threads too. NULL without the Forge layer. */
extern int (*g_biome_color_hook)(int ev, int biome, int original);
unsigned gen_map_gens(ChunkGenerator *g, struct World *w);      /* the replaced MT_* of g (InitMapGenEvent, once) */


/* gen.c */
struct Chunk *gen_chunk_from_primer(const Primer *p, int cx, int cz);
struct Chunk *gen_generate_chunk_direct(ChunkGenerator *g, struct World *w, int cx, int cz);   /* without the pool */

/* gen_pool.c */
struct Chunk *gen_pool_take(ChunkGenerator *g, int cx, int cz);
void gen_pool_free(ChunkGenerator *g);
int gen_provider_biome(ChunkGenerator *g, int x, int z);                        /* BiomeProvider.getBiome */
void gen_provider_biomes_for_generation(ChunkGenerator *g, int x, int z, int w, int h, int *out); /* getBiomesForGeneration */
/* gen_lod_heights' two halves (gen.h) */
void overworld_lod_heights(ChunkGenerator *g, const int *xs, const int *zs, int count, int *heights, uint16_t *tops, int *biomes);
int  flat_lod_column(ChunkGenerator *g, int *height, uint16_t *top);

/* gen_overworld.c */
void overworld_init(ChunkGenerator *g);
struct Chunk *overworld_generate(ChunkGenerator *g, struct World *w, int cx, int cz);
void overworld_populate(ChunkGenerator *g, struct World *w, int cx, int cz);
int overworld_generate_structures(ChunkGenerator *g, struct World *w, struct Chunk *c, int cx, int cz);

/* gen_carvers.c */
void carve_caves(ChunkGenerator *g, int cx, int cz, Primer *p);
void carve_ravines(ChunkGenerator *g, int cx, int cz, Primer *p);
void carve_hell_caves(ChunkGenerator *g, int cx, int cz, Primer *p);

/* gen_features.c */
void biome_decorate(ChunkGenerator *g, struct World *w, JRandom *rand, int biome, int x, int z);
int feature_lake(struct World *w, JRandom *rand, int x, int y, int z, int block_id);
int feature_dungeon(struct World *w, JRandom *rand, int x, int y, int z);
int feature_minable(struct World *w, JRandom *rand, int x, int y, int z, uint16_t ore, int count, int predicate);
enum { MINABLE_STONE = 0, MINABLE_NETHERRACK = 1, MINABLE_END_STONE = 2 };
int feature_liquids(struct World *w, JRandom *rand, int x, int y, int z, int block_id);
int feature_bush(struct World *w, JRandom *rand, int x, int y, int z, int block_id, int nether);
int feature_tree(struct World *w, JRandom *rand, int x, int y, int z, int kind, int p1, int p2, int notify);
void feature_fossils(struct World *w, int chunk_block_x, int chunk_block_z);   /* WorldGenFossils (own Random) */
void gen_fossil(struct World *w, int64_t seed, int chunk_block_x, int chunk_block_z); /* gen_structures.c */
void end_spikes_decorate(ChunkGenerator *g, struct World *w, JRandom *rand, int bx, int bz); /* BiomeEndDecorator spikes */

/* gen_structures.c */
void structs_init(ChunkGenerator *g);
void structs_free(ChunkGenerator *g);
void structs_generate(ChunkGenerator *g, struct World *w, int cx, int cz, Primer *p);   /* MapGenStructure.generate for all enabled */
int structs_generate_structure(ChunkGenerator *g, struct World *w, JRandom *rand, int cx, int cz); /* returns village placed */
int structs_generate_monument(ChunkGenerator *g, struct World *w, JRandom *rand, int cx, int cz);
/* [luastruct] a Lua mod's StructureComponent (mod_lua_struct.c): a legacy state as setBlockState mirrors and rotates
 * it, and BlockChest.correctFacing's metadata for generateChest */
uint16_t structs_piece_state(uint16_t v, int mirror, int rotation);
int structs_chest_meta(struct World *w, int x, int y, int z);

/* gen_flat.c / gen_hell.c / gen_end.c */
void flat_init(ChunkGenerator *g);
void flat_free(ChunkGenerator *g);
struct Chunk *flat_generate(ChunkGenerator *g, struct World *w, int cx, int cz);
void flat_populate(ChunkGenerator *g, struct World *w, int cx, int cz);
int flat_biome(const char *options);
int gen_block_id_from_name(const char *name);   /* Block.getBlockFromName -> legacy id, -1 if unknown */
int end_is_island_chunk(ChunkGenerator *g, int cx, int cz);
void end_fill_primer(ChunkGenerator *g, int cx, int cz, Primer *p);        /* ChunkGeneratorEnd.setBlocksInChunk */
void overworld_fill_primer(ChunkGenerator *g, int cx, int cz, Primer *p);  /* ChunkGeneratorOverworld.setBlocksInChunk */
int flat_features(ChunkGenerator *g, int *village, int *temple, int *mineshaft, int *stronghold, int *monument);
int flat_structure_param(ChunkGenerator *g, const char *feature, const char *key, char *out, int outlen);
void hell_init(ChunkGenerator *g);
void hell_free(ChunkGenerator *g);
struct Chunk *hell_generate(ChunkGenerator *g, struct World *w, int cx, int cz);
void hell_populate(ChunkGenerator *g, struct World *w, int cx, int cz);
void end_init(ChunkGenerator *g);
void end_free(ChunkGenerator *g);
struct Chunk *end_generate(ChunkGenerator *g, struct World *w, int cx, int cz);
void end_populate(ChunkGenerator *g, struct World *w, int cx, int cz);

/* gen_features.c */
int gen_pick_random_flower(int biome, JRandom *rand, int x, int z);   /* Biome.pickRandomFlower */

/* gen_noise.c */
void gen_noise_prewarm(void);

#endif

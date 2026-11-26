/* gen_biome.c - Biome.registerBiomes table, biome colours/temperature, Biome.genTerrainBlocks (generic, hills,
 * taiga, swamp, savanna M, mesa) and the legacy-id block/material property tables used by world generation. */
#include "gen_biome.h"
#include "block.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

GenBiome gen_biomes[256];
static int biomes_ready;
/* the Forge mods' biomes (gen_biome_register_mod): what the client and the weather read of them */
typedef struct { int set; char name[64], reg[96]; float temperature, rainfall; int water, grass, foliage; uint8_t snow, rain; } ModBiome;
static ModBiome g_mod_biomes[256];
static int g_bm_ocean[64], g_bm_ocean_n;
static NoisePerlin temperature_noise, grass_color_noise;

enum { HILLS_NORMAL, HILLS_EXTRA_TREES, HILLS_MUTATED };
enum { FOREST_NORMAL, FOREST_FLOWER, FOREST_BIRCH, FOREST_ROOFED, FOREST_BIRCH_MUTATED };
enum { TAIGA_NORMAL, TAIGA_MEGA, TAIGA_MEGA_SPRUCE };

static GenBiome *reg(int id, const char *reg_name, const char *name, BiomeClass cls, int subtype) {
    GenBiome *b = &gen_biomes[id];
    memset(b, 0, sizeof *b);
    b->valid = 1;
    b->name = name;
    b->reg_name = reg_name;
    b->cls = cls;
    b->subtype = subtype;
    b->base_height = 0.1f;
    b->height_variation = 0.2f;
    b->temperature = 0.5f;
    b->rainfall = 0.5f;
    b->water_color = 0xFFFFFF;
    b->rain = 1;
    b->mutation_base = -1;
    b->mutation = -1;
    b->top_block = LEG(B_GRASS, 0);
    b->filler_block = LEG(B_DIRT, 0);
    /* BiomeDecorator defaults */
    b->extra_tree_chance = 0.1f;
    b->flowers = 2;
    b->grass = 1;
    b->gravel_patches = 1;
    b->sand_patches = 3;
    b->clay = 1;
    /* class constructors */
    switch (cls) {
    case BC_PLAINS: b->trees = 0; b->extra_tree_chance = 0.05f; b->flowers = 4; b->grass = 10; break;
    case BC_DESERT:
        b->top_block = LEG(B_SAND, 0); b->filler_block = LEG(B_SAND, 0);
        b->trees = -999; b->dead_bush = 2; b->reeds = 50; b->cacti = 10;
        break;
    case BC_HILLS: if (subtype == HILLS_EXTRA_TREES) b->trees = 3; break;
    case BC_FOREST:
        b->trees = 10; b->grass = 2;
        if (subtype == FOREST_FLOWER) { b->trees = 6; b->flowers = 100; b->grass = 1; }
        if (subtype == FOREST_ROOFED) b->trees = -999;
        break;
    case BC_TAIGA:
        b->trees = 10;
        if (subtype == TAIGA_MEGA || subtype == TAIGA_MEGA_SPRUCE) { b->grass = 7; b->dead_bush = 1; b->mushrooms = 3; }
        else { b->grass = 1; b->mushrooms = 1; }
        break;
    case BC_SWAMP:
        b->trees = 2; b->flowers = 1; b->dead_bush = 1; b->mushrooms = 8; b->reeds = 10; b->clay = 1; b->waterlily = 4;
        b->sand_patches = 0; b->gravel_patches = 0; b->grass = 5;
        break;
    case BC_SNOW: if (subtype) b->top_block = LEG(B_SNOW, 0); break;
    case BC_MUSHROOM:
        b->trees = -100; b->flowers = -100; b->grass = -100; b->mushrooms = 1; b->big_mushrooms = 1;
        b->top_block = LEG(B_MYCELIUM, 0);
        break;
    case BC_BEACH:
    case BC_STONE_BEACH:
        if (cls == BC_BEACH) { b->top_block = LEG(B_SAND, 0); b->filler_block = LEG(B_SAND, 0); }
        else { b->top_block = LEG(B_STONE, 0); b->filler_block = LEG(B_STONE, 0); }
        b->trees = -999; b->dead_bush = 0; b->reeds = 0; b->cacti = 0;
        break;
    case BC_JUNGLE: b->trees = subtype ? 2 : 50; b->grass = 25; b->flowers = 4; break;
    case BC_SAVANNA:
        b->trees = 1; b->flowers = 4; b->grass = 20;
        if (subtype) { b->trees = 2; b->flowers = 2; b->grass = 5; }
        break;
    case BC_MESA:
        b->top_block = LEG(B_SAND, 1); b->filler_block = LEG(B_STAINED_HARDENED_CLAY, 0);
        b->trees = -999; b->dead_bush = 20; b->reeds = 3; b->cacti = 5; b->flowers = 0;
        if (subtype & 2) b->trees = 5;
        break;
    case BC_END: b->top_block = LEG(B_DIRT, 0); b->filler_block = LEG(B_DIRT, 0); break;
    default: break;
    }
    return b;
}

static void props(GenBiome *b, float base, float var, float temp, float rain) {
    b->base_height = base; b->height_variation = var; b->temperature = temp; b->rainfall = rain;
}

void gen_biomes_init(void) {
    if (biomes_ready) return;
    biomes_ready = 1;
    JRandom r;
    jr_seed(&r, 1234);
    noise_perlin_init(&temperature_noise, &r, 1);
    jr_seed(&r, 2345);
    noise_perlin_init(&grass_color_noise, &r, 1);
    GenBiome *b;
    b = reg(0, "ocean", "Ocean", BC_OCEAN, 0); b->base_height = -1.0f; b->height_variation = 0.1f;
    b = reg(1, "plains", "Plains", BC_PLAINS, 0); props(b, 0.125f, 0.05f, 0.8f, 0.4f);
    b = reg(2, "desert", "Desert", BC_DESERT, 0); props(b, 0.125f, 0.05f, 2.0f, 0.0f); b->rain = 0;
    b = reg(3, "extreme_hills", "Extreme Hills", BC_HILLS, HILLS_NORMAL); props(b, 1.0f, 0.5f, 0.2f, 0.3f);
    b = reg(4, "forest", "Forest", BC_FOREST, FOREST_NORMAL); b->temperature = 0.7f; b->rainfall = 0.8f;
    b = reg(5, "taiga", "Taiga", BC_TAIGA, TAIGA_NORMAL); props(b, 0.2f, 0.2f, 0.25f, 0.8f);
    b = reg(6, "swampland", "Swampland", BC_SWAMP, 0); props(b, -0.2f, 0.1f, 0.8f, 0.9f); b->water_color = 14745518;
    b = reg(7, "river", "River", BC_RIVER, 0); b->base_height = -0.5f; b->height_variation = 0.0f;
    b = reg(8, "hell", "Hell", BC_HELL, 0); b->temperature = 2.0f; b->rainfall = 0.0f; b->rain = 0;
    b = reg(9, "sky", "The End", BC_END, 0); b->rain = 0;
    b = reg(10, "frozen_ocean", "FrozenOcean", BC_OCEAN, 0); props(b, -1.0f, 0.1f, 0.0f, 0.5f); b->snow = 1;
    b = reg(11, "frozen_river", "FrozenRiver", BC_RIVER, 0); props(b, -0.5f, 0.0f, 0.0f, 0.5f); b->snow = 1;
    b = reg(12, "ice_flats", "Ice Plains", BC_SNOW, 0); props(b, 0.125f, 0.05f, 0.0f, 0.5f); b->snow = 1;
    b = reg(13, "ice_mountains", "Ice Mountains", BC_SNOW, 0); props(b, 0.45f, 0.3f, 0.0f, 0.5f); b->snow = 1;
    b = reg(14, "mushroom_island", "MushroomIsland", BC_MUSHROOM, 0); props(b, 0.2f, 0.3f, 0.9f, 1.0f);
    b = reg(15, "mushroom_island_shore", "MushroomIslandShore", BC_MUSHROOM, 0); props(b, 0.0f, 0.025f, 0.9f, 1.0f);
    b = reg(16, "beaches", "Beach", BC_BEACH, 0); props(b, 0.0f, 0.025f, 0.8f, 0.4f);
    b = reg(17, "desert_hills", "DesertHills", BC_DESERT, 0); props(b, 0.45f, 0.3f, 2.0f, 0.0f); b->rain = 0;
    b = reg(18, "forest_hills", "ForestHills", BC_FOREST, FOREST_NORMAL); props(b, 0.45f, 0.3f, 0.7f, 0.8f);
    b = reg(19, "taiga_hills", "TaigaHills", BC_TAIGA, TAIGA_NORMAL); props(b, 0.45f, 0.3f, 0.25f, 0.8f);
    b = reg(20, "smaller_extreme_hills", "Extreme Hills Edge", BC_HILLS, HILLS_EXTRA_TREES); props(b, 0.8f, 0.3f, 0.2f, 0.3f);
    b = reg(21, "jungle", "Jungle", BC_JUNGLE, 0); b->temperature = 0.95f; b->rainfall = 0.9f;
    b = reg(22, "jungle_hills", "JungleHills", BC_JUNGLE, 0); props(b, 0.45f, 0.3f, 0.95f, 0.9f);
    b = reg(23, "jungle_edge", "JungleEdge", BC_JUNGLE, 1); b->temperature = 0.95f; b->rainfall = 0.8f;
    b = reg(24, "deep_ocean", "Deep Ocean", BC_OCEAN, 0); b->base_height = -1.8f; b->height_variation = 0.1f;
    b = reg(25, "stone_beach", "Stone Beach", BC_STONE_BEACH, 0); props(b, 0.1f, 0.8f, 0.2f, 0.3f);
    b = reg(26, "cold_beach", "Cold Beach", BC_BEACH, 0); props(b, 0.0f, 0.025f, 0.05f, 0.3f); b->snow = 1;
    b = reg(27, "birch_forest", "Birch Forest", BC_FOREST, FOREST_BIRCH); b->temperature = 0.6f; b->rainfall = 0.6f;
    b = reg(28, "birch_forest_hills", "Birch Forest Hills", BC_FOREST, FOREST_BIRCH); props(b, 0.45f, 0.3f, 0.6f, 0.6f);
    b = reg(29, "roofed_forest", "Roofed Forest", BC_FOREST, FOREST_ROOFED); b->temperature = 0.7f; b->rainfall = 0.8f;
    b = reg(30, "taiga_cold", "Cold Taiga", BC_TAIGA, TAIGA_NORMAL); props(b, 0.2f, 0.2f, -0.5f, 0.4f); b->snow = 1;
    b = reg(31, "taiga_cold_hills", "Cold Taiga Hills", BC_TAIGA, TAIGA_NORMAL); props(b, 0.45f, 0.3f, -0.5f, 0.4f); b->snow = 1;
    b = reg(32, "redwood_taiga", "Mega Taiga", BC_TAIGA, TAIGA_MEGA); props(b, 0.2f, 0.2f, 0.3f, 0.8f);
    b = reg(33, "redwood_taiga_hills", "Mega Taiga Hills", BC_TAIGA, TAIGA_MEGA); props(b, 0.45f, 0.3f, 0.3f, 0.8f);
    b = reg(34, "extreme_hills_with_trees", "Extreme Hills+", BC_HILLS, HILLS_EXTRA_TREES); props(b, 1.0f, 0.5f, 0.2f, 0.3f);
    b = reg(35, "savanna", "Savanna", BC_SAVANNA, 0); props(b, 0.125f, 0.05f, 1.2f, 0.0f); b->rain = 0;
    b = reg(36, "savanna_rock", "Savanna Plateau", BC_SAVANNA, 0); props(b, 1.5f, 0.025f, 1.0f, 0.0f); b->rain = 0;
    b = reg(37, "mesa", "Mesa", BC_MESA, 0); b->temperature = 2.0f; b->rainfall = 0.0f; b->rain = 0;
    b = reg(38, "mesa_rock", "Mesa Plateau F", BC_MESA, 2); props(b, 1.5f, 0.025f, 2.0f, 0.0f); b->rain = 0;
    b = reg(39, "mesa_clear_rock", "Mesa Plateau", BC_MESA, 0); props(b, 1.5f, 0.025f, 2.0f, 0.0f); b->rain = 0;
    b = reg(127, "void", "The Void", BC_VOID, 0); b->rain = 0;
    b = reg(129, "mutated_plains", "Sunflower Plains", BC_PLAINS, 1); props(b, 0.125f, 0.05f, 0.8f, 0.4f); b->mutation_base = 1;
    b = reg(130, "mutated_desert", "Desert M", BC_DESERT, 0); props(b, 0.225f, 0.25f, 2.0f, 0.0f); b->rain = 0; b->mutation_base = 2;
    b = reg(131, "mutated_extreme_hills", "Extreme Hills M", BC_HILLS, HILLS_MUTATED); props(b, 1.0f, 0.5f, 0.2f, 0.3f); b->mutation_base = 3;
    b = reg(132, "mutated_forest", "Flower Forest", BC_FOREST, FOREST_FLOWER); b->height_variation = 0.4f; b->temperature = 0.7f; b->rainfall = 0.8f; b->mutation_base = 4;
    b = reg(133, "mutated_taiga", "Taiga M", BC_TAIGA, TAIGA_NORMAL); props(b, 0.3f, 0.4f, 0.25f, 0.8f); b->mutation_base = 5;
    b = reg(134, "mutated_swampland", "Swampland M", BC_SWAMP, 0); props(b, -0.1f, 0.3f, 0.8f, 0.9f); b->water_color = 14745518; b->mutation_base = 6;
    b = reg(140, "mutated_ice_flats", "Ice Plains Spikes", BC_SNOW, 1); props(b, 0.425f, 0.45000002f, 0.0f, 0.5f); b->snow = 1; b->mutation_base = 12;
    b = reg(149, "mutated_jungle", "Jungle M", BC_JUNGLE, 0); props(b, 0.2f, 0.4f, 0.95f, 0.9f); b->mutation_base = 21;
    b = reg(151, "mutated_jungle_edge", "JungleEdge M", BC_JUNGLE, 1); props(b, 0.2f, 0.4f, 0.95f, 0.8f); b->mutation_base = 23;
    b = reg(155, "mutated_birch_forest", "Birch Forest M", BC_FOREST, FOREST_BIRCH_MUTATED); props(b, 0.2f, 0.4f, 0.6f, 0.6f); b->mutation_base = 27;
    b = reg(156, "mutated_birch_forest_hills", "Birch Forest Hills M", BC_FOREST, FOREST_BIRCH_MUTATED); props(b, 0.55f, 0.5f, 0.6f, 0.6f); b->mutation_base = 28;
    b = reg(157, "mutated_roofed_forest", "Roofed Forest M", BC_FOREST, FOREST_ROOFED); props(b, 0.2f, 0.4f, 0.7f, 0.8f); b->mutation_base = 29;
    b = reg(158, "mutated_taiga_cold", "Cold Taiga M", BC_TAIGA, TAIGA_NORMAL); props(b, 0.3f, 0.4f, -0.5f, 0.4f); b->snow = 1; b->mutation_base = 30;
    b = reg(160, "mutated_redwood_taiga", "Mega Spruce Taiga", BC_TAIGA, TAIGA_MEGA_SPRUCE); props(b, 0.2f, 0.2f, 0.25f, 0.8f); b->mutation_base = 32;
    b = reg(161, "mutated_redwood_taiga_hills", "Redwood Taiga Hills M", BC_TAIGA, TAIGA_MEGA_SPRUCE); props(b, 0.2f, 0.2f, 0.25f, 0.8f); b->mutation_base = 33;
    b = reg(162, "mutated_extreme_hills_with_trees", "Extreme Hills+ M", BC_HILLS, HILLS_MUTATED); props(b, 1.0f, 0.5f, 0.2f, 0.3f); b->mutation_base = 34;
    b = reg(163, "mutated_savanna", "Savanna M", BC_SAVANNA, 1); props(b, 0.3625f, 1.225f, 1.1f, 0.0f); b->rain = 0; b->mutation_base = 35;
    b = reg(164, "mutated_savanna_rock", "Savanna Plateau M", BC_SAVANNA, 1); props(b, 1.05f, 1.2125001f, 1.0f, 0.0f); b->rain = 0; b->mutation_base = 36;
    b = reg(165, "mutated_mesa", "Mesa (Bryce)", BC_MESA, 1); b->temperature = 2.0f; b->rainfall = 0.0f; b->rain = 0; b->mutation_base = 37;
    b = reg(166, "mutated_mesa_rock", "Mesa Plateau F M", BC_MESA, 2); props(b, 0.45f, 0.3f, 2.0f, 0.0f); b->rain = 0; b->mutation_base = 38;
    b = reg(167, "mutated_mesa_clear_rock", "Mesa Plateau M", BC_MESA, 0); props(b, 0.45f, 0.3f, 2.0f, 0.0f); b->rain = 0; b->mutation_base = 39;
    for (int i = 0; i < 256; i++)
        if (gen_biomes[i].valid && gen_biomes[i].mutation_base >= 0) gen_biomes[gen_biomes[i].mutation_base].mutation = (int16_t)i;
}

/* Biome.MUTATION_TO_BASE_ID_MAP.getByValue: the last mutation registered for a base wins - vanilla's in id order,
 * then the mods' (registered after them, under Forge too) */
static void relink_mutations(void) {
    for (int i = 0; i < 256; i++) gen_biomes[i].mutation = -1;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < 256; i++) {
            GenBiome *b = &gen_biomes[i];
            if (b->valid && b->lua == pass && b->mutation_base >= 0 && biome_valid(b->mutation_base))
                gen_biomes[b->mutation_base].mutation = (int16_t)i;
        }
}

/* ------------------------------------------------------------------ the Lua mods' biomes (gen_biome.h) */
/* the vanilla class a mod's biome extends: its BiomeClass and subtype, and the vanilla biome of that class whose
 * spawn lists (the class constructor's changes to Biome's) it starts from - 200 for Biome's own, which no switch in
 * spawner.c names */
static const struct { const char *name; BiomeClass cls; int subtype, spawn; } BASES[] = {
    {"", BC_NONE, 0, 200}, {"biome", BC_NONE, 0, 200},
    {"plains", BC_PLAINS, 0, 1}, {"sunflower_plains", BC_PLAINS, 1, 129}, {"desert", BC_DESERT, 0, 2},
    {"hills", BC_HILLS, HILLS_NORMAL, 3}, {"extreme_hills", BC_HILLS, HILLS_NORMAL, 3},
    {"hills_with_trees", BC_HILLS, HILLS_EXTRA_TREES, 34}, {"extreme_hills_with_trees", BC_HILLS, HILLS_EXTRA_TREES, 34},
    {"forest", BC_FOREST, FOREST_NORMAL, 4}, {"flower_forest", BC_FOREST, FOREST_FLOWER, 132},
    {"birch_forest", BC_FOREST, FOREST_BIRCH, 27}, {"roofed_forest", BC_FOREST, FOREST_ROOFED, 29},
    {"taiga", BC_TAIGA, TAIGA_NORMAL, 5}, {"mega_taiga", BC_TAIGA, TAIGA_MEGA, 32},
    {"mega_spruce_taiga", BC_TAIGA, TAIGA_MEGA_SPRUCE, 160}, {"swamp", BC_SWAMP, 0, 6}, {"river", BC_RIVER, 0, 7},
    {"ocean", BC_OCEAN, 0, 0}, {"hell", BC_HELL, 0, 8}, {"end", BC_END, 0, 9}, {"snow", BC_SNOW, 0, 12},
    {"ice_spikes", BC_SNOW, 1, 140}, {"mushroom_island", BC_MUSHROOM, 0, 14}, {"beach", BC_BEACH, 0, 16},
    {"stone_beach", BC_STONE_BEACH, 0, 25}, {"jungle", BC_JUNGLE, 0, 21}, {"jungle_edge", BC_JUNGLE, 1, 23},
    {"savanna", BC_SAVANNA, 0, 35}, {"mesa", BC_MESA, 0, 37}, {"mesa_forest", BC_MESA, 2, 38}, {"mesa_bryce", BC_MESA, 1, 165},
    {"void", BC_VOID, 0, 127},
};

GenBiome *gen_biome_add(int id, const char *reg_name, const char *name, const char *base, int *spawn_base) {
    gen_biomes_init();
    if (id < 0 || id >= 256 || gen_biomes[id].valid || g_mod_biomes[id].set) return NULL;
    for (size_t i = 0; i < sizeof BASES / sizeof BASES[0]; i++) {
        if (strcmp(BASES[i].name, base ? base : "")) continue;
        GenBiome *b = reg(id, reg_name, name, BASES[i].cls, BASES[i].subtype);
        b->lua = 1;
        b->grass_color = b->foliage_color = b->sky_color = -1;
        if (spawn_base) *spawn_base = BASES[i].spawn;
        return b;
    }
    return NULL;
}

void gen_biome_remove(int id) {
    if (id < 0 || id >= 256 || !gen_biomes[id].lua) return;
    memset(&gen_biomes[id], 0, sizeof gen_biomes[id]);
    relink_mutations();
}

/* the mods' mutations are linked once they are all in (gen_biome_add's caller sets mutation_base) */
void gen_biome_relink(void) { relink_mutations(); }

/* ------------------------------------------------------------------ Forge's BiomeManager (gen_biome.h) */
typedef struct { int biome, weight; } BMEntry;
static BMEntry g_bm[BMT_COUNT][64];
static int g_bm_n[BMT_COUNT], g_bm_modded[BMT_COUNT], g_bm_ready;
/* the other lists: vanilla's entries are implied, these are the changes (a biome added, or removed: allow 0) */
typedef struct { int biome, allow; } BMChange;
static BMChange g_bm_spawn[64], g_bm_village[64], g_bm_stronghold[64];
static int g_bm_spawn_n, g_bm_village_n, g_bm_stronghold_n;

static void bm_ready(void) {
    if (g_bm_ready) return;
    g_bm_ready = 1;
    /* BiomeManager.setupBiomes */
    static const BMEntry WARM[] = {{4, 10}, {29, 10}, {3, 10}, {1, 10}, {27, 10}, {6, 10}};
    static const BMEntry COOL[] = {{4, 10}, {3, 10}, {5, 10}, {1, 10}};
    static const BMEntry ICY[] = {{12, 30}, {30, 10}};
    memcpy(g_bm[BMT_WARM], WARM, sizeof WARM); g_bm_n[BMT_WARM] = 6;
    memcpy(g_bm[BMT_COOL], COOL, sizeof COOL); g_bm_n[BMT_COOL] = 4;
    memcpy(g_bm[BMT_ICY], ICY, sizeof ICY); g_bm_n[BMT_ICY] = 2;
    g_bm_n[BMT_DESERT] = 0;
}

void biome_manager_add(int type, int biome, int weight) {
    bm_ready();
    if (type < 0 || type >= BMT_COUNT || g_bm_n[type] >= 64) return;
    g_bm[type][g_bm_n[type]].biome = biome;
    g_bm[type][g_bm_n[type]++].weight = weight;
    g_bm_modded[type] = 1;            /* TrackedList.add */
}

int biome_manager_remove(int type, int biome) {
    bm_ready();
    if (type < 0 || type >= BMT_COUNT) return 0;
    for (int i = 0; i < g_bm_n[type]; i++) {
        if (g_bm[type][i].biome != biome) continue;
        memmove(&g_bm[type][i], &g_bm[type][i + 1], sizeof(BMEntry) * (size_t)(g_bm_n[type] - i - 1));
        g_bm_n[type]--;
        g_bm_modded[type] = 1;        /* TrackedList.remove */
        return 1;
    }
    return 0;
}

int biome_manager_count(int type) { bm_ready(); return type >= 0 && type < BMT_COUNT ? g_bm_n[type] : 0; }
int biome_manager_at(int type, int i, int *weight) {
    bm_ready();
    if (type < 0 || type >= BMT_COUNT || i < 0 || i >= g_bm_n[type]) return -1;
    if (weight) *weight = g_bm[type][i].weight;
    return g_bm[type][i].biome;
}
int biome_manager_modded(int type) { return type >= 0 && type < BMT_COUNT && g_bm_modded[type]; }

static void change(BMChange *l, int *n, int biome, int allow) {
    for (int i = 0; i < *n; i++) if (l[i].biome == biome) { l[i].allow = allow; return; }
    if (*n < 64) { l[*n].biome = biome; l[(*n)++].allow = allow; }
}
static int changed(const BMChange *l, int n, int biome) {
    for (int i = 0; i < n; i++) if (l[i].biome == biome) return l[i].allow;
    return -1;
}
/* a vanilla list with the changes: removals out, additions after it in the order they were made */
static int list_with(const int *vanilla, int nv, const BMChange *l, int n, int *out, int max) {
    int k = 0;
    for (int i = 0; i < nv && k < max; i++) if (changed(l, n, vanilla[i]) != 0) out[k++] = vanilla[i];
    for (int i = 0; i < n && k < max; i++) {
        int in = 0;
        for (int j = 0; j < nv && !in; j++) in = vanilla[j] == l[i].biome;
        if (l[i].allow && !in) out[k++] = l[i].biome;
    }
    return k;
}

void biome_manager_spawn(int biome, int allow) { change(g_bm_spawn, &g_bm_spawn_n, biome, allow); }
void biome_manager_village(int biome, int allow) { change(g_bm_village, &g_bm_village_n, biome, allow); }
void biome_manager_stronghold(int biome, int allow) { change(g_bm_stronghold, &g_bm_stronghold_n, biome, allow); }
int biome_manager_stronghold_allowed(int biome) { return changed(g_bm_stronghold, g_bm_stronghold_n, biome); }
void biome_manager_ocean(int biome) {
    if (biome_is_oceanic(biome) || g_bm_ocean_n >= 64) return;
    g_bm_ocean[g_bm_ocean_n++] = biome;
}

/* BiomeProvider.allowedBiomes: forest, plains, taiga, taiga hills, forest hills, jungle, jungle hills */
int biome_manager_spawn_list(int *out, int max) {
    static const int V[] = {BIOME_FOREST, BIOME_PLAINS, BIOME_TAIGA, BIOME_TAIGA_HILLS, BIOME_FOREST_HILLS, BIOME_JUNGLE, BIOME_JUNGLE_HILLS};
    return list_with(V, 7, g_bm_spawn, g_bm_spawn_n, out, max);
}
int biome_manager_spawn_allowed(int biome) {
    int l[128], n = biome_manager_spawn_list(l, 128);
    for (int i = 0; i < n; i++) if (l[i] == biome) return 1;
    return 0;
}
/* MapGenVillage.VILLAGE_SPAWN_BIOMES: plains, desert, savanna, taiga */
int biome_manager_village_list(int *out, int max) {
    static const int V[] = {BIOME_PLAINS, BIOME_DESERT, BIOME_SAVANNA, BIOME_TAIGA};
    return list_with(V, 4, g_bm_village, g_bm_village_n, out, max);
}
int biome_manager_village_allowed(int biome) {
    int l[128], n = biome_manager_village_list(l, 128);
    for (int i = 0; i < n; i++) if (l[i] == biome) return 1;
    return 0;
}

void biome_manager_reset(void) {
    g_bm_ready = 0;
    memset(g_bm_modded, 0, sizeof g_bm_modded);
    g_bm_spawn_n = g_bm_village_n = g_bm_stronghold_n = g_bm_ocean_n = 0;
}

int biome_temp_category(int id) {
    const GenBiome *b = biome_get(id);
    if (!b) return TEMP_MEDIUM;
    if (b->cls == BC_OCEAN) return TEMP_OCEAN;
    if ((double)b->temperature < 0.2) return TEMP_COLD;
    if ((double)b->temperature < 1.0) return TEMP_MEDIUM;
    return TEMP_WARM;
}

/* Forge's GenLayer.isBiomeOceanic: BiomeManager.oceanBiomes.contains - vanilla's three and what mods added */
int biome_is_oceanic(int id) {
    if (id == BIOME_OCEAN || id == BIOME_DEEP_OCEAN || id == BIOME_FROZEN_OCEAN) return 1;
    for (int i = 0; i < g_bm_ocean_n; i++) if (g_bm_ocean[i] == id) return 1;
    return 0;
}

int biome_equal_or_mesa_plateau(int a, int b) {
    if (a == b) return 1;
    if (!biome_valid(a) || !biome_valid(b)) return 0;
    if (a == BIOME_MESA_ROCK || a == BIOME_MESA_CLEAR_ROCK) return b == BIOME_MESA_ROCK || b == BIOME_MESA_CLEAR_ROCK;
    /* Biome.isEqualTo: getBiomeClass() ==, and a mod's biome is of its own class */
    if (gen_biomes[a].lua || gen_biomes[b].lua) return 0;
    return gen_biomes[a].cls == gen_biomes[b].cls;
}


static const ModBiome *mod_biome(int id) {
    return id >= 0 && id < 256 && !biome_valid(id) && g_mod_biomes[id].set ? &g_mod_biomes[id] : NULL;
}

int gen_biome_is_mod(int id) { return mod_biome(id) != NULL; }

void gen_biome_register_mod(int id, const char *name, float temperature, float rainfall, int water_color,
                            int grass, int foliage, int snow, int rain) {
    gen_biomes_init();
    if (id < 0 || id >= 256 || biome_valid(id)) return;
    ModBiome *m = &g_mod_biomes[id];
    m->set = 1;
    snprintf(m->name, sizeof m->name, "%s", name ? name : "");
    m->temperature = temperature;
    m->rainfall = rainfall;
    m->water = water_color & 0xFFFFFF;
    m->grass = grass;
    m->foliage = foliage;
    m->snow = (uint8_t)(snow != 0);
    m->rain = (uint8_t)(rain != 0);
}

void gen_biome_set_mod_registry_name(int id, const char *registry_name) {
    if (id < 0 || id >= 256 || !g_mod_biomes[id].set || !registry_name) return;
    snprintf(g_mod_biomes[id].reg, sizeof g_mod_biomes[id].reg, "%s", registry_name);
}

int gen_biome_sky_color(int id) { return biome_valid(id) && gen_biomes[id].lua ? gen_biomes[id].sky_color : -1; }

int gen_biome_mod_registry_name(int id, char *out, size_t n) {
    if (id < 0 || id >= 256 || !g_mod_biomes[id].set || !g_mod_biomes[id].reg[0]) return 0;
    snprintf(out, n, "%s", g_mod_biomes[id].reg);
    return 1;
}

int gen_biome_mod_by_registry_name(const char *registry_name) {
    if (!registry_name) return -1;
    /* a Lua mod's biome (gen_biome_add), whose registry name is its own in full */
    for (int i = 0; i < 256; i++) if (gen_biomes[i].lua && gen_biomes[i].reg_name && !strcmp(gen_biomes[i].reg_name, registry_name)) return i;
    for (int i = 0; i < 256; i++) if (g_mod_biomes[i].set && !strcmp(g_mod_biomes[i].reg, registry_name)) return i;
    return -1;
}

float biome_temperature_pos(int id, int x, int y, int z) {
    gen_biomes_init();
    const GenBiome *b = biome_get(id);
    const ModBiome *mb = b ? NULL : mod_biome(id);
    float t = b ? b->temperature : mb ? mb->temperature : 0.5f;
    if (y > 64) {
        float f = (float)(noise_perlin_value(&temperature_noise, (double)((float)x / 8.0f), (double)((float)z / 8.0f)) * 4.0);
        return t - (f + (float)y - 64.0f) * 0.05f / 30.0f;
    }
    return t;
}

double biome_grass_noise(double x, double z) {
    gen_biomes_init();
    return noise_perlin_value(&grass_color_noise, x, z);
}

/* ------------------------------------------------------------------ public renderer API */
const char *gen_biome_name(int id) {
    gen_biomes_init();
    const GenBiome *b = biome_get(id);
    const ModBiome *m = b ? NULL : mod_biome(id);
    return b ? b->name : m ? m->name : "";
}
float gen_biome_temperature(int id) {
    gen_biomes_init();
    const GenBiome *b = biome_get(id);
    const ModBiome *m = b ? NULL : mod_biome(id);
    return b ? b->temperature : m ? m->temperature : 0.5f;
}
float gen_biome_rainfall(int id) {
    gen_biomes_init();
    const GenBiome *b = biome_get(id);
    const ModBiome *m = b ? NULL : mod_biome(id);
    return b ? b->rainfall : m ? m->rainfall : 0.5f;
}
float gen_biome_temperature_at(int id, int x, int y, int z) { return biome_temperature_pos(id, x, y, z); }
/* Biome.canRain: snowy biomes (enableSnow) never rain, the others unless rain is disabled; unknown ids read as plains */
int gen_biome_can_rain(int id) {
    gen_biomes_init();
    const ModBiome *m = mod_biome(id);
    if (m) return m->snow ? 0 : m->rain;
    const GenBiome *b = biome_valid(id) ? &gen_biomes[id] : &gen_biomes[1];
    return b->snow ? 0 : b->rain;
}

static uint32_t grass_buf[65536], foliage_buf[65536];
static int colormaps_set;

void gen_biome_set_colormaps(const uint8_t *grass, const uint8_t *foliage) {
    for (int i = 0; i < 65536; i++) {
        if (grass) grass_buf[i] = 0xFF000000u | ((uint32_t)grass[i * 4] << 16) | ((uint32_t)grass[i * 4 + 1] << 8) | grass[i * 4 + 2];
        if (foliage) foliage_buf[i] = 0xFF000000u | ((uint32_t)foliage[i * 4] << 16) | ((uint32_t)foliage[i * 4 + 1] << 8) | foliage[i * 4 + 2];
    }
    colormaps_set = 1;
}

static double clamp01f(float v) { return (double)(v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v); }

/* a mod biome's colour: its own constant, or the colour map's at its climate */
static int mod_biome_color(const ModBiome *m, int id, int x, int y, int z, int fixed, const uint32_t *map, int fallback) {
    if (fixed >= 0) return fixed & 0xFFFFFF;
    double t = clamp01f(biome_temperature_pos(id, x, y, z));
    double h = clamp01f(m->rainfall) * t;
    int k = (jd2i((1.0 - h) * 255.0) << 8) | jd2i((1.0 - t) * 255.0);
    return colormaps_set ? (int)(map[k & 0xFFFF] & 0xFFFFFF) : fallback;
}

/* Forge's Biome.getModdedBiomeGrassColor / getModdedBiomeFoliageColor / getWaterColorMultiplier: BiomeEvent's
 * colour events, which vanilla's colours go through where Forge's patches put them */
int (*g_biome_color_hook)(int ev, int biome, int original);
static int modded_color(int ev, int biome, int original) {
    return (g_gen_event_mask & (1u << ev)) && g_biome_color_hook ? g_biome_color_hook(ev, biome, original) : original;
}

int gen_biome_grass_color(int id, int x, int y, int z) {
    gen_biomes_init();
    const GenBiome *b = biome_get(id);
    const ModBiome *mb = b ? NULL : mod_biome(id);
    if (mb) return mod_biome_color(mb, id, x, y, z, mb->grass, grass_buf, 0x91BD59);
    if (!b) b = &gen_biomes[BIOME_PLAINS];
    if (b->lua && b->grass_color >= 0) return b->grass_color & 0xFFFFFF;   /* the mod's getGrassColorAtPos */
    int bid = (int)(b - gen_biomes);
    if (b->cls == BC_SWAMP) {
        double d = noise_perlin_value(&grass_color_noise, (double)x * 0.0225, (double)z * 0.0225);
        return modded_color(GEV_GRASS_COLOR, bid, d < -0.1 ? 5011004 : 6975545);
    }
    if (b->cls == BC_MESA) return modded_color(GEV_GRASS_COLOR, bid, 9470285);
    double t = clamp01f(biome_temperature_pos((int)(b - gen_biomes), x, y, z));
    double h = clamp01f(b->rainfall);
    h *= t;
    int i = jd2i((1.0 - h) * 255.0);
    int j = jd2i((1.0 - t) * 255.0);
    int k = (i << 8) | j;
    int c = colormaps_set ? (int)(grass_buf[k & 0xFFFF] & 0xFFFFFF) : 0x91BD59;
    c = modded_color(GEV_GRASS_COLOR, bid, c);
    if (b->cls == BC_FOREST && b->subtype == FOREST_ROOFED) c = ((c & 0xFEFEFE) + 2634762) >> 1;
    return c & 0xFFFFFF;
}

int gen_biome_foliage_color(int id, int x, int y, int z) {
    gen_biomes_init();
    const GenBiome *b = biome_get(id);
    const ModBiome *mb = b ? NULL : mod_biome(id);
    if (mb) return mod_biome_color(mb, id, x, y, z, mb->foliage, foliage_buf, 0x77AB2F);
    if (!b) b = &gen_biomes[BIOME_PLAINS];
    if (b->lua && b->foliage_color >= 0) return b->foliage_color & 0xFFFFFF;   /* getFoliageColorAtPos */
    int bid = (int)(b - gen_biomes);
    if (b->cls == BC_SWAMP) return modded_color(GEV_FOLIAGE_COLOR, bid, 6975545);
    if (b->cls == BC_MESA) return modded_color(GEV_FOLIAGE_COLOR, bid, 10387789);
    double t = clamp01f(biome_temperature_pos((int)(b - gen_biomes), x, y, z));
    double h = clamp01f(b->rainfall);
    int n = jd2i((1.0 - t) * 255.0);
    int n2 = jd2i((1.0 - h * t) * 255.0);
    int c = colormaps_set ? (int)(foliage_buf[((n2 << 8) | n) & 0xFFFF] & 0xFFFFFF) : 0x77AB2F;
    return modded_color(GEV_FOLIAGE_COLOR, bid, c);
}

int gen_biome_water_color(int id) {
    gen_biomes_init();
    const ModBiome *mb = mod_biome(id);
    if (mb) return mb->water;
    const GenBiome *b = biome_get(id);
    return b ? modded_color(GEV_WATER_COLOR, id, b->water_color & 0xFFFFFF) : 0xFFFFFF;
}

/* ------------------------------------------------------------------ terrain blocks */
/* Biome.generateBiomeTerrain: topBlock / fillerBlock come from the caller's per-generator copy, which
 * genTerrainBlocks may just have rewritten, exactly as the Java reads the instance fields it wrote. */
static void generate_biome_terrain(GenBiome *b, int id, int sea, JRandom *rand, Primer *p, int x, int z, double noise,
                                  uint16_t top_block, uint16_t filler_block) {
    uint16_t top = top_block, fill = filler_block;
    int depth = -1;
    int n5 = jd2i(noise / 3.0 + 3.0 + gr_double(rand) * 0.25);
    int lx = x & 15, lz = z & 15;
    for (int y = 255; y >= 0; --y) {
        if (y <= gr_int(rand, 5)) {
            primer_set(p, lz, y, lx, LEG(B_BEDROCK, 0));
            continue;
        }
        uint16_t cur = primer_get(p, lz, y, lx);
        if (cur == 0) { depth = -1; continue; }
        if (LEG_ID(cur) != B_STONE) continue;
        if (depth == -1) {
            if (n5 <= 0) {
                top = 0;
                fill = LEG(B_STONE, 0);
            } else if (y >= sea - 4 && y <= sea + 1) {
                top = top_block;
                fill = filler_block;
            }
            if (y < sea && top == 0) top = biome_temperature_pos(id, x, y, z) < 0.15f ? LEG(B_ICE, 0) : LEG(B_WATER, 0);
            depth = n5;
            if (y >= sea - 1) {
                primer_set(p, lz, y, lx, top);
                continue;
            }
            if (y < sea - 7 - n5) {
                top = 0;
                fill = LEG(B_STONE, 0);
                primer_set(p, lz, y, lx, LEG(B_GRAVEL, 0));
                continue;
            }
            primer_set(p, lz, y, lx, fill);
            continue;
        }
        if (depth <= 0) continue;
        primer_set(p, lz, y, lx, fill);
        if (--depth != 0 || LEG_ID(fill) != B_SAND || n5 <= 1) continue;
        depth = gr_int(rand, 4) + (y - 63 > 0 ? y - 63 : 0);
        fill = LEG_META(fill) == 1 ? LEG(B_RED_SANDSTONE, 0) : LEG(B_SANDSTONE, 0);
    }
}

/* ---- mesa ---- */
/* BiomeMesa's instance state. It lives on the ChunkGenerator rather than in a file-scope table, so two generators
 * (one per worker) cannot tread on each other. Within one instance nothing about the sequencing changes, including
 * the deliberate dependence of the pillar noise on the previous seed that instance saw. */
struct MesaState {
    int64_t seed;
    int have_bands, have_pillars;
    int64_t pillar_seed;     /* BiomeMesa.worldSeed at the time the pillar noise was created */
    uint16_t bands[64];
    NoisePerlin band_offset, pillar, pillar_roof;
};

static MesaState *mesa_for(ChunkGenerator *g, int id) {
    if (!g->mesa[id]) g->mesa[id] = xcalloc(1, sizeof *g->mesa[id]);
    return g->mesa[id];
}

static void mesa_generate_bands(MesaState *m, int64_t seed) {
    uint16_t *bands = m->bands;
    for (int i = 0; i < 64; i++) bands[i] = LEG(B_HARDENED_CLAY, 0);
    JRandom r;
    jr_seed(&r, seed);
    noise_perlin_init(&m->band_offset, &r, 1);
    for (int i = 0; i < 64; ++i) {
        i += gr_int(&r, 5) + 1;
        if (i < 64) bands[i] = LEG(B_STAINED_HARDENED_CLAY, 1);
    }
    int n = gr_int(&r, 4) + 2;
    for (int i = 0; i < n; i++) {
        int len = gr_int(&r, 3) + 1, start = gr_int(&r, 64);
        for (int k = 0; start + k < 64 && k < len; k++) bands[start + k] = LEG(B_STAINED_HARDENED_CLAY, 4);
    }
    n = gr_int(&r, 4) + 2;
    for (int i = 0; i < n; i++) {
        int len = gr_int(&r, 3) + 2, start = gr_int(&r, 64);
        for (int k = 0; start + k < 64 && k < len; k++) bands[start + k] = LEG(B_STAINED_HARDENED_CLAY, 12);
    }
    n = gr_int(&r, 4) + 2;
    for (int i = 0; i < n; i++) {
        int len = gr_int(&r, 3) + 1, start = gr_int(&r, 64);
        for (int k = 0; start + k < 64 && k < len; k++) bands[start + k] = LEG(B_STAINED_HARDENED_CLAY, 14);
    }
    n = gr_int(&r, 3) + 3;
    int pos = 0;
    for (int i = 0; i < n; i++) {
        pos += gr_int(&r, 16) + 4;
        for (int k = 0; pos + k < 64 && k < 1; k++) {
            bands[pos + k] = LEG(B_STAINED_HARDENED_CLAY, 0);
            if (pos + k > 1 && gr_bool(&r)) bands[pos + k - 1] = LEG(B_STAINED_HARDENED_CLAY, 8);
            if (pos + k < 63 && gr_bool(&r)) bands[pos + k + 1] = LEG(B_STAINED_HARDENED_CLAY, 8);
        }
    }
    m->have_bands = 1;
}

static uint16_t mesa_band(MesaState *m, int x, int y, int z) {
    (void)z;
    double v = noise_perlin_value(&m->band_offset, (double)x / 512.0, (double)x / 512.0) * 2.0;
    int off = (int)jd2l(floor(v + 0.5));
    return m->bands[((y + off + 64) % 64 + 64) % 64];
}

static void mesa_terrain(ChunkGenerator *g, GenBiome *b, int id, int64_t seed, int sea, JRandom *rand, Primer *p, int x, int z, double noise,
                         uint16_t top_block, uint16_t filler_block) {
    MesaState *m = mesa_for(g, id);
    if (!m->have_bands || m->seed != seed) mesa_generate_bands(m, seed);
    if (!m->have_pillars || m->seed != seed) {
        /* Java seeds the pillar noise with the *previous* BiomeMesa.worldSeed (0 on first use in a session). */
        JRandom r;
        jr_seed(&r, m->have_pillars ? m->seed : 0);
        noise_perlin_init(&m->pillar, &r, 4);
        noise_perlin_init(&m->pillar_roof, &r, 1);
        m->have_pillars = 1;
    }
    m->seed = seed;
    int bryce = b->subtype & 1, forest = (b->subtype & 2) != 0;
    double pillar_top = 0.0;
    if (bryce) {
        int px = (x & -16) + (z & 15);
        int pz = (z & -16) + (x & 15);
        double v = noise_perlin_value(&m->pillar, (double)px * 0.25, (double)pz * 0.25);
        double d3 = fabs(noise) < v ? fabs(noise) : v;
        if (d3 > 0.0) {
            pillar_top = d3 * d3 * 2.5;
            double roof = fabs(noise_perlin_value(&m->pillar_roof, (double)px * 0.001953125, (double)pz * 0.001953125));
            double cap = ceil(roof * 50.0) + 14.0;
            if (pillar_top > cap) pillar_top = cap;
            pillar_top += 64.0;
        }
    }
    int lx = x & 15, lz = z & 15;
    uint16_t top = LEG(B_STAINED_HARDENED_CLAY, 0);
    uint16_t fill = filler_block;
    int n6 = jd2i(noise / 3.0 + 3.0 + gr_double(rand) * 0.25);
    int cosflag = cos(noise / 3.0 * M_PI) > 0.0;
    int depth = -1, sandtop = 0, count = 0;
    int ptop = jd2i(pillar_top);
    for (int y = 255; y >= 0; --y) {
        if (primer_get(p, lz, y, lx) == 0 && y < ptop) primer_set(p, lz, y, lx, LEG(B_STONE, 0));
        if (y <= gr_int(rand, 5)) {
            primer_set(p, lz, y, lx, LEG(B_BEDROCK, 0));
            continue;
        }
        if (count >= 15 && !bryce) continue;
        uint16_t cur = primer_get(p, lz, y, lx);
        /* air and non-stone `continue` before ++n8, so only stone blocks count towards the 15-block limit */
        if (cur == 0) {
            depth = -1;
            continue;
        }
        if (LEG_ID(cur) != B_STONE) continue;
        {
            if (depth == -1) {
                sandtop = 0;
                if (n6 <= 0) {
                    top = 0;
                    fill = LEG(B_STONE, 0);
                } else if (y >= sea - 4 && y <= sea + 1) {
                    top = LEG(B_STAINED_HARDENED_CLAY, 0);
                    fill = filler_block;
                }
                if (y < sea && top == 0) top = LEG(B_WATER, 0);
                depth = n6 + (y - sea > 0 ? y - sea : 0);
                if (y >= sea - 1) {
                    if (forest && y > 86 + n6 * 2) {
                        primer_set(p, lz, y, lx, cosflag ? LEG(B_DIRT, 1) : LEG(B_GRASS, 0));
                    } else if (y > sea + 3 + n6) {
                        uint16_t v = (y < 64 || y > 127) ? LEG(B_STAINED_HARDENED_CLAY, 1)
                                   : (cosflag ? LEG(B_HARDENED_CLAY, 0) : mesa_band(m, x, y, z));
                        primer_set(p, lz, y, lx, v);
                    } else {
                        primer_set(p, lz, y, lx, top_block);
                        sandtop = 1;
                    }
                } else {
                    primer_set(p, lz, y, lx, fill);
                    if (LEG_ID(fill) == B_STAINED_HARDENED_CLAY) primer_set(p, lz, y, lx, LEG(B_STAINED_HARDENED_CLAY, 1));
                }
            } else if (depth > 0) {
                --depth;
                if (sandtop) primer_set(p, lz, y, lx, LEG(B_STAINED_HARDENED_CLAY, 1));
                else primer_set(p, lz, y, lx, mesa_band(m, x, y, z));
            }
        }
        ++count;
    }
    (void)top;
}

/* Biome.genTerrainBlocks and its overrides. The Java writes this.topBlock / this.fillerBlock on the shared Biome
 * instance; here the write lands in the calling generator's own copy (ChunkGenerator.surf), so the value is still
 * read back by generateBiomeTerrain, by MapGenCaves.digBlock and by the decorators, but two generators running at
 * once cannot overwrite each other's surface blocks. */
void biome_gen_terrain_blocks(ChunkGenerator *g, int id, int64_t world_seed, int sea, JRandom *rand, Primer *p, int x, int z, double noise) {
    gen_biomes_init();
    GenBiome *b = biome_get(id);
    if (!b) b = &gen_biomes[BIOME_PLAINS], id = BIOME_PLAINS;
    switch (b->cls) {
    case BC_HILLS:
        g->surf[id].top = LEG(B_GRASS, 0);
        g->surf[id].filler = LEG(B_DIRT, 0);
        if ((noise < -1.0 || noise > 2.0) && b->subtype == HILLS_MUTATED) {
            g->surf[id].top = LEG(B_GRAVEL, 0);
            g->surf[id].filler = LEG(B_GRAVEL, 0);
        } else if (noise > 1.0 && b->subtype != HILLS_EXTRA_TREES) {
            g->surf[id].top = LEG(B_STONE, 0);
            g->surf[id].filler = LEG(B_STONE, 0);
        }
        if (g->track_surf) g->surf_touched[id] = 1;     /* gen_pool.c carries the write over to the server's */
        break;
    case BC_TAIGA:
        if (b->subtype == TAIGA_MEGA || b->subtype == TAIGA_MEGA_SPRUCE) {
            g->surf[id].top = LEG(B_GRASS, 0);
            g->surf[id].filler = LEG(B_DIRT, 0);
            if (noise > 1.75) g->surf[id].top = LEG(B_DIRT, 1);
            else if (noise > -0.95) g->surf[id].top = LEG(B_DIRT, 2);
            if (g->track_surf) g->surf_touched[id] = 1;
        }
        break;
    case BC_SAVANNA:
        if (b->subtype) {
            g->surf[id].top = LEG(B_GRASS, 0);
            g->surf[id].filler = LEG(B_DIRT, 0);
            if (noise > 1.75) {
                g->surf[id].top = LEG(B_STONE, 0);
                g->surf[id].filler = LEG(B_STONE, 0);
            } else if (noise > -0.5) {
                g->surf[id].top = LEG(B_DIRT, 1);
            }
            if (g->track_surf) g->surf_touched[id] = 1;
        }
        break;
    case BC_SWAMP: {
        double d2 = noise_perlin_value(&grass_color_noise, (double)x * 0.25, (double)z * 0.25);
        if (d2 > 0.0) {
            int lx = x & 15, lz = z & 15;
            for (int y = 255; y >= 0; --y) {
                uint16_t cur = primer_get(p, lz, y, lx);
                if (cur == 0) continue;
                if (y != 62 || LEG_ID(cur) == B_WATER) break;
                primer_set(p, lz, y, lx, LEG(B_WATER, 0));
                if (d2 < 0.12) primer_set(p, lz, y + 1, lx, LEG(B_WATERLILY, 0));
                break;
            }
        }
        break;
    }
    case BC_MESA:
        mesa_terrain(g, b, id, world_seed, sea, rand, p, x, z, noise, g->surf[id].top, g->surf[id].filler);
        return;
    default:
        break;
    }
    generate_biome_terrain(b, id, sea, rand, p, x, z, noise, g->surf[id].top, g->surf[id].filler);
}

/* ChunkGenerator.surf starts as the registry defaults; from then on only this generator writes it. */
void biome_surface_init(ChunkGenerator *g) {
    gen_biomes_init();
    for (int i = 0; i < 256; i++) {
        g->surf[i].top = gen_biomes[i].top_block;
        g->surf[i].filler = gen_biomes[i].filler_block;
    }
}

void biome_surface_free(ChunkGenerator *g) {
    for (int i = 0; i < 256; i++) { free(g->mesa[i]); g->mesa[i] = NULL; }
}

/* ------------------------------------------------------------------ block tables */
static const uint8_t MATERIAL_BY_ID[256] = {
    [0] = M_AIR, [1] = M_ROCK, [2] = M_GRASS, [3] = M_GROUND, [4] = M_ROCK, [5] = M_WOOD, [6] = M_PLANTS, [7] = M_ROCK,
    [8] = M_WATER, [9] = M_WATER, [10] = M_LAVA, [11] = M_LAVA, [12] = M_SAND, [13] = M_SAND, [14] = M_ROCK, [15] = M_ROCK,
    [16] = M_ROCK, [17] = M_WOOD, [18] = M_LEAVES, [19] = M_SPONGE, [20] = M_GLASS, [21] = M_ROCK, [22] = M_IRON,
    [23] = M_ROCK, [24] = M_ROCK, [25] = M_WOOD, [26] = M_CLOTH, [27] = M_CIRCUITS, [28] = M_CIRCUITS, [29] = M_PISTON,
    [30] = M_WEB, [31] = M_VINE, [32] = M_VINE, [33] = M_PISTON, [34] = M_PISTON, [35] = M_CLOTH, [36] = M_PISTON,
    [37] = M_PLANTS, [38] = M_PLANTS, [39] = M_PLANTS, [40] = M_PLANTS, [41] = M_IRON, [42] = M_IRON, [43] = M_ROCK,
    [44] = M_ROCK, [45] = M_ROCK, [46] = M_TNT, [47] = M_WOOD, [48] = M_ROCK, [49] = M_ROCK, [50] = M_CIRCUITS,
    [51] = M_FIRE, [52] = M_ROCK, [53] = M_WOOD, [54] = M_WOOD, [55] = M_CIRCUITS, [56] = M_ROCK, [57] = M_IRON,
    [58] = M_WOOD, [59] = M_PLANTS, [60] = M_GROUND, [61] = M_ROCK, [62] = M_ROCK, [63] = M_WOOD, [64] = M_WOOD,
    [65] = M_CIRCUITS, [66] = M_CIRCUITS, [67] = M_ROCK, [68] = M_WOOD, [69] = M_CIRCUITS, [70] = M_ROCK, [71] = M_IRON,
    [72] = M_WOOD, [73] = M_ROCK, [74] = M_ROCK, [75] = M_CIRCUITS, [76] = M_CIRCUITS, [77] = M_CIRCUITS, [78] = M_SNOW,
    [79] = M_ICE, [80] = M_CRAFTED_SNOW, [81] = M_CACTUS, [82] = M_CLAY, [83] = M_PLANTS, [84] = M_WOOD, [85] = M_WOOD,
    [86] = M_GOURD, [87] = M_ROCK, [88] = M_SAND, [89] = M_GLASS, [90] = M_PORTAL, [91] = M_GOURD, [92] = M_CAKE,
    [93] = M_CIRCUITS, [94] = M_CIRCUITS, [95] = M_GLASS, [96] = M_WOOD, [97] = M_CLAY, [98] = M_ROCK, [99] = M_WOOD,
    [100] = M_WOOD, [101] = M_IRON, [102] = M_GLASS, [103] = M_GOURD, [104] = M_PLANTS, [105] = M_PLANTS, [106] = M_VINE,
    [107] = M_WOOD, [108] = M_ROCK, [109] = M_ROCK, [110] = M_GRASS, [111] = M_PLANTS, [112] = M_ROCK, [113] = M_ROCK,
    [114] = M_ROCK, [115] = M_PLANTS, [116] = M_ROCK, [117] = M_IRON, [118] = M_IRON, [119] = M_PORTAL, [120] = M_ROCK,
    [121] = M_ROCK, [122] = M_DRAGON_EGG, [123] = M_REDSTONE_LIGHT, [124] = M_REDSTONE_LIGHT, [125] = M_WOOD,
    [126] = M_WOOD, [127] = M_PLANTS, [128] = M_ROCK, [129] = M_ROCK, [130] = M_ROCK, [131] = M_CIRCUITS,
    [132] = M_CIRCUITS, [133] = M_IRON, [134] = M_WOOD, [135] = M_WOOD, [136] = M_WOOD, [137] = M_IRON, [138] = M_GLASS,
    [139] = M_ROCK, [140] = M_CIRCUITS, [141] = M_PLANTS, [142] = M_PLANTS, [143] = M_CIRCUITS, [144] = M_CIRCUITS,
    [145] = M_ANVIL, [146] = M_WOOD, [147] = M_IRON, [148] = M_IRON, [149] = M_CIRCUITS, [150] = M_CIRCUITS,
    [151] = M_WOOD, [152] = M_IRON, [153] = M_ROCK, [154] = M_IRON, [155] = M_ROCK, [156] = M_ROCK, [157] = M_CIRCUITS,
    [158] = M_ROCK, [159] = M_ROCK, [160] = M_GLASS, [161] = M_LEAVES, [162] = M_WOOD, [163] = M_WOOD, [164] = M_WOOD,
    [165] = M_CLAY, [166] = M_BARRIER, [167] = M_IRON, [168] = M_ROCK, [169] = M_GLASS, [170] = M_GRASS,
    [171] = M_CARPET, [172] = M_ROCK, [173] = M_ROCK, [174] = M_PACKED_ICE, [175] = M_VINE, [176] = M_WOOD,
    [177] = M_WOOD, [178] = M_WOOD, [179] = M_ROCK, [180] = M_ROCK, [181] = M_ROCK, [182] = M_ROCK, [183] = M_WOOD,
    [184] = M_WOOD, [185] = M_WOOD, [186] = M_WOOD, [187] = M_WOOD, [188] = M_WOOD, [189] = M_WOOD, [190] = M_WOOD,
    [191] = M_WOOD, [192] = M_WOOD, [193] = M_WOOD, [194] = M_WOOD, [195] = M_WOOD, [196] = M_WOOD, [197] = M_WOOD,
    [198] = M_CIRCUITS, [199] = M_PLANTS, [200] = M_PLANTS, [201] = M_ROCK, [202] = M_ROCK, [203] = M_ROCK,
    [204] = M_ROCK, [205] = M_ROCK, [206] = M_ROCK, [207] = M_PLANTS, [208] = M_GROUND, [209] = M_PORTAL, [210] = M_IRON,
    [211] = M_IRON, [212] = M_ICE, [213] = M_ROCK, [214] = M_GRASS, [215] = M_ROCK, [216] = M_ROCK,
    [217] = M_STRUCTURE_VOID, [218] = M_ROCK, [219] = M_ROCK, [220] = M_ROCK, [221] = M_ROCK, [222] = M_ROCK,
    [223] = M_ROCK, [224] = M_ROCK, [225] = M_ROCK, [226] = M_ROCK, [227] = M_ROCK, [228] = M_ROCK, [229] = M_ROCK,
    [230] = M_ROCK, [231] = M_ROCK, [232] = M_ROCK, [233] = M_ROCK, [234] = M_ROCK, [235] = M_ROCK, [236] = M_ROCK,
    [237] = M_ROCK, [238] = M_ROCK, [239] = M_ROCK, [240] = M_ROCK, [241] = M_ROCK, [242] = M_ROCK, [243] = M_ROCK,
    [244] = M_ROCK, [245] = M_ROCK, [246] = M_ROCK, [247] = M_ROCK, [248] = M_ROCK, [249] = M_ROCK, [250] = M_ROCK,
    [251] = M_ROCK, [252] = M_SAND, [253] = M_AIR, [254] = M_AIR, [255] = M_IRON,
};

/* A block these tables do not know - a mod's, at an id vanilla leaves free (253, 254, 256 up) - is read by what the
 * engine registered for it, as vanilla's generator reads every block through its Material and Block fields: a Forge
 * mod's rubber wood is wood and its leaves are leaves to a tree or a snow layer generated beside them, not air. An
 * id with no block is air. */
static int gen_vanilla_id(int id) { return (id >= 0 && id <= 252) || id == 255; }
static const Block *gen_mod_block(int id) { return id > 0 && id < 4096 && !gen_vanilla_id(id) ? BLOCKS[id] : NULL; }

/* the engine's materials (block.c MAT_*) by name, in GenMaterial's order: by name rather than by address, so that the
 * generator still links without the block registry (tests/test_gen.c) */
static const char *const GEN_MATERIAL_NAMES[] = {
    "air", "grass", "ground", "wood", "rock", "iron", "anvil", "water", "lava", "leaves", "plants", "vine", "sponge",
    "cloth", "fire", "sand", "circuits", "carpet", "glass", "redstone_light", "tnt", "coral", "ice", "packed_ice",
    "snow", "crafted_snow", "cactus", "clay", "gourd", "dragon_egg", "portal", "cake", "web", "piston", "barrier",
    "structure_void",
};

GenMaterial gen_material(int id) {
    if (gen_vanilla_id(id)) return (GenMaterial)MATERIAL_BY_ID[id];
    const Block *b = gen_mod_block(id);
    if (b && b->material && b->material->name)
        for (int i = 0; i < (int)(sizeof GEN_MATERIAL_NAMES / sizeof GEN_MATERIAL_NAMES[0]); i++)
            if (!strcmp(GEN_MATERIAL_NAMES[i], b->material->name)) return (GenMaterial)i;
    return M_AIR;
}

/* Forge's Block.isWood, which WorldGenAbstractTree.isReplaceable adds to canGrowInto: vanilla's logs are known to the
 * generator by id; a mod's block says so itself (IndustrialCraft's rubber wood) */
int gen_is_wood(int id) {
    const Block *b = gen_mod_block(id);
    return b && (b->flags & BF_WOOD);
}

int gen_mat_solid(GenMaterial m) {
    switch (m) {
    case M_AIR: case M_FIRE: case M_STRUCTURE_VOID: case M_WATER: case M_LAVA: case M_PLANTS: case M_VINE:
    case M_CIRCUITS: case M_CARPET: case M_SNOW: case M_PORTAL:
        return 0;
    default: return 1;
    }
}
int gen_mat_liquid(GenMaterial m) { return m == M_WATER || m == M_LAVA; }
int gen_mat_blocks_movement(GenMaterial m) { return m != M_WEB && gen_mat_solid(m); }
int gen_mat_replaceable(GenMaterial m) {
    return m == M_AIR || m == M_FIRE || m == M_STRUCTURE_VOID || m == M_WATER || m == M_LAVA || m == M_VINE || m == M_SNOW;
}
int gen_mat_opaque(GenMaterial m) {
    return !(m == M_LEAVES || m == M_GLASS || m == M_TNT || m == M_ICE || m == M_SNOW || m == M_AIR || m == M_FIRE ||
             m == M_STRUCTURE_VOID || m == M_WATER || m == M_LAVA || m == M_PLANTS || m == M_VINE || m == M_CIRCUITS ||
             m == M_CARPET || m == M_PORTAL);
}

/* Block.isFullCube / isNormalCube (legacy id + meta) */
int gen_is_full_cube(int id, int meta) {
    if (!gen_vanilla_id(id)) {
        const Block *b = gen_mod_block(id);
        return b ? b->cls->is_full_cube(b, block_state_from_legacy(id, meta & 15)) : 0;
    }
    switch (id) {
    case B_AIR: case B_SAPLING: case B_FLOWING_WATER: case B_WATER: case B_FLOWING_LAVA: case B_LAVA: case B_BED:
    case B_GOLDEN_RAIL: case 28: case 29: case B_WEB: case B_TALLGRASS: case B_DEADBUSH: case 33: case 34: case 36:
    case B_YELLOW_FLOWER: case B_RED_FLOWER: case B_BROWN_MUSHROOM: case B_RED_MUSHROOM: case B_STONE_SLAB:
    case B_TORCH: case B_FIRE: case B_OAK_STAIRS: case B_CHEST: case B_REDSTONE_WIRE: case B_WHEAT: case B_FARMLAND:
    case B_STANDING_SIGN: case B_WOODEN_DOOR: case B_LADDER: case B_RAIL: case B_STONE_STAIRS: case B_WALL_SIGN:
    case B_LEVER: case B_STONE_PRESSURE_PLATE: case B_IRON_DOOR: case B_WOODEN_PRESSURE_PLATE: case 75:
    case B_REDSTONE_TORCH: case B_STONE_BUTTON: case B_SNOW_LAYER: case B_CACTUS: case B_REEDS: case B_FENCE:
    case B_PORTAL: case 92: case 93: case 94: case B_TRAPDOOR: case B_IRON_BARS: case B_GLASS_PANE: case B_PUMPKIN_STEM:
    case B_MELON_STEM: case B_VINE: case B_FENCE_GATE: case B_BRICK_STAIRS: case B_STONE_BRICK_STAIRS:
    case B_WATERLILY: case B_NETHER_BRICK_FENCE: case B_NETHER_BRICK_STAIRS: case B_NETHER_WART: case 116:
    case B_BREWING_STAND: case B_CAULDRON: case B_END_PORTAL: case B_END_PORTAL_FRAME: case B_DRAGON_EGG:
    case B_WOODEN_SLAB: case B_COCOA: case B_SANDSTONE_STAIRS: case 130: case B_TRIPWIRE_HOOK: case B_TRIPWIRE:
    case B_SPRUCE_STAIRS: case B_BIRCH_STAIRS: case B_JUNGLE_STAIRS: case B_BEACON: case B_COBBLESTONE_WALL:
    case B_FLOWER_POT: case B_CARROTS: case B_POTATOES: case 143: case B_SKULL: case 145: case 146: case 147: case 148:
    case 149: case 150: case 151: case B_HOPPER: case 156: case 157: case 160: case B_ACACIA_STAIRS:
    case B_DARK_OAK_STAIRS: case B_BARRIER: case 167: case B_CARPET: case B_DOUBLE_PLANT: case 176: case 177: case 178:
    case 180: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189: case 190: case 191:
    case 192: case 193: case 194: case 195: case 196: case 197: case B_END_ROD: case B_CHORUS_PLANT:
    case B_CHORUS_FLOWER: case B_PURPUR_STAIRS: case B_PURPUR_SLAB: case 207: case B_GRASS_PATH: case B_END_GATEWAY:
    case B_STRUCTURE_VOID: case 219: case 220: case 221: case 222: case 223: case 224: case 225: case 226: case 227:
    case 228: case 229: case 230: case 231: case 232: case 233: case 234:
        return 0;
    case B_LEAVES: case B_LEAVES2: return 1;
    default: (void)meta; return 1;
    }
}

/* getBlockFaceShape(UP) == SOLID (for BlockSnow.canPlaceBlockAt / isTopSolid) */
int gen_face_up_solid(int id, int meta) {
    switch (id) {
    case B_STONE_SLAB: case B_WOODEN_SLAB: case 182: case B_PURPUR_SLAB: return (meta & 8) != 0;
    case B_OAK_STAIRS: case B_STONE_STAIRS: case B_BRICK_STAIRS: case B_STONE_BRICK_STAIRS: case B_NETHER_BRICK_STAIRS:
    case B_SANDSTONE_STAIRS: case B_SPRUCE_STAIRS: case B_BIRCH_STAIRS: case B_JUNGLE_STAIRS: case 156:
    case B_ACACIA_STAIRS: case B_DARK_OAK_STAIRS: case 180: case B_PURPUR_STAIRS:
        return (meta & 4) != 0;
    case B_SNOW_LAYER: return 0;
    case B_LEAVES: case B_LEAVES2: case B_GLASS: case B_STAINED_GLASS: case B_ICE: case B_PACKED_ICE: case B_GLOWSTONE:
    case B_SEA_LANTERN: case B_BEACON: return 1;
    case B_HOPPER: case B_CAULDRON: return 0;
    case B_FARMLAND: case B_GRASS_PATH: return 0;
    case 29: case 33: return !(meta & 8) || (meta & 7) == 0;   /* BlockPistonBase: retracted, or facing down */
    case 34: return (meta & 7) == 1;                           /* BlockPistonExtension: SOLID on its facing side */
    case B_TRAPDOOR: case 167: return (meta & 8) && !(meta & 4);   /* BlockTrapDoor: top half and closed */
    /* (a closed shulker box is SOLID too, from its tile entity; generation never places one) */
    default: return gen_is_full_cube(id, meta);
    }
}

/* Block.fullBlock: the default state's isOpaqueCube() at construction (IBlockState.isFullBlock) */
int gen_full_block(int id) {
    if (!gen_vanilla_id(id)) {
        const Block *b = gen_mod_block(id);
        return b && (b->flags & BF_FULL_BLOCK);
    }
    switch (id) {
    case 0: case 6: case 8: case 9: case 10: case 11: case 20: case 26: case 27: case 28: case 30: case 31: case 32:
    case 34: case 36: case 37: case 38: case 39: case 40: case 44: case 50: case 51: case 52: case 53: case 54: case 55:
    case 59: case 60: case 63: case 64: case 65: case 66: case 67: case 68: case 69: case 70: case 71: case 72: case 75:
    case 76: case 77: case 78: case 79: case 81: case 83: case 85: case 90: case 92: case 93: case 94: case 95: case 96:
    case 101: case 102: case 104: case 105: case 106: case 107: case 108: case 109: case 111: case 113: case 114:
    case 115: case 116: case 117: case 118: case 119: case 120: case 122: case 126: case 127: case 128: case 130:
    case 131: case 132: case 134: case 135: case 136: case 138: case 139: case 140: case 141: case 142: case 143:
    case 144: case 145: case 146: case 147: case 148: case 149: case 150: case 151: case 154: case 156: case 157:
    case 160: case 163: case 164: case 165: case 166: case 167: case 171: case 175: case 176: case 177: case 178:
    case 180: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189: case 190: case 191:
    case 192: case 193: case 194: case 195: case 196: case 197: case 198: case 199: case 200: case 203: case 205:
    case 207: case 208: case 209: case 212: case 217:
        return 0;
    default:
        return !(id >= 219 && id <= 234) && id < 256;
    }
}

/* Block.lightOpacity: fullBlock ? 255 : 0 unless set explicitly */
int gen_light_opacity(int id) {
    if (!gen_vanilla_id(id)) {
        const Block *b = gen_mod_block(id);
        return b ? b->light_opacity : 0;
    }
    switch (id) {
    case B_FLOWING_WATER: case B_WATER: case B_ICE: case 212: return 3;
    case B_LEAVES: case B_LEAVES2: case B_WEB: return 1;
    case B_SNOW_LAYER: case B_CARPET: case 145: case 116: return 0;
    case B_FARMLAND: case B_GRASS_PATH: return 255;
    case B_STONE_SLAB: case B_WOODEN_SLAB: case 182: case B_PURPUR_SLAB: return 255;
    default:
        if (id >= 0 && id < 256 && (id == 53 || id == 67 || id == 108 || id == 109 || id == 114 || id == 128 || id == 134 ||
                                    id == 135 || id == 136 || id == 156 || id == 163 || id == 164 || id == 180 || id == 203))
            return 255;
        return gen_full_block(id) ? 255 : 0;
    }
}

/* Block.lightValue */
int gen_light_value(int id) {
    if (!gen_vanilla_id(id)) {
        const Block *b = gen_mod_block(id);
        return b ? b->light_value : 0;
    }
    switch (id) {
    case 10: case 11: case 51: case 89: case 91: case 119: case 124: case 138: case 169: case 209: return 15;
    case 50: case 198: return 14;
    case 62: return 13;
    case 90: return 11;
    case 74: case 150: return 9;
    case 76: case 130: return 7;
    case 213: return 3;
    case 39: case 117: case 120: case 122: return 1;
    default: return 0;
    }
}

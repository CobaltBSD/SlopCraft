/* gen.h - world generation (ChunkGeneratorOverworld/Flat/Hell/End, BiomeProvider, populators). */
#ifndef SC_GEN_H
#define SC_GEN_H

#include <stdint.h>
#include "mathx.h"   /* JRandom */

struct World;
struct Chunk;
typedef struct ChunkGenerator ChunkGenerator;

/* generator_name: level.dat generatorName ("default", "flat", "largeBiomes", "amplified", "customized",
 * "default_1_1", "debug_all_block_states"). dimension: 0, -1, 1. */
ChunkGenerator *gen_create(const char *generator_name, const char *options, int64_t seed, int dimension, int map_features);
void  gen_destroy(ChunkGenerator *g);
/* Generates terrain for a chunk (ChunkGenerator.generateChunk), NOT populated. Returns malloc'd Chunk
 * with sections, biomes filled; heightmap/light computed by the caller. */
struct Chunk *gen_generate_chunk(ChunkGenerator *g, struct World *w, int cx, int cz);
/* The structure-start warm-up that ChunkGenerator*.generateChunk does inline. Call it immediately before
 * gen_generate_chunk, on the thread that owns the world: it mutates the shared structure maps, reads live chunks
 * and touches the structure data files, none of which is safe on a worker. */
void  gen_warm_structures(ChunkGenerator *g, struct World *w, int cx, int cz);
/* Force every lazy init the generator path has (biome registry, simplex constants, light tables, the data fixer,
 * region.c's mutexes) on the calling thread. gen_create calls it; call it directly before starting any worker that
 * will generate, so no worker is ever the first to touch one of them. */
void  gen_prewarm(void);
/* Chunk.populate(IChunkProvider, IChunkGenerator) logic: called after chunk (cx,cz) is loaded; populates
 * any chunk in the 2x2 neighbourhoods that now has all neighbours loaded and is not terrain_populated. */
void  gen_populate_around(ChunkGenerator *g, struct World *w, int cx, int cz);
/* IChunkGenerator.recreateStructures: ChunkProviderServer.loadChunk calls it for every chunk read from disk so the
 * structure starts around it exist again (needed before neighbouring chunks populate, and for /locate, witch-hut
 * and fortress spawn lists). Call it right after a saved chunk is loaded, before gen_populate_around. */
void  gen_recreate_structures(ChunkGenerator *g, struct World *w, int cx, int cz);
int   gen_biome_at(ChunkGenerator *g, int x, int z);          /* BiomeProvider.getBiome */
/* BiomeProvider.getBiomes at block resolution; a 16x16 request aligned to a chunk takes the batched path */
void  gen_provider_biomes(ChunkGenerator *g, int x, int z, int w, int h, int *out);
/* World.findNearestStructure / IChunkGenerator.getNearestStructurePos (findUnexplored = false).
 * name: "Stronghold", "Mansion", "Monument", "Village", "Mineshaft", "Temple", "Fortress", "EndCity".
 * Strongholds use MapGenStronghold's precomputed ring positions, everything else scans outward like vanilla.
 * On success writes the centre of the structure chunk ((cx << 4) + 8) to *out_x / *out_z and returns 1;
 * returns 0 when the name does not belong to this generator or nothing was found. w may be NULL. */
int   structs_find_nearest(ChunkGenerator *g, struct World *w, const char *name, int x, int z, int *out_x, int *out_z);
/* MapGenStructure.isPositionInStructure / MapGenScatteredFeature.isSwampHut: a containment test against the starts
 * already in the structure map. getPossibleCreatures uses these; structs_find_nearest is the outward scan behind
 * /locate and the eye of ender and is far too slow to call per spawn attempt. */
int   structs_position_in_structure(ChunkGenerator *g, struct World *w, const char *name, int x, int y, int z);
int   structs_inside_structure(ChunkGenerator *g, struct World *w, const char *name, int x, int y, int z); /* isInsideStructure: within a component */
int   structs_is_swamp_hut(ChunkGenerator *g, struct World *w, int x, int y, int z);
/* [entities] The same with World.findNearestStructure's findUnexplored (EntityVillager.TreasureMapForEmeralds): a
 * candidate whose chunk generated(w, cx, cz) reports as already generated is skipped (spaced structures only), and
 * world_rand (World.rand, may be NULL) ends in the state vanilla's World.setRandomSeed calls leave it in. */
int   structs_find_nearest_ex(ChunkGenerator *g, struct World *w, const char *name, int x, int z, int unexplored,
                              int (*generated)(struct World *w, int cx, int cz), JRandom *world_rand, int *out_x, int *out_z);
void  gen_find_spawn(ChunkGenerator *g, struct World *w, int *x, int *y, int *z);
/* Chunk.checkLight(): the whole-chunk sky-light sweep run after generation, and again from Chunk.onTick for a
 * populated chunk whose light did not finish. Returns 1 when the chunk is fully lit (Chunk.isLightPopulated). */
int   gen_chunk_check_light(ChunkGenerator *g, struct World *w, struct Chunk *c);
/* MapStorage.saveAllData for the structure data of this generator (MapGenStructureData): every structure type whose
 * starts changed since the last save is written to <world>/data/<Name>.dat ("Village", "Mineshaft", "Stronghold",
 * "Temple", "Monument", "Mansion", "Fortress", "EndCity"; all dimensions share <world>/data like vanilla's shared
 * MapStorage). Call on every world save. Does nothing for worlds without a directory or read-only worlds. The files
 * are read lazily, when the generator first uses a structure type with a world (initializeStructureData). */
void  structs_save_data(ChunkGenerator *g, struct World *w);
/* how structs_save_data writes a data/<Name>.dat file: NULL writes it at once (tests), world.c queues it on the chunk
 * writer thread (world_write_nbt_file) */
struct Nbt;
extern void (*structs_file_writer)(const char *path, const struct Nbt *root, int via_tmp);
/* Test hooks. structs_start_nbt: writeStructureComponentsToNBT(cx, cz) of the start at chunk (cx, cz) in the named
 * structure map (vanilla key order), NULL if there is none; free with nbt_free. structs_loaded_starts: starts the
 * named type read from its data file. structs_debug_reload_starts: replaces every start in every map by the start
 * read back from its own NBT (keeping isSizeableStructure, monuments marked not created), returns how many, and
 * counts in *mismatches the starts whose NBT written again differs from the first. */
struct Nbt;
struct Nbt *structs_start_nbt(ChunkGenerator *g, const char *name, int cx, int cz);
int   structs_loaded_starts(ChunkGenerator *g, const char *name);
int   structs_debug_reload_starts(ChunkGenerator *g, int *mismatches);
/* WorldServer.createBonusChest: call once after the spawn point is set when a new world is created with the
 * "Bonus Chest" option (WorldSettings.isBonusChestEnabled). Uses World.rand like vanilla. */
void  gen_create_bonus_chest(struct World *w);
/* Structure blocks (TileEntityStructure.load): Template.read(root) + addBlocksToWorldChunk at (x, y, z) with the
 * vanilla Mirror / Rotation ordinals, ignoreEntities, structure blocks placed and, when integrity < 1, setIntegrity +
 * setSeed(seed). root is a structures/<name>.nbt compound. Returns 1 when the template was placed. */
struct Nbt;
int   gen_template_place_nbt(struct World *w, const struct Nbt *root, int x, int y, int z, int mirror, int rotation,
                             int ignore_entities, float integrity, int64_t seed);

#endif

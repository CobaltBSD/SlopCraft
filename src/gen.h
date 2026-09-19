/* gen.h - world generation (ChunkGeneratorOverworld/Flat/Hell/End, BiomeProvider, populators). */
#ifndef SC_GEN_H
#define SC_GEN_H

#include <stdint.h>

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
/* Chunk.populate(IChunkProvider, IChunkGenerator) logic: called after chunk (cx,cz) is loaded; populates
 * any chunk in the 2x2 neighbourhoods that now has all neighbours loaded and is not terrain_populated. */
void  gen_populate_around(ChunkGenerator *g, struct World *w, int cx, int cz);
/* IChunkGenerator.recreateStructures: ChunkProviderServer.loadChunk calls it for every chunk read from disk so the
 * structure starts around it exist again (needed before neighbouring chunks populate, and for /locate, witch-hut
 * and fortress spawn lists). Call it right after a saved chunk is loaded, before gen_populate_around. */
void  gen_recreate_structures(ChunkGenerator *g, struct World *w, int cx, int cz);
int   gen_biome_at(ChunkGenerator *g, int x, int z);          /* BiomeProvider.getBiome */
/* World.findNearestStructure / IChunkGenerator.getNearestStructurePos (findUnexplored = false).
 * name: "Stronghold", "Mansion", "Monument", "Village", "Mineshaft", "Temple", "Fortress", "EndCity".
 * Strongholds use MapGenStronghold's precomputed ring positions, everything else scans outward like vanilla.
 * On success writes the centre of the structure chunk ((cx << 4) + 8) to *out_x / *out_z and returns 1;
 * returns 0 when the name does not belong to this generator or nothing was found. w may be NULL. */
int   structs_find_nearest(ChunkGenerator *g, struct World *w, const char *name, int x, int z, int *out_x, int *out_z);
void  gen_find_spawn(ChunkGenerator *g, struct World *w, int *x, int *y, int *z);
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

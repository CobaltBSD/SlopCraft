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
 * with sections, biomes filled; heightmap/light computed by the caller. Takes the chunk a worker already generated
 * when gen_prefetch asked for it (gen_pool.c), with the same result and the same generator state afterwards. */
struct Chunk *gen_generate_chunk(ChunkGenerator *g, struct World *w, int cx, int cz);
/* The chunk provider's owner names the chunks it is about to ask for, in the order it will ask (gen_pool.c): a
 * worker thread generates them meanwhile. gen_prefetch_round starts a new round of names; what has not been named
 * again for a while is dropped. A no-op for a generator the pool cannot run and with SC_GEN_WORKERS=0. */
void  gen_prefetch_round(ChunkGenerator *g);
void  gen_prefetch(ChunkGenerator *g, int cx, int cz);
/* The same for a chunk that is saved: a worker reads, inflates and parses it, and world_get_chunk takes the tree
 * (gen_pool_take_read; *found says whether there was a read ahead at all). */
struct Nbt;
void  gen_prefetch_read(ChunkGenerator *g, const char *region_dir, int cx, int cz);
struct Nbt *gen_pool_take_read(ChunkGenerator *g, int cx, int cz, int *found);
extern struct Nbt *(*gen_pool_read_fn)(const char *region_dir, int cx, int cz);
/* world.c's Chunk.generateSkylightMap for a chunk no World holds yet, which a worker then runs after generating
 * it, with the sky light of the World the chunk is for (gen_pool_set_sky) */
extern void (*gen_pool_light_fn)(struct Chunk *c, int has_sky_light);
void  gen_pool_set_sky(ChunkGenerator *g, int has_sky_light);
/* world.c's World.notifyNeighborsRespectDebug(pos, block, false) - the six neighbours' neighborChanged - which
 * Template.addBlocksToWorld runs over a placed template; NULL (nothing notified) where no World runs block logic */
extern void (*gw_notify_neighbors_fn)(struct World *w, int x, int y, int z, int block_id);
/* [blocks] world.c's TileEntity.markDirty of the tile entity at x/y/z, if one stands there (the chunk modified, the
 * comparators told), which the same pass runs for every template block with tile entity data; NULL: nothing */
extern void (*gw_tile_mark_dirty_fn)(struct World *w, int x, int y, int z);
/* world.c's World.immediateBlockTick(pos, block.getDefaultState(), rand) for the population's springs, with the real
 * block logic; NULL where no World runs it, and gen_features.c emulates the liquids' part of it instead */
extern void (*gw_immediate_tick_fn)(struct World *w, int x, int y, int z, int block_id, JRandom *rand);
/* the pool's counters since the last call (SC_TICKLOG) */
void  gen_pool_stats(ChunkGenerator *g, int *hits, int *stolen, int *waited, int *missed, int *dropped, double *wait_s);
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

/* ChunkGenerator*.populate alone, as IChunkGenerator.populate(x, z) (a mod may call it): the decoration, without the
 * populated flag, the light pass or the mods' generators Chunk.populate adds */
void  gen_populate_raw(ChunkGenerator *g, struct World *w, int cx, int cz);
/* IChunkGenerator.generateStructures (the overworld's ocean monument over a chunk populated before): 1 when one was */
int   gen_generate_structures_at(ChunkGenerator *g, struct World *w, struct Chunk *c);
/* Forge's TerrainGen.saplingGrowTree, which BlockSapling.generateTree begins with: 0 when a handler denied the tree */
int   gen_sapling_grow_tree_event(struct World *w, JRandom *r, int x, int y, int z);
int   gen_chunk_populating(struct World *w, int cx, int cz);
/* a front end's logger for a cascade (Forge's Chunk.logCascadingWorldGeneration): chunk (cx, cz) of w is about to
 * be populated while (populating_cx, populating_cz) is; NULL without one */
extern void (*g_gen_cascade_hook)(struct World *w, int cx, int cz, int populating_cx, int populating_cz);
/* Called before each populate gen_populate_around runs (of a chunk not yet populated) when no populate is in
 * progress around it, so the world is whole there (server_chunks.c lets a client waiting for the mods' tick lock in
 * at that point when the chunk map is loading: after the chunk's generate, between two populates, each of a mod's
 * dimension tens of milliseconds). NULL: nothing. */
extern void (*g_gen_between_populates_hook)(void);
/* IChunkGenerator.recreateStructures: ChunkProviderServer.loadChunk calls it for every chunk read from disk so the
 * structure starts around it exist again (needed before neighbouring chunks populate, and for /locate, witch-hut
 * and fortress spawn lists). Call it right after a saved chunk is loaded, before gen_populate_around. */
void  gen_recreate_structures(ChunkGenerator *g, struct World *w, int cx, int cz);
int   gen_biome_at(ChunkGenerator *g, int x, int z);          /* BiomeProvider.getBiome */
/* render_lod.c (a mod's horizon): the terrain's height (top solid block's y + 1, or the sea's surface), its top block
 * (legacy id << 4 | meta) and its biome at `count` points (x, z), from the overworld's density field and biomes at the
 * points' 4-block grid points, or a flat world's layers - nothing generated, nothing written. 0 for a generator that
 * cannot say without generating (the Nether's, the End's, a mod's). Thread-safe on a generator of the caller's own. */
int   gen_lod_heights(ChunkGenerator *g, const int *xs, const int *zs, int count, int *heights, uint16_t *tops, int *biomes);
int   gen_sea_level(const ChunkGenerator *g);              /* World.getSeaLevel as the generator set it; 63 without */
/* BiomeProvider.getBiomes at block resolution; a 16x16 request aligned to a chunk takes the batched path */
void  gen_provider_biomes(ChunkGenerator *g, int x, int z, int w, int h, int *out);
/* World.findNearestStructure / IChunkGenerator.getNearestStructurePos (findUnexplored = false).
 * name: "Stronghold", "Mansion", "Monument", "Village", "Mineshaft", "Temple", "Fortress", "EndCity".
 * Strongholds use MapGenStronghold's precomputed ring positions, everything else scans outward like vanilla.
 * On success writes the centre of the structure chunk ((cx << 4) + 8) to *out_x / *out_z and returns 1;
 * returns 0 when the generator has no such MapGenStructure or nothing was found, and -1 where vanilla's lookup throws
 * (a stronghold or fortress generator whose world is still null; /locate says commands.generic.exception).
 * The overworld answers for every type whatever its customized use* settings, like ChunkGeneratorOverworld; a flat
 * world only for the structures its preset names, and only with structures on. w may be NULL. */
int   structs_find_nearest(ChunkGenerator *g, struct World *w, const char *name, int x, int z, int *out_x, int *out_z);
/* MapGenStructure.isPositionInStructure (the start's box) / IChunkGenerator.isInsideStructure (a component's box; false
 * while the MapGenStructure has no world) / MapGenScatteredFeature.isSwampHut: containment tests against the starts
 * already in the structure map. structs_find_nearest is the outward scan behind /locate and the eye of ender and is
 * far too slow to call per spawn attempt. */
int   structs_position_in_structure(ChunkGenerator *g, struct World *w, const char *name, int x, int y, int z);
int   structs_inside_structure(ChunkGenerator *g, struct World *w, const char *name, int x, int y, int z); /* isInsideStructure: within a component */
int   structs_is_swamp_hut(ChunkGenerator *g, struct World *w, int x, int y, int z);
/* The structure half of IChunkGenerator.getPossibleCreatures(MONSTER, pos): which spawn list replaces the biome's
 * (the overworld's swamp huts and, with useMonuments, ocean monuments; the Nether's fortresses), per generator. */
enum { STRUCT_MOBS_NONE, STRUCT_MOBS_SWAMP_HUT, STRUCT_MOBS_MONUMENT, STRUCT_MOBS_FORTRESS };
int   structs_possible_creatures(ChunkGenerator *g, struct World *w, int x, int y, int z);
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
/* The save's TemplateManager (one per save directory, shared by every dimension, the generator and the structure
 * blocks; keyed by the resource path alone). gen_templates_get is TemplateManager.get(server, name): the cached
 * template, else <world>/structures/<path>.nbt when it exists, else the jar's assets/<namespace>/structures/<path>.nbt,
 * each through the STRUCTURE data fixer; NULL (and nothing cached) when none can be read. gen_templates_put replaces
 * the template under name's path with root (takes it; Template.takeBlocksFromWorld on the cached template), and
 * gen_templates_remove is TemplateManager.remove. The generator's fossils and igloos read through the same cache
 * (the save's folder first); end city and mansion pieces ask with a null server, i.e. the cache or the jar. */
const struct Nbt *gen_templates_get(struct World *w, const char *name);
void  gen_templates_put(struct World *w, const char *name, struct Nbt *root);
void  gen_templates_remove(struct World *w, const char *name);

/* [luastruct] MapGenStructure.structureMap's order for a mod's structure (gen_structures.c): fastutil's
 * Long2ObjectOpenHashMap(1024) of ChunkPos.asLong keys, as the vanilla structures' maps are emulated; the starts put
 * in recursiveGenerate's order, listed (x, z pairs, max of them) in values()' order */
typedef struct GenStructOrder GenStructOrder;
GenStructOrder *gen_struct_order_new(void);
void gen_struct_order_put(GenStructOrder *o, int cx, int cz);
int  gen_struct_order_size(const GenStructOrder *o);
int  gen_struct_order_list(const GenStructOrder *o, int *xz, int max);
void gen_struct_order_free(GenStructOrder *o);

#endif

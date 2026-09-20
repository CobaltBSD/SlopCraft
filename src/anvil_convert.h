/* anvil_convert.h - AnvilSaveConverter: McRegion (.mcr, save version 19132) -> Anvil (.mca, 19133) world conversion
 * (Minecraft 1.12.2 net.minecraft.world.chunk.storage.AnvilSaveConverter / ChunkLoader / NibbleArrayReader). */
#ifndef SC_ANVIL_CONVERT_H
#define SC_ANVIL_CONVERT_H

#include "util.h"

#define ANVIL_SAVE_VERSION 19133
#define MCREGION_SAVE_VERSION 19132

/* IProgressUpdate.setLoadingProgress: 0..100, called exactly where convertMapFormat / convertFile / convertChunks
 * call it */
typedef void (*AnvilProgressFn)(void *ctx, int percent);

/* WorldInfo.getSaveVersion of SaveFormatOld.getWorldInfo (level.dat, else level.dat_old; a missing "version" is 0).
 * Returns -1 when the world has no readable level.dat. */
int anvil_save_version(const char *world_dir);
/* AnvilSaveConverter.isOldMapFormat: a readable world whose save version is not 19133 */
int anvil_is_old_map_format(const char *world_dir);
/* AnvilSaveConverter.convertMapFormat: converts region/, DIM-1/region and DIM1/region *.mcr into .mca (the .mcr files
 * are kept), renames level.dat to level.dat_mcr and writes level.dat with version 19133 (DEFAULT_1_1 becomes
 * DEFAULT). Returns 0 only when the world info cannot be read. progress may be NULL. */
int anvil_convert_map_format(const char *world_dir, AnvilProgressFn progress, void *ctx);

/* The converter's BiomeProvider: BiomeProviderSingle(biome) when single_biome >= 0, else the GenLayer stack of
 * new BiomeProvider(worldInfo) (layers is a LayerStack from gen_layer.c). */
typedef struct AnvilBiomes {
    int single_biome;
    void *layers;
} AnvilBiomes;
/* overworld: generator_name / options / seed as WorldInfo holds them (FLAT -> plains); dimension -1 hell, 1 sky */
void anvil_biomes_init(AnvilBiomes *b, const char *generator_name, const char *generator_options, int64_t seed,
                       int dimension);
void anvil_biomes_free(AnvilBiomes *b);
/* Biome ids of chunk (cx, cz) as convertToAnvilFormat stores them: out[z << 4 | x] =
 * Biome.getIdForBiome(provider.getBiome(new BlockPos(cx << 4 | x, 0, cz << 4 | z), Biomes.DEFAULT)) */
void anvil_chunk_biomes(const AnvilBiomes *b, int cx, int cz, uint8_t out[256]);
/* ChunkLoader.load + convertToAnvilFormat: old "Level" compound -> new "Level" compound (caller frees) */
Nbt *anvil_convert_level(const Nbt *old_level, const AnvilBiomes *b);

#endif

/* net.minecraft.world.gen.ChunkGeneratorFlat, bridged: the engine generates the chunks. What a mod's WorldProvider
 * hands back from createChunkGenerator says which of the engine's generators its dimension uses, and for a flat
 * one its layers - which is what this keeps (slopcraft.forge.Registrar reads it). As the generator a mod is handed
 * for a flat world, each IChunkGenerator method is the engine's generator of the world's dimension
 * (slopcraft.forge.EngineGenerator). */
package net.minecraft.world.gen;

import net.minecraft.world.World;

public class ChunkGeneratorFlat implements IChunkGenerator {
    public final String sc_options;
    private final slopcraft.forge.EngineGenerator sc;

    public ChunkGeneratorFlat(World worldIn, long seed, boolean generateStructures, String flatGeneratorSettings) {
        this.sc_options = flatGeneratorSettings == null ? "" : flatGeneratorSettings;
        this.sc = new slopcraft.forge.EngineGenerator(worldIn, 1);
    }

    public net.minecraft.world.chunk.Chunk generateChunk(int x, int z) { return sc.generateChunk(x, z); }
    public void populate(int x, int z) { sc.populate(x, z); }
    public boolean generateStructures(net.minecraft.world.chunk.Chunk chunkIn, int x, int z) { return sc.generateStructures(chunkIn, x, z); }
    public java.util.List<net.minecraft.world.biome.Biome.SpawnListEntry> getPossibleCreatures(net.minecraft.entity.EnumCreatureType creatureType, net.minecraft.util.math.BlockPos pos) {
        return sc.getPossibleCreatures(creatureType, pos);
    }
    public net.minecraft.util.math.BlockPos getNearestStructurePos(World worldIn, String structureName, net.minecraft.util.math.BlockPos position, boolean findUnexplored) {
        return sc.getNearestStructurePos(worldIn, structureName, position, findUnexplored);
    }
    public void recreateStructures(net.minecraft.world.chunk.Chunk chunkIn, int x, int z) { sc.recreateStructures(chunkIn, x, z); }
    public boolean isInsideStructure(World worldIn, String structureName, net.minecraft.util.math.BlockPos pos) { return sc.isInsideStructure(worldIn, structureName, pos); }
}

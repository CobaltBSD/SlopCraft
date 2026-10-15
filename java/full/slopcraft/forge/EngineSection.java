/* A section of one of the engine's chunks as a mod sees it: what Chunk.getBlockStorageArray hands out for a chunk of
 * the world (World.getChunk). Vanilla's array is the chunk's own storage, and a mod that rewrites a chunk fast goes
 * through it rather than World.setBlockState - Underground Biomes replaces the stone of every new chunk with its strata
 * this way, from PopulateChunkEvent.Post. Here the section is vanilla's ExtendedBlockStorage over a copy of the
 * engine's blocks, read when the array is made; set writes the block into the engine's section as well, the block
 * alone, as vanilla's section write is (no light, height map, tile entity or neighbour update). */
package slopcraft.forge;

import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.init.Blocks;
import net.minecraft.world.World;
import net.minecraft.world.chunk.storage.ExtendedBlockStorage;

public final class EngineSection extends ExtendedBlockStorage {
    private final World world;
    private final int baseX, baseZ;

    private EngineSection(World world, int cx, int sy, int cz) {
        super(sy << 4, world.provider == null || world.provider.hasSkyLight());
        this.world = world;
        this.baseX = cx << 4;
        this.baseZ = cz << 4;
    }

    /** Chunk.getBlockStorageArray of the engine's chunk (cx, cz): a section for each one that holds a block, null for
     *  the empty ones (vanilla's NULL_BLOCK_STORAGE); null when the chunk is not there */
    public static ExtendedBlockStorage[] of(World world, int cx, int cz) {
        char[] blocks = Engine.chunkBlocks(world, cx, cz);
        if (blocks == null) return null;
        ExtendedBlockStorage[] out = new ExtendedBlockStorage[16];
        int lastLegacy = -1;
        IBlockState last = null;
        for (int sy = 0; sy < 16 && (sy + 1) * 4096 <= blocks.length; sy++) {
            int base = sy * 4096;
            EngineSection s = null;
            for (int i = 0; i < 4096; i++) {
                int legacy = blocks[base + i];
                if (legacy == 0) continue;
                if (legacy != lastLegacy) {
                    // Block.getStateById of the legacy id; a number Java has no state for reads as air
                    last = World.sc_stateOf(legacy);
                    lastLegacy = legacy;
                }
                if (last.getBlock() == Blocks.AIR) continue;
                if (s == null) s = new EngineSection(world, cx, sy, cz);
                s.fill(i & 15, i >> 8, (i >> 4) & 15, last);
            }
            out[sy] = s;
        }
        return out;
    }

    private void fill(int x, int y, int z, IBlockState state) { super.set(x, y, z, state); }

    /** vanilla's, and the same block into the engine's section */
    @Override
    public void set(int x, int y, int z, IBlockState state) {
        IBlockState old = get(x, y, z);
        super.set(x, y, z, state);
        IBlockState now = get(x, y, z);     // as the section keeps it (an extended state's clean one)
        if (now == old) return;
        int id = Block.getStateId(now);
        Engine.setRaw(world, baseX + x, getYLocation() + y, baseZ + z, ((id & 4095) << 4) | ((id >> 12) & 15));
    }
}

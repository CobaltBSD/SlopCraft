/* The Copper Islands: the sample's own chunk generator. Where the Copper Flats hand vanilla's flat generator a layer
 * string, this dimension's WorldProvider returns an IChunkGenerator of the mod's own - floating islands of stone
 * capped with grass, with copper ore through them - which fills a ChunkPrimer per chunk and decorates in populate.
 * Reached with /copperdim (the sample's server command). The Lua sample has the same islands through
 * sc.worldgen.generator. */
package com.example.coppercraft;

import java.util.Collections;
import java.util.List;
import java.util.Random;

import net.minecraft.command.CommandBase;
import net.minecraft.command.CommandException;
import net.minecraft.command.ICommandSender;
import net.minecraft.entity.EnumCreatureType;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.init.Biomes;
import net.minecraft.init.Blocks;
import net.minecraft.server.MinecraftServer;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.MathHelper;
import net.minecraft.util.text.TextComponentString;
import net.minecraft.world.DimensionType;
import net.minecraft.world.World;
import net.minecraft.world.WorldProvider;
import net.minecraft.world.biome.Biome;
import net.minecraft.world.biome.BiomeProviderSingle;
import net.minecraft.world.chunk.Chunk;
import net.minecraft.world.chunk.ChunkPrimer;
import net.minecraft.world.gen.IChunkGenerator;

public final class CopperIslands {
    private CopperIslands() {}

    public static final int DIM_ID = 8;
    public static DimensionType type;

    public static class Provider extends WorldProvider {
        @Override public DimensionType getDimensionType() { return type; }
        @Override protected void init() { this.hasSkyLight = true; this.biomeProvider = new BiomeProviderSingle(Biomes.PLAINS); }
        @Override public IChunkGenerator createChunkGenerator() { return new Generator(world); }
        @Override public boolean canRespawnHere() { return false; }
        @Override public boolean isSurfaceWorld() { return true; }
        @Override public String getSaveFolder() { return "DIM" + DIM_ID; }
    }

    public static class Generator implements IChunkGenerator {
        private final World world;
        private final long seed;

        public Generator(World world) {
            this.world = world;
            this.seed = world.getSeed();
        }

        /** an island's thickness at a column: a few overlapping sine hills, no deeper than 12 */
        static double height(double x, double z) {
            double h = MathHelper.sin((float) (x * 0.07)) * MathHelper.cos((float) (z * 0.06)) * 9.0
                     + MathHelper.sin((float) ((x + z) * 0.031)) * 6.0 - 3.0;
            return h;
        }

        @Override
        public Chunk generateChunk(int cx, int cz) {
            ChunkPrimer p = new ChunkPrimer();
            for (int x = 0; x < 16; x++) {
                for (int z = 0; z < 16; z++) {
                    double h = height((cx << 4) + x, (cz << 4) + z);
                    if (h <= 0) continue;
                    int top = 80 + (int) (h * 0.5), bottom = 80 - (int) h;
                    for (int y = bottom; y <= top; y++) {
                        boolean ore = ((x * 31 + y * 17 + z * 13 + (int) seed) & 63) == 0;
                        p.setBlockState(x, y, z, y == top ? Blocks.GRASS.getDefaultState()
                                               : y > top - 3 ? Blocks.DIRT.getDefaultState()
                                               : ore ? ModBlocks.COPPER_ORE.getDefaultState() : Blocks.STONE.getDefaultState());
                    }
                }
            }
            Chunk c = new Chunk(world, p, cx, cz);
            byte[] biomes = c.getBiomeArray();
            for (int i = 0; i < biomes.length; i++) biomes[i] = (byte) Biome.getIdForBiome(Biomes.PLAINS);
            c.generateSkylightMap();
            return c;
        }

        /** a copper beacon on the highest point of every eighth chunk */
        @Override
        public void populate(int cx, int cz) {
            if (((cx & 7) | (cz & 7)) != 0) return;
            BlockPos top = null;
            for (int y = 110; y > 60 && top == null; y--)
                if (world.getBlockState(new BlockPos((cx << 4) + 8, y, (cz << 4) + 8)).getBlock() == Blocks.GRASS) top = new BlockPos((cx << 4) + 8, y + 1, (cz << 4) + 8);
            if (top != null) world.setBlockState(top, CopperBeacon.BLOCK.getDefaultState(), 2);
        }

        @Override public boolean generateStructures(Chunk chunkIn, int x, int z) { return false; }
        @Override public List<Biome.SpawnListEntry> getPossibleCreatures(EnumCreatureType creatureType, BlockPos pos) { return Collections.emptyList(); }
        @Override public BlockPos getNearestStructurePos(World worldIn, String structureName, BlockPos position, boolean findUnexplored) { return null; }
        @Override public void recreateStructures(Chunk chunkIn, int x, int z) {}
        @Override public boolean isInsideStructure(World worldIn, String structureName, BlockPos pos) { return false; }
    }

    /** Forge's ITeleporter: into the islands the player lands on the nearest island's grass (the generator's own
     *  height function says where that is) instead of in a Nether portal; out of them, vanilla's rules apply. */
    public static class Landing implements net.minecraftforge.common.util.ITeleporter {
        @Override
        public void placeEntity(World world, net.minecraft.entity.Entity entity, float yaw) {
            int ex = MathHelper.floor(entity.posX), ez = MathHelper.floor(entity.posZ);
            for (int r = 0; r < 96; r += 2)
                for (int dx = -r; dx <= r; dx += 2)
                    for (int dz = -r; dz <= r; dz += 2) {
                        if (Math.abs(dx) != r && Math.abs(dz) != r) continue;      // the ring at distance r only
                        double h = Generator.height(ex + dx, ez + dz);
                        if (h < 2) continue;
                        entity.setLocationAndAngles(ex + dx + 0.5, 80 + (int) (h * 0.5) + 1, ez + dz + 0.5, yaw, entity.rotationPitch);
                        return;
                    }
            entity.setLocationAndAngles(entity.posX, 100, entity.posZ, yaw, entity.rotationPitch);
        }
    }

    /** /copperdim [id]: to the Copper Islands (or the given dimension), and /copperdim again to go home */
    public static class Command extends CommandBase {
        @Override public String getName() { return "copperdim"; }
        @Override public String getUsage(ICommandSender sender) { return "/copperdim [dimension]"; }
        @Override public int getRequiredPermissionLevel() { return 2; }

        @Override
        public void execute(MinecraftServer server, ICommandSender sender, String[] args) throws CommandException {
            if (!(sender instanceof EntityPlayer)) throw new CommandException("commands.generic.player.unspecified");
            EntityPlayer p = (EntityPlayer) sender;
            int to = args.length > 0 ? parseInt(args[0]) : (p.dimension == DIM_ID ? 0 : DIM_ID);
            if (to == DIM_ID) p.changeDimension(to, new Landing());
            else p.changeDimension(to);
            p.sendMessage(new TextComponentString("coppercraft: to dimension " + to));
        }
    }
}

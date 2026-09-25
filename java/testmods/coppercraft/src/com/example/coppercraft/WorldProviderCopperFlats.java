/* The dimension. A WorldProvider is where a Forge mod puts its chunk generator, sky, fog and respawn rules; this
 * one is a flat world of stone and sandstone under a copper sky. */
package com.example.coppercraft;

import net.minecraft.util.math.Vec3d;
import net.minecraft.world.DimensionType;
import net.minecraft.world.WorldProvider;
import net.minecraft.world.chunk.IChunkGenerator;
import net.minecraft.world.gen.ChunkGeneratorFlat;
import net.minecraft.world.biome.BiomeProviderSingle;
import net.minecraft.init.Biomes;

public class WorldProviderCopperFlats extends WorldProvider {
    @Override
    public DimensionType getDimensionType() { return Coppercraft.copperFlats; }

    @Override
    protected void init() {
        this.hasSkyLight = true;
        this.biomeProvider = new BiomeProviderSingle(Biomes.DESERT);
    }

    @Override
    public IChunkGenerator createChunkGenerator() {
        return new ChunkGeneratorFlat(this.world, this.world.getSeed(), false,
                                      "3;minecraft:bedrock,2*minecraft:stone,minecraft:sandstone;2");
    }

    @Override
    public Vec3d getFogColor(float celestialAngle, float partialTicks) { return new Vec3d(0.72D, 0.45D, 0.20D); }

    @Override
    public float[] calcSunriseSunsetColors(float celestialAngle, float partialTicks) { return null; }

    @Override
    public boolean canRespawnHere() { return false; }

    @Override
    public boolean isSurfaceWorld() { return true; }

    @Override
    public String getSaveFolder() { return "DIM" + Coppercraft.DIM_ID; }
}

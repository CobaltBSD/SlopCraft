/* net.minecraft.world.WorldProvider, bridged. A world's provider says what kind of dimension it is. The engine
 * runs the world; what the Java side needs of a provider is its identity (getDimension) and, for a mod's own
 * dimension, what its overrides answer - its generator, its sky and fog, whether a player may respawn there -
 * which slopcraft.forge.Registrar reads once when the dimension is registered. setWorld and init are vanilla's. */
package net.minecraft.world;

public abstract class WorldProvider {
    protected World world;
    protected boolean hasSkyLight = true;
    protected boolean doesWaterVaporize;
    protected boolean nether;
    protected final float[] lightBrightnessTable = new float[16];
    protected net.minecraft.world.biome.BiomeProvider biomeProvider;
    private int dimensionId;
    private WorldType terrainType;      // vanilla's, which vanilla's bodies of the members not written here read

    public final void setWorld(World worldIn) {
        this.world = worldIn;
        this.terrainType = worldIn.getWorldInfo().getTerrainType();
        this.init();
    }

    /** vanilla's: sky light, and the world type's biome provider (made when first asked for, see getBiomeProvider) */
    protected void init() { this.hasSkyLight = true; }

    /** the provider's BiomeProvider: the one its init set (a mod's own, Twilight Forest's TFBiomeProvider), or
     *  vanilla's for the world type, made from the world's seed the first time it is asked for */
    public net.minecraft.world.biome.BiomeProvider getBiomeProvider() {
        if (biomeProvider == null && world != null) {
            try { biomeProvider = world.getWorldType().getBiomeProvider(world); }
            catch (Throwable t) { slopcraft.forge.Host.log(1, "forge: no biome provider for dimension " + dimensionId + ": " + t); }
        }
        return biomeProvider;
    }

    /** vanilla's: the world type's generator (WorldType.getChunkGenerator), which for the engine's own worlds is the
     *  engine's generator of this dimension (slopcraft.forge.EngineGenerator); a mod's provider overrides it */
    public net.minecraft.world.gen.IChunkGenerator createChunkGenerator() {
        if (world == null) return null;
        return world.getWorldType().getChunkGenerator(world, world.getWorldInfo().getGeneratorOptions());
    }

    /** Forge's: the world's seed (a mod's provider may keep a seed of its own) */
    public long getSeed() { return world == null ? 0L : world.getSeed(); }
    public long getWorldTime() { return world == null ? 0L : world.getWorldTime(); }
    public net.minecraft.world.biome.Biome getBiomeForCoords(net.minecraft.util.math.BlockPos pos) { return world.getBiomeForCoordsBody(pos); }
    public net.minecraft.util.math.BlockPos getSpawnPoint() {
        net.minecraft.world.storage.WorldInfo i = world.getWorldInfo();
        return new net.minecraft.util.math.BlockPos(i.getSpawnX(), i.getSpawnY(), i.getSpawnZ());
    }
    /** vanilla's */
    public static final float[] MOON_PHASE_FACTORS = new float[] {1.0F, 0.75F, 0.5F, 0.25F, 0.0F, 0.25F, 0.5F, 0.75F};
    private boolean sc_tableMade;

    /** vanilla's sun: a day of 24000 ticks */
    public float calculateCelestialAngle(long worldTime, float partialTicks) {
        int i = (int) (worldTime % 24000L);
        float f = ((float) i + partialTicks) / 24000.0F - 0.25F;
        if (f < 0.0F) ++f;
        if (f > 1.0F) --f;
        float f1 = 1.0F - (float) ((Math.cos((double) f * Math.PI) + 1.0D) / 2.0D);
        f = f + (f1 - f) / 3.0F;
        return f;
    }

    public int getMoonPhase(long worldTime) { return (int) (worldTime / 24000L % 8L + 8L) % 8; }

    protected void generateLightBrightnessTable() {
        for (int i = 0; i <= 15; ++i) {
            float f1 = 1.0F - (float) i / 15.0F;
            this.lightBrightnessTable[i] = (1.0F - f1) / (f1 * 3.0F + 1.0F);
        }
    }

    public float[] getLightBrightnessTable() {
        if (!sc_tableMade) { sc_tableMade = true; generateLightBrightnessTable(); }
        return lightBrightnessTable;
    }

    /** Forge's: the world's snow and ice are vanilla's rules */
    public boolean canBlockFreeze(net.minecraft.util.math.BlockPos pos, boolean byWater) { return world.canBlockFreezeBody(pos, byWater); }
    public boolean canSnowAt(net.minecraft.util.math.BlockPos pos, boolean checkLight) { return world.canSnowAtBody(pos, checkLight); }
    public float getCloudHeight() { return 128.0F; }
    /** vanilla's: 1.0 for superflat, 1/32 otherwise */
    public double getVoidFogYFactor() {
        return world != null && world.getWorldInfo().getTerrainType() == WorldType.FLAT ? 1.0D : 0.03125D;
    }
    public boolean isSkyColored() { return true; }

    /* ---- the sky's colours, Forge's hooks onto the world's vanilla bodies (World.getSkyColorBody ...) */
    public net.minecraft.util.math.Vec3d getSkyColor(net.minecraft.entity.Entity cameraEntity, float partialTicks) { return world.getSkyColorBody(cameraEntity, partialTicks); }
    public net.minecraft.util.math.Vec3d getCloudColor(float partialTicks) { return world.getCloudColorBody(partialTicks); }
    public float getSunBrightness(float par1) { return world.getSunBrightnessBody(par1); }
    public float getStarBrightness(float par1) { return world.getStarBrightnessBody(par1); }
    public boolean doesXZShowFog(int x, int z) { return false; }
    public net.minecraft.client.audio.MusicTicker.MusicType getMusicType() { return null; }

    private final float[] colorsSunriseSunset = new float[4];

    /** vanilla's: the sunrise and sunset glow, null when there is none */
    public float[] calcSunriseSunsetColors(float celestialAngle, float partialTicks) {
        float f1 = net.minecraft.util.math.MathHelper.cos(celestialAngle * ((float) Math.PI * 2F)) - 0.0F;
        if (f1 >= -0.4F && f1 <= 0.4F) {
            float f3 = (f1 - -0.0F) / 0.4F * 0.5F + 0.5F;
            float f4 = 1.0F - (1.0F - net.minecraft.util.math.MathHelper.sin(f3 * (float) Math.PI)) * 0.99F;
            f4 = f4 * f4;
            this.colorsSunriseSunset[0] = f3 * 0.3F + 0.7F;
            this.colorsSunriseSunset[1] = f3 * f3 * 0.7F + 0.2F;
            this.colorsSunriseSunset[2] = f3 * f3 * 0.0F + 0.2F;
            this.colorsSunriseSunset[3] = f4;
            return this.colorsSunriseSunset;
        }
        return null;
    }

    /* the client's sky, weather and cloud renderers a mod sets: the engine draws them in place of its own
     * (slopcraft.forge.client.Sky) */
    private net.minecraftforge.client.IRenderHandler sc_skyRenderer, sc_weatherRenderer, sc_cloudRenderer;
    public net.minecraftforge.client.IRenderHandler getSkyRenderer() { return sc_skyRenderer; }
    public void setSkyRenderer(net.minecraftforge.client.IRenderHandler r) { sc_skyRenderer = r; }
    public net.minecraftforge.client.IRenderHandler getWeatherRenderer() { return sc_weatherRenderer; }
    public void setWeatherRenderer(net.minecraftforge.client.IRenderHandler r) { sc_weatherRenderer = r; }
    public net.minecraftforge.client.IRenderHandler getCloudRenderer() { return sc_cloudRenderer; }
    public void setCloudRenderer(net.minecraftforge.client.IRenderHandler r) { sc_cloudRenderer = r; }

    public int getDimension() { return dimensionId; }
    public void setDimension(int dim) { this.dimensionId = dim; }
    public boolean hasSkyLight() { return hasSkyLight; }
    public boolean isNether() { return nether; }
    public boolean doesWaterVaporize() { return doesWaterVaporize; }
    public boolean isSurfaceWorld() { return false; }

    /** vanilla's overworld fog: a pale blue that darkens with the night (celestial angle) */
    public net.minecraft.util.math.Vec3d getFogColor(float celestialAngle, float partialTicks) {
        float f = net.minecraft.util.math.MathHelper.cos(celestialAngle * ((float) Math.PI * 2F)) * 2.0F + 0.5F;
        f = net.minecraft.util.math.MathHelper.clamp(f, 0.0F, 1.0F);
        return new net.minecraft.util.math.Vec3d(0.7529412F * (f * 0.94F + 0.06F), 0.84705883F * (f * 0.94F + 0.06F), 1.0F * (f * 0.91F + 0.09F));
    }
    public World getWorld() { return world; }

    public int getActualHeight() { return nether ? 128 : 256; }
    public int getHeight() { return 256; }
    public int getAverageGroundLevel() {
        return world != null && world.getWorldInfo().getTerrainType() == WorldType.FLAT ? 4 : world == null ? 64 : world.getSeaLevel() + 1;
    }
    public double getHorizon() {
        return world != null && world.getWorldInfo().getTerrainType() == WorldType.FLAT ? 0.0D : 63.0D;
    }

    public abstract DimensionType getDimensionType();

    /** Forge's: the capabilities a provider gives its world, under those mods attach (none, unless a mod's own
     *  provider overrides it) */
    public net.minecraftforge.common.capabilities.ICapabilityProvider initCapabilities() { return null; }
}

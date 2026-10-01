/* net.minecraft.world.WorldServer, bridged: the server's view of one of the engine's worlds (see World). The peer
 * constructor is what slopcraft.forge.Peers makes it with; vanilla's own constructor is generated. */
package net.minecraft.world;

public class WorldServer extends World implements net.minecraft.util.IThreadListener {
    protected boolean isChunkLoaded(int x, int z, boolean allowEmpty) { return super.isChunkLoaded(x, z, allowEmpty); }
    /** slopcraft.forge.Peers: the server's copy of dimension dim. */
    public WorldServer(int dim, WorldProvider providerIn) { super(dim, false, providerIn); }

    /** IThreadListener: the engine calls mods on the server's own thread, so a scheduled task runs now */
    public com.google.common.util.concurrent.ListenableFuture<Object> addScheduledTask(Runnable runnableToSchedule) {
        return slopcraft.forge.Engine.runNow(java.util.concurrent.Executors.callable(runnableToSchedule));
    }
    /** Forge's: the teleporters mods keep for this world (Twilight Forest's TFTeleporter.getTeleporterForDim) */
    public final java.util.List<Teleporter> customTeleporters = new java.util.ArrayList<>();
    @Override public boolean addWeatherEffect(net.minecraft.entity.Entity entityIn) { return super.addWeatherEffect(entityIn); }
    /** the chunk provider: the engine's chunks, with the dimension's own generator (a mod's IChunkGenerator, the one
     *  slopcraft.forge.Worldgen generates this dimension with) as chunkGenerator */
    private net.minecraft.world.gen.ChunkProviderServer sc_chunkProvider;
    public net.minecraft.world.gen.ChunkProviderServer getChunkProvider() {
        if (sc_chunkProvider == null) sc_chunkProvider = new net.minecraft.world.gen.ChunkProviderServer(this, null, slopcraft.forge.Worldgen.generatorOf(this));
        return sc_chunkProvider;
    }

    /** every player of the world sleeps long enough (the engine's count, which skips the night) */
    public boolean areAllPlayersAsleep() { return slopcraft.forge.Engine.light(this, 0, 0, 0, 9) != 0; }

    /** vanilla's: the dimension's generator knows its structures (Twilight Forest's /tffeature, a mod's map) */
    @Override
    public net.minecraft.util.math.BlockPos findNearestStructure(String name, net.minecraft.util.math.BlockPos pos, boolean findUnexplored) {
        return getChunkProvider().getNearestStructurePos(this, name, pos, findUnexplored);
    }

    /** the player's own copy of the particles (vanilla sends SPacketParticles to the players in range) */
    public void spawnParticle(net.minecraft.util.EnumParticleTypes particleType, double xCoord, double yCoord, double zCoord, int numberOfParticles,
                              double xOffset, double yOffset, double zOffset, double particleSpeed, int... particleArguments) {
        spawnParticle(particleType, false, xCoord, yCoord, zCoord, numberOfParticles, xOffset, yOffset, zOffset, particleSpeed, particleArguments);
    }

    public void spawnParticle(net.minecraft.util.EnumParticleTypes particleType, boolean longDistance, double xCoord, double yCoord, double zCoord,
                              int numberOfParticles, double xOffset, double yOffset, double zOffset, double particleSpeed, int... particleArguments) {
        if (numberOfParticles == 0) {
            spawnParticle(particleType, longDistance, xCoord, yCoord, zCoord, xOffset * particleSpeed, yOffset * particleSpeed, zOffset * particleSpeed, particleArguments);
            return;
        }
        for (int i = 0; i < Math.min(numberOfParticles, 256); i++) {
            spawnParticle(particleType, longDistance, xCoord + rand.nextGaussian() * xOffset, yCoord + rand.nextGaussian() * yOffset, zCoord + rand.nextGaussian() * zOffset,
                          rand.nextGaussian() * particleSpeed, rand.nextGaussian() * particleSpeed, rand.nextGaussian() * particleSpeed, particleArguments);
        }
    }

    public void spawnParticle(net.minecraft.entity.player.EntityPlayerMP player, net.minecraft.util.EnumParticleTypes particle, boolean longDistance,
                              double x, double y, double z, int count, double xOffset, double yOffset, double zOffset, double speed, int... arguments) {
        spawnParticle(particle, longDistance, x, y, z, count, xOffset, yOffset, zOffset, speed, arguments);
    }

    public net.minecraft.entity.Entity getEntityFromUuid(java.util.UUID uuid) {
        for (net.minecraft.entity.Entity e : sc_allEntities(net.minecraft.entity.Entity.class, null))
            if (uuid.equals(e.getUniqueID())) return e;
        return null;
    }

    private net.minecraft.server.management.PlayerChunkMap sc_playerChunkMap;
    public net.minecraft.server.management.PlayerChunkMap getPlayerChunkMap() {
        if (sc_playerChunkMap == null) sc_playerChunkMap = new net.minecraft.server.management.PlayerChunkMap(this);
        return sc_playerChunkMap;
    }

    private net.minecraft.entity.EntityTracker sc_tracker;
    /** the players tracking an entity are the engine's; a packet a mod sends them goes through it */
    public net.minecraft.entity.EntityTracker getEntityTracker() {
        if (sc_tracker == null) sc_tracker = new net.minecraft.entity.EntityTracker(this);
        return sc_tracker;
    }

    /** the engine's advancements (slopcraft.forge.Advancements) */
    public net.minecraft.advancements.AdvancementManager getAdvancementManager() { return slopcraft.forge.Advancements.manager(); }

    private Teleporter defaultTeleporter;
    /** vanilla's Teleporter for this world: the engine's portal search (see Teleporter) */
    public Teleporter getDefaultTeleporter() {
        if (defaultTeleporter == null) defaultTeleporter = new Teleporter(this);
        return defaultTeleporter;
    }

    public boolean isCallingFromMinecraftThread() { return slopcraft.forge.NativeBridge.onServerThread(); }

    /** vanilla's: the structure templates of the save (its structures/) and the game's and the mods' own (a
     *  dungeon of Quark's), read as vanilla's TemplateManager reads them */
    private net.minecraft.world.gen.structure.template.TemplateManager sc_templates;
    public synchronized net.minecraft.world.gen.structure.template.TemplateManager getStructureTemplateManager() {
        if (sc_templates == null) {
            java.io.File base = slopcraft.forge.Engine.worldDir(0);
            java.io.File dir = new java.io.File(base != null ? base : new java.io.File("."), "structures");
            net.minecraft.server.MinecraftServer s = getMinecraftServer();
            sc_templates = new net.minecraft.world.gen.structure.template.TemplateManager(dir.toString(),
                s != null ? s.getDataFixer() : net.minecraft.util.datafix.DataFixesManager.createFixer());
        }
        return sc_templates;
    }

    /** Forge's: the directory this dimension saves in (the save itself for the overworld, its DIM<n> for another);
     *  kept, so that it is still known while the world is saved and unloaded as the server stops */
    private java.io.File sc_saveDir;
    public java.io.File getChunkSaveLocation() {
        java.io.File d = slopcraft.forge.Engine.worldDir(sc_dim);
        if (d != null) sc_saveDir = d;
        return sc_saveDir;
    }
}

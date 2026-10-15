/* net.minecraft.entity.EntityTracker, bridged: the engine tracks every entity to the players itself (which players
 * see which entity, the spawn and movement packets); what a mod does with the tracker is send a packet of its own to
 * the players tracking an entity (a swing, a status, a custom payload), or ask who they are. */
package net.minecraft.entity;

public class EntityTracker {
    private final net.minecraft.world.WorldServer world;

    public EntityTracker(net.minecraft.world.WorldServer theWorldIn) { this.world = theWorldIn; }

    /* the engine's tracker does these for every entity */
    public void track(Entity entityIn) {}
    public void track(Entity entityIn, int trackingRange, int updateFrequency) {}
    public void track(Entity entityIn, int trackingRange, int updateFrequency, boolean sendVelocityUpdates) {}
    public void untrack(Entity entityIn) {}
    public void tick() {}

    public void sendToTracking(Entity entityIn, net.minecraft.network.Packet<?> packetIn) { slopcraft.forge.Sim.sendPacket(entityIn, packetIn, false); }
    public void sendToTrackingAndSelf(Entity entityIn, net.minecraft.network.Packet<?> packetIn) { slopcraft.forge.Sim.sendPacket(entityIn, packetIn, true); }
    public java.util.Set<? extends net.minecraft.entity.player.EntityPlayer> getTrackingPlayers(Entity entity) {
        return slopcraft.forge.Sim.trackingPlayers(entity);
    }

    /* ---- [fgmisc] */
    /** vanilla's set of the entries (private there; mods widen it): the engine's tracked entities, a view of each made
     *  as the set is walked */
    private final java.util.Set<EntityTrackerEntry> entries = new java.util.AbstractSet<EntityTrackerEntry>() {
        @Override public java.util.Iterator<EntityTrackerEntry> iterator() {
            java.util.List<EntityTrackerEntry> out = new java.util.ArrayList<>();
            int[] ids = slopcraft.forge.Fml.tracker(0, world.provider.getDimension(), 0, 0);
            for (int i = 0; ids != null && i < ids.length; i++) {
                Entity e = slopcraft.forge.Peers.view(world, ids[i]);
                if (e != null) out.add(new EntityTrackerEntry(e, 0, 0, 0, false));
            }
            return java.util.Collections.unmodifiableList(out).iterator();
        }
        @Override public int size() {
            int[] ids = slopcraft.forge.Fml.tracker(0, world.provider.getDimension(), 0, 0);
            return ids == null ? 0 : ids.length;
        }
    };
    /** vanilla's: what stands in a chunk just sent to the player starts being tracked by them, with its leads and
     *  passengers (server_track.c sv_track_chunk_sent) */
    public void sendLeashedEntitiesInChunk(net.minecraft.entity.player.EntityPlayerMP player, net.minecraft.world.chunk.Chunk chunkIn) {
        if (player != null && chunkIn != null) slopcraft.forge.Fml.leashedInChunk(world.provider.getDimension(), player.getEntityId(), chunkIn.x, chunkIn.z);
    }
}

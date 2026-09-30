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
}

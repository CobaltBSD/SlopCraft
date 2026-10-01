/* net.minecraft.client.multiplayer.WorldClient, bridged: the client's view of the engine's loaded world (see
 * World). The peer constructor is what slopcraft.forge.Peers makes it with; vanilla's own is generated. */
package net.minecraft.client.multiplayer;

import net.minecraft.world.WorldProvider;

public class WorldClient extends net.minecraft.world.World {
    /** slopcraft.forge.Peers: the client's copy of dimension dim. */
    public WorldClient(int dim, WorldProvider providerIn) { super(dim, true, providerIn); }

    protected boolean isChunkLoaded(int x, int z, boolean allowEmpty) { return super.isChunkLoaded(x, z, allowEmpty); }

    /** vanilla's set of the client's entities, which a mod reads by reflection (Neat's health bars walk it): the
     *  entities the engine has loaded, as they are each time it is read */
    private final java.util.Set<net.minecraft.entity.Entity> entityList = new java.util.AbstractSet<net.minecraft.entity.Entity>() {
        @Override public java.util.Iterator<net.minecraft.entity.Entity> iterator() { return new java.util.ArrayList<>(getLoadedEntityList()).iterator(); }
        @Override public int size() { return getLoadedEntityList().size(); }
    };
}

/* net.minecraft.client.multiplayer.WorldClient, bridged: the client's view of the engine's loaded world (see
 * World). The peer constructor is what slopcraft.forge.Peers makes it with; vanilla's own is generated. */
package net.minecraft.client.multiplayer;

import net.minecraft.world.WorldProvider;

public class WorldClient extends net.minecraft.world.World {
    /** slopcraft.forge.Peers: the client's copy of dimension dim. */
    public WorldClient(int dim, WorldProvider providerIn) { super(dim, true, providerIn); }
}

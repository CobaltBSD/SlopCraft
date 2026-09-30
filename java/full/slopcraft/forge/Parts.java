/* Parts - the parts of a multi-part entity (IEntityMultiPart.getParts: Twilight Forest's naga segments, hydra heads
 * and necks, snow queen's shields). As in vanilla they are the mod's own Java objects, placed by the parent's code
 * every tick on both sides, with the ids after the parent's; the engine gives each an entity of its own
 * (src/forge/forge_sim.inc, "forge:part") so a crosshair picks it, a player's attack and an arrow land on it, and the
 * world's entity lookups find it. What hits it goes to the Java part's attackEntityFrom (MultiPartEntityPart's hands
 * it to its parent's attackEntityFromPart). */
package slopcraft.forge;

import net.minecraft.entity.Entity;
import net.minecraft.util.math.AxisAlignedBB;

public final class Parts {
    private Parts() {}

    /** after a sim's tick, on either side: where its parts are now */
    static void push(Entity e) {
        Entity[] parts;
        try { parts = e.getParts(); } catch (Throwable t) { return; }
        if (parts == null || parts.length == 0 || !e.sc_bound || e.world == null) return;
        double[] b = new double[parts.length * 6];
        for (int i = 0; i < parts.length; i++) {
            Entity p = parts[i];
            if (p == null) continue;
            bind(e, p, i);
            AxisAlignedBB bb = p.getEntityBoundingBox();
            if (bb == null) continue;
            b[i * 6] = bb.minX; b[i * 6 + 1] = bb.minY; b[i * 6 + 2] = bb.minZ;
            b[i * 6 + 3] = bb.maxX; b[i * 6 + 4] = bb.maxY; b[i * 6 + 5] = bb.maxZ;
        }
        SimNative.parts(e.world.sc_dim, e.world.isRemote, e.sc_id, b);
    }

    /** the client's copy placed its parts in its own tick */
    static void client(Entity e) { push(e); }

    /** a part is found by its id as vanilla's world finds it (WorldServer.entitiesById holds the parts) */
    private static void bind(Entity parent, Entity p, int i) {
        int id = parent.sc_id + 1 + i;
        if (p.sc_bound && p.sc_id == id && p.world == parent.world) return;
        p.sc_part = true;
        p.sc_sim = true;
        p.sc_bind(parent.world, id);
        Peers.put(parent.world, id, p);
    }

    /** a hit on a part's engine entity: the Java part's attackEntityFrom */
    public static boolean attack(Entity parent, int index, net.minecraft.util.DamageSource source, float amount) {
        Entity[] parts = parent.getParts();
        if (parts == null || index < 0 || index >= parts.length || parts[index] == null) return false;
        return parts[index].attackEntityFrom(source, amount);
    }
}

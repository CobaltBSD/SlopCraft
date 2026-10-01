/* Entities - the Java objects of the engine's Forge entities, where they need more than Peers' view model:
 *
 *   spawning  World.spawnEntity of an entity a mod's code made (a thrown dynamite, a mining laser's beam): the engine
 *             makes an entity of the class's type where the object is, and the object becomes its view (adopt), so
 *             everything its constructor set stays with it.
 *   data      the object's EntityDataManager, which vanilla keeps in step between server and client
 *             (SPacketEntityMetadata): the server sends what changed after every tick of the entity, and a client
 *             that makes a view asks the server for all of it, over the layer's own channel "SC|EData".
 *   saving    writeEntityToNBT / readEntityFromNBT, the mod's own fields, into and out of the engine's compound. */
package slopcraft.forge;

import java.util.List;

import io.netty.buffer.Unpooled;
import net.minecraft.entity.Entity;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.network.PacketBuffer;
import net.minecraft.network.datasync.EntityDataManager;
import net.minecraft.world.World;

public final class Entities {
    private Entities() {}

    static final String CHANNEL = "SC|EData";
    private static boolean opened;

    static void open() {
        if (opened) return;
        opened = true;
        Net.open(CHANNEL);
    }

    /* ---- spawning */

    /** World.spawnEntity of a Forge entity class (or a vanilla one a mod made): true when the engine took it */
    public static boolean spawn(World w, Entity e) {
        if (w == null || e == null || w.isRemote) return false;
        int handle = Registrar.entityHandleOf(e.getClass());
        String vanilla = null;
        if (handle <= 0) {
            net.minecraft.util.ResourceLocation rl = net.minecraft.entity.EntityList.getKey(e);
            // a mod's unregistered subclass of one of vanilla's (Twilight Forest's ur-ghast fireball, a large
            // fireball): Forge's tracker sends it to the clients as that vanilla kind, so the engine entity is one,
            // and on the server the mod's object is its simulation (its onUpdate and onImpact), as under Forge
            for (Class<?> k = e.getClass(); rl == null && k != null && k != Entity.class; k = k.getSuperclass()) {
                @SuppressWarnings("unchecked") Class<? extends Entity> ek = (Class<? extends Entity>) k;
                net.minecraft.util.ResourceLocation r = net.minecraft.entity.EntityList.getKey(ek);
                if (r != null && "minecraft".equals(r.getNamespace())) rl = r;
            }
            if (rl == null || !"minecraft".equals(rl.getNamespace())) return false;
            vanilla = rl.toString();
            // one of vanilla's classes a mod's code made and set up (a fireball's acceleration, an arrow's damage, a
            // falling block's state): the engine's entity of that type is made from what the object's own
            // writeToNBT says, and whoever shot it stays its shooter
            try {
                NBTTagCompound c = new NBTTagCompound();
                boolean written = e.writeToNBTOptional(c);
                if (!written && !e.isDead && net.minecraft.entity.EntityList.getKey(e) == null) {
                    e.writeToNBT(c);                        // the subclass has no id of its own: the vanilla kind's
                    c.setString("id", rl.toString());
                    written = true;
                }
                if (written) {
                    Entity owner = e instanceof net.minecraft.entity.projectile.EntityFireball ? ((net.minecraft.entity.projectile.EntityFireball) e).shootingEntity
                                 : e instanceof net.minecraft.entity.projectile.EntityArrow ? ((net.minecraft.entity.projectile.EntityArrow) e).shootingEntity
                                 : e instanceof net.minecraft.entity.projectile.EntityThrowable ? ((net.minecraft.entity.projectile.EntityThrowable) e).getThrower() : null;
                    int id = SimNative.spawnNbt(w.sc_dim, Tiles.bytes(c), owner != null && owner.sc_bound ? owner.sc_id : -1);
                    if (id >= 0) {
                        boolean own = !e.getClass().getName().startsWith("net.minecraft.") && Sim.isSimClass(e.getClass());
                        Peers.adopt(w, id, e, !own);
                        if (own) SimNative.ownSim(w.sc_dim, id, ownHandle(e.getClass()));
                        return true;
                    }
                }
            } catch (Throwable t) {
                Host.log(1, "forge: spawning " + e.getClass().getName() + " from its compound: " + t);
            }
        }
        int id = NativeBridge.spawnMod(w.sc_dim, handle, vanilla, e.posX, e.posY, e.posZ, e.rotationYaw, e.rotationPitch,
                                       e.motionX, e.motionY, e.motionZ);
        if (id < 0) {
            if (Sim.TRACE) Host.log(0, "sim spawn of " + e.getClass().getName() + " (handle " + handle + ") refused");
            return false;
        }
        Peers.adopt(w, id, e, vanilla != null);
        return true;
    }

    /** the handle the engine calls an unregistered subclass's entities by (Sim.tick, Sim.virt find the object by
     *  its id; the handle is not the class's, so the class still reads as unregistered to spawn) */
    private static final java.util.Map<Class<?>, Integer> OWN = new java.util.concurrent.ConcurrentHashMap<>();
    private static int ownHandle(Class<?> c) {
        return OWN.computeIfAbsent(c, k -> Registrar.handle("unregistered:" + k.getName(), k.getName().split("[.]")[0]));
    }

    /* ---- saving */

    /** the object's own fields for the engine's compound (Entity.writeEntityToNBT, and Forge's ForgeData) */
    static byte[] save(Entity e) {
        NBTTagCompound c = new NBTTagCompound();
        e.sc_writeOwn(c);
        return c.isEmpty() ? new byte[0] : Tiles.bytes(c);
    }

    /** a view made for an engine entity that was loaded from the world: its own fields from the compound */
    static void load(Entity e) {
        byte[] b = NativeBridge.rawNbt(e.world.sc_dim, e.world.isRemote, e.sc_id);
        if (b == null || b.length == 0) return;
        try { e.sc_readOwn(Tiles.nbt(b)); }
        catch (Throwable t) { Host.log(1, "forge: " + e.getClass().getName() + ".readEntityFromNBT failed: " + t); }
    }

    /* ---- the data manager */

    /** after a server tick: the entries that changed, to the players tracking the entity */
    static void sync(Entity e) {
        if (e.world == null || e.world.isRemote || !e.sc_bound) return;
        EntityDataManager dm = e.getDataManager();
        if (dm == null || !dm.isDirty()) return;
        List<EntityDataManager.DataEntry<?>> dirty = dm.getDirty();
        if (dirty == null || dirty.isEmpty()) return;
        byte[] b = encode(e.sc_id, dirty);
        if (b != null) Net.send(CHANNEL, Net.TRACKING_ENTITY, 0, e.world.sc_dim, 0, 0, 0, 0, e.sc_id, b);
    }

    /** a client view asks for all of its entity's entries */
    static void request(Entity e) {
        open();
        PacketBuffer p = new PacketBuffer(Unpooled.buffer());
        p.writeVarInt(e.sc_id);
        Net.toServer(CHANNEL, Net.bytes(p));
    }

    private static byte[] encode(int id, List<EntityDataManager.DataEntry<?>> entries) {
        try {
            PacketBuffer p = new PacketBuffer(Unpooled.buffer());
            p.writeInt(id);
            EntityDataManager.writeEntries(entries, p);
            return Net.bytes(p);
        } catch (Throwable t) {
            Host.log(1, "forge: an entity's data could not be written: " + t);
            return null;
        }
    }

    /** Net.receive, for the layer's channel: a request on the server, the entries on the client */
    static void receive(boolean toServer, int eid, int dim, byte[] data) {
        PacketBuffer p = new PacketBuffer(Unpooled.wrappedBuffer(data));
        try {
            if (toServer) {
                int id = p.readVarInt();
                World w = Peers.world(dim, false);
                Entity e = Peers.view(w, id);
                if (e == null) return;
                List<EntityDataManager.DataEntry<?>> all = e.getDataManager().getAll();
                if (all == null || all.isEmpty()) return;
                byte[] b = encode(id, all);
                if (b != null) Net.send(CHANNEL, Net.PLAYER, eid, dim, 0, 0, 0, 0, 0, b);
            } else {
                int id = p.readInt();
                int[] cp = Engine.clientPlayer();
                if (cp == null) return;
                Entity e = Peers.view(Peers.world(cp[1], true), id);
                List<EntityDataManager.DataEntry<?>> entries = EntityDataManager.readEntries(p);
                if (e != null && entries != null) e.getDataManager().setEntryValues(entries);
            }
        } catch (Throwable t) {
            Host.log(1, "forge: an entity data packet failed: " + t);
        }
    }
}

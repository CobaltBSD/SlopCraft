/* Peers - the Java views of engine state: one World per engine world a mod's code is shown, one Entity per engine
 * entity. A view is made the first time it is needed and kept while the engine thing lives, so a mod that keeps a
 * reference to "its" entity, or compares two with ==, sees what it would in vanilla.
 *
 * An entity's view is refreshed from the engine every time it is handed to a mod's code (Entity.sc_pull), and
 * what the code moved is sent back after (Entity.sc_push, in Bridge). A player's view is an EntityPlayerMP on the
 * server side and an EntityPlayerSP on the client, which is what a mod's instanceof tests expect; a Forge mob's
 * view is an instance of the mod's own class, so its overrides are what run. */
package slopcraft.forge;

import net.minecraft.client.multiplayer.WorldClient;
import net.minecraft.entity.Entity;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.server.MinecraftServer;
import net.minecraft.world.World;
import net.minecraft.world.WorldProvider;
import net.minecraft.world.WorldProviderEnd;
import net.minecraft.world.WorldProviderHell;
import net.minecraft.world.WorldProviderSurface;
import net.minecraft.world.WorldServer;

import java.lang.reflect.Constructor;
import java.util.HashMap;
import java.util.Map;

public final class Peers {
    private Peers() {}

    private static final Map<Long, World> WORLDS = new HashMap<>();
    private static final Map<World, Map<Integer, Entity>> ENTITIES = new HashMap<>();
    /** mod dimension id -> its WorldProvider class, from DimensionManager.registerDimension (Registrar) */
    static final Map<Integer, Class<? extends WorldProvider>> MOD_PROVIDERS = new HashMap<>();

    /** [fgmisc] the world of dim if Java has made it, else null (nothing is made) */
    public static synchronized World existing(int dim, boolean remote) {
        return WORLDS.get(((long) dim << 1) | (remote ? 1 : 0));
    }

    public static synchronized World world(int dim, boolean remote) {
        return WORLDS.computeIfAbsent(((long) dim << 1) | (remote ? 1 : 0), k -> {
            WorldProvider p = provider(dim);
            World w = remote ? new WorldClient(dim, p) : new WorldServer(dim, p);
            if (p != null) {
                try { p.setWorld(w); } catch (Throwable t) { Host.log(1, "forge: provider of dimension " + dim + ": " + t); }
            }
            return w;
        });
    }

    static WorldProvider provider(int dim) {
        WorldProvider p;
        try {
            Class<? extends WorldProvider> c = MOD_PROVIDERS.get(dim);
            if (c != null) p = c.getDeclaredConstructor().newInstance();
            else if (dim == -1) p = new WorldProviderHell();
            else if (dim == 1) p = new WorldProviderEnd();
            else p = new WorldProviderSurface();
        } catch (Throwable t) {
            Host.log(1, "forge: could not make the provider of dimension " + dim + ": " + t);
            p = new WorldProviderSurface();
        }
        p.setDimension(dim);
        return p;
    }

    /** A player's view, bound to the engine entity and refreshed. */
    public static synchronized EntityPlayer player(World w, int id) {
        Entity e = ENTITIES.computeIfAbsent(w, k -> new HashMap<>()).get(id);
        if (!(e instanceof EntityPlayer)) {
            Class<? extends Entity> cls = w.isRemote ? net.minecraft.client.entity.EntityPlayerSP.class
                                                     : net.minecraft.entity.player.EntityPlayerMP.class;
            e = construct(cls, w);
            e.sc_bind(w, id);
            ENTITIES.get(w).put(id, e);
            Net.attach((EntityPlayer) e);
        }
        if (!e.sc_pull()) { ENTITIES.get(w).remove(id); return null; }
        touch(e);
        ((EntityPlayer) e).sc_refreshPlayerPulled();
        return (EntityPlayer) e;
    }

    /** Entity.changeDimension: the engine moved the entity to dimension to, where it is id (a player keeps its own,
     *  anything else is a copy); its view follows, so the mod's reference stays good */
    public static synchronized void moved(Entity e, int to, int id) {
        Map<Integer, Entity> m = ENTITIES.get(e.world);
        if (m != null && m.get(e.sc_id) == e) m.remove(e.sc_id);
        World w = world(to, false);
        e.sc_bind(w, id);
        ENTITIES.computeIfAbsent(w, k -> new HashMap<>()).put(id, e);
    }

    /** Any engine entity's view: a player's, a Forge entity's (the mod's class), or a vanilla entity's (the class
     *  EntityList names for its type, made as Peers makes every view). Null when the engine has no such entity. */
    public static synchronized Entity view(World w, int id) {
        if (id < 0) return null;
        Map<Integer, Entity> m = ENTITIES.computeIfAbsent(w, k -> new HashMap<>());
        Entity e = m.get(id);
        if (e != null) {
            if (e.sc_pull()) { touch(e); return e; }
            m.remove(id);
            return null;
        }
        String kind = Engine.entityKind(w.sc_dim, w.isRemote, id);
        if (kind == null) return null;
        if (kind.equals("player")) return player(w, id);
        if (kind.startsWith("forge:")) return entity(w, id, Integer.parseInt(kind.substring(6)));
        Class<? extends Entity> cls = net.minecraft.entity.EntityList.getClass(new net.minecraft.util.ResourceLocation(kind));
        // a Lua mod's mob has no class of its own: its view is one of the vanilla type it starts from, so a Forge
        // mod's handler of LivingHurtEvent, or its search for the entities in a box, sees a living thing there
        String base = cls == null ? Registrar.luaMobBase(kind) : null;
        if (base != null) cls = net.minecraft.entity.EntityList.getClass(new net.minecraft.util.ResourceLocation(base));
        if (cls == null) return null;
        try { e = construct(cls, w); }
        catch (Throwable t) { Host.log(1, "forge: no view of " + kind + ": " + t); return null; }
        e.sc_bind(w, id);
        m.put(id, e);
        if (!e.sc_pull()) { m.remove(id); return null; }
        touch(e);
        return e;
    }

    /** A Forge entity's view: an instance of the mod's class for that type, bound and refreshed. A new one reads
     *  the mod's own fields from the compound the entity was loaded with, and on the client asks the server for its
     *  data manager's values. */
    public static synchronized Entity entity(World w, int id, int typeHandle) {
        Map<Integer, Entity> m = ENTITIES.computeIfAbsent(w, k -> new HashMap<>());
        Entity e = m.get(id);
        boolean fresh = false;
        if (e == null) {
            Class<? extends Entity> cls = Registrar.entityClassByHandle(typeHandle);
            if (cls == null) return null;
            try { e = construct(cls, w); }
            catch (Throwable t) {
                if (Sim.isSimClass(cls)) Sim.fail("constructing " + cls.getName(), t);
                else Host.fail(Registrar.ownerOfEntity(typeHandle), "constructing " + cls.getName(), t);
                return null;
            }
            e.sc_sim = Sim.isSimClass(cls);
            e.sc_bind(w, id);
            m.put(id, e);
            fresh = true;
        }
        if (!e.sc_pull()) { m.remove(id); return null; }
        touch(e);
        if (fresh) {
            Entities.load(e);
            if (w.isRemote) Entities.request(e);
        }
        return e;
    }

    /* ---- the views a call into a mod's code handed out: what the code changed of them goes back when the call
     * ends (Sim's calls; a sim's own changes go back with it). A view handed out again meanwhile keeps what the code
     * changed (Entity.sc_pull merges). */
    private static final ThreadLocal<int[]> DEPTH = ThreadLocal.withInitial(() -> new int[1]);
    private static final ThreadLocal<java.util.ArrayList<Entity>> TOUCHED = ThreadLocal.withInitial(java.util.ArrayList::new);

    static void touch(Entity e) {
        if (DEPTH.get()[0] > 0 && e.world != null && !e.world.isRemote) {
            java.util.ArrayList<Entity> l = TOUCHED.get();
            if (!l.contains(e)) l.add(e);
        }
    }

    static void enter() { DEPTH.get()[0]++; }

    /** an object the engine's entity of that id stands for, made by the mod (a multi-part entity's part) */
    static synchronized void put(World w, int id, Entity e) { ENTITIES.computeIfAbsent(w, k -> new HashMap<>()).put(id, e); }

    static void exit() {
        int[] d = DEPTH.get();
        if (--d[0] > 0) return;
        d[0] = 0;
        java.util.ArrayList<Entity> l = TOUCHED.get();
        for (int i = 0; i < l.size(); i++) {
            Entity e = l.get(i);
            try { if (!e.isDead) e.sc_push(); } catch (Throwable t) { Host.log(1, "forge: sending back " + e + ": " + t); }
        }
        l.clear();
    }

    /** World.spawnEntity: the object a mod made becomes the view of the engine entity made for it */
    public static synchronized void adopt(World w, int id, Entity e) { adopt(w, id, e, false); }

    /** ... vanilla: the engine entity is one of vanilla's kinds, which the engine runs, whatever the object's class
     *  (a mod's unregistered subclass of a vanilla projectile) */
    public static synchronized void adopt(World w, int id, Entity e, boolean vanilla) {
        e.sc_sim = !vanilla && Sim.isSimClass(e.getClass());
        if (Sim.TRACE) Host.log(0, "sim spawned " + e.getClass().getSimpleName() + "#" + id + (e.sc_sim ? "" : " (engine's)"));
        e.sc_bind(w, id);
        ENTITIES.computeIfAbsent(w, k -> new HashMap<>()).put(id, e);
        e.sc_pull();
    }

    /* Vanilla builds an entity with its (World) constructor; the classes that have none (the players, whose
     * generated constructors want a server and a profile) get zero values for everything, which the bridged base
     * classes accept - the view is bound to the engine entity right afterwards. */
    @SuppressWarnings("unchecked")
    static <T extends Entity> T construct(Class<T> cls, World w) {
        try {
            Constructor<T> c = cls.getDeclaredConstructor(World.class);
            c.setAccessible(true);
            return c.newInstance(w);
        } catch (NoSuchMethodException ignored) {
            // fall through
        } catch (Throwable t) {
            throw t instanceof RuntimeException ? (RuntimeException) t : new RuntimeException(t);
        }
        for (Constructor<?> c : cls.getDeclaredConstructors()) {
            Class<?>[] pt = c.getParameterTypes();
            Object[] args = new Object[pt.length];
            for (int i = 0; i < pt.length; i++) args[i] = pt[i] == World.class || World.class.isAssignableFrom(pt[i]) && pt[i].isInstance(w) ? w : Reflect.zero(pt[i]);
            try {
                c.setAccessible(true);
                T e = (T) c.newInstance(args);
                e.world = w;
                return e;
            } catch (Throwable ignored) {
                // try the next one
            }
        }
        throw new IllegalStateException("no usable constructor in " + cls.getName());
    }

    private static MinecraftServer server;
    /** the server's worlds are being saved and unloaded as it stops (vanilla's stopServer): its object is still there
     *  for the events of that (isServerRunning already false), as a mod's WorldEvent.Unload handler expects */
    private static int stopping;

    static synchronized void stopping(boolean on) { stopping += on ? 1 : -1; }

    /** The integrated server's view while one runs (FMLCommonHandler.getMinecraftServerInstance), else null. */
    public static synchronized MinecraftServer server() {
        if (Engine.serverDims() == null) return stopping > 0 ? server : null;
        if (server == null) {
            server = Reflect.allocate(net.minecraft.server.integrated.IntegratedServer.class);
            server.sc_refresh();
        }
        return server;
    }

    /** PlayerEvent.Clone: the player respawned. Forge's recreatePlayerEntity makes a new EntityPlayerMP, and the
     *  engine keeps its one player, so here the view a mod held becomes the old player and a new view (with
     *  capabilities of its own, from AttachCapabilitiesEvent) stands for the player from now on. {new, old}; old is
     *  null when there was no view of it */
    public static synchronized EntityPlayer[] renewPlayer(World w, int id) {
        Entity old = null;
        for (Map<Integer, Entity> m : ENTITIES.values()) {
            Entity e = m.get(id);
            if (e instanceof EntityPlayer && e.sc_id == id) { old = e; m.remove(id); }
        }
        EntityPlayer now = player(w, id);
        return new EntityPlayer[] {now, old instanceof EntityPlayer ? (EntityPlayer) old : null};
    }

    /** The engine removed an entity: forget its view. */
    public static synchronized void forget(int dim, boolean remote, int id) {
        World w = WORLDS.get(((long) dim << 1) | (remote ? 1 : 0));
        if (w != null && ENTITIES.containsKey(w)) ENTITIES.get(w).remove(id);
    }
}
